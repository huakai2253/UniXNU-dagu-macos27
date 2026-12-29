#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""On-demand HTTP Range fetcher and AEA Profile 1 decryptor for pinned Apple IPSW members.

Downloads ONLY the ZIP members required for macOS 27.3.1 (26C91) builds or system-disk
assembly (~33 MiB with --small; ~13.7 GiB total instead of the full 25.7 GiB IPSW),
with multi-connection resumable chunk downloads, strict Apple HTTPS host validation,
ZIP CRC-32 + SHA-256 verification, and optional offline AEA decryption.

Usage:
  python3 scripts/fetch-macos-ipsw-members.py list
  python3 scripts/fetch-macos-ipsw-members.py fetch --small [--cache .cache/apple]
  python3 scripts/fetch-macos-ipsw-members.py fetch --only OS Cryptex1,SystemOS --decrypt
  python3 scripts/fetch-macos-ipsw-members.py verify [--cache .cache/apple]
  python3 scripts/fetch-macos-ipsw-members.py --self-test
"""

from __future__ import annotations

import argparse
import base64
import ctypes
import ctypes.util
import hashlib
import hmac
import http.client
import json
import os
import struct
import sys
import tempfile
import threading
import time
import tomllib
import urllib.error
import urllib.parse
import urllib.request
import zlib
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Tuple

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LOCK = REPO_ROOT / "pins" / "apple-26C91.lock.toml"
DEFAULT_CACHE = REPO_ROOT / ".cache" / "apple"

SMALL_THRESHOLD_BYTES = 64 * 1024 * 1024
CHUNK_SIZE_BYTES = 16 * 1024 * 1024
HTTP_RETRIES = 8
AEA_PROFILE_SYMMETRIC = 1
AEA_CHECKSUM_LEN = {0: 0, 1: 8, 2: 32}


class FetchError(RuntimeError):
    """Raised when validation, network download, or AEA decryption fails."""


def validate_apple_https_url(url: str) -> str:
    """Permit only official Apple HTTPS endpoints (including redirect targets)."""
    parsed = urllib.parse.urlsplit(url)
    host = (parsed.hostname or "").lower()
    if (
        parsed.scheme != "https"
        or parsed.username is not None
        or parsed.password is not None
        or parsed.port not in (None, 443)
        or not (
            host in ("apple.com", "cdn-apple.com")
            or host.endswith(".apple.com")
            or host.endswith(".cdn-apple.com")
        )
    ):
        raise FetchError(f"Refusing non-Apple HTTPS URL: {url}")
    return url


class _AppleOnlyRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        validate_apple_https_url(newurl)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


_OPENER = urllib.request.build_opener(_AppleOnlyRedirectHandler()).open


def _http_get_bytes(url: str, start: Optional[int] = None, end: Optional[int] = None,
                    max_bytes: Optional[int] = None) -> bytes:
    validate_apple_https_url(url)
    headers = {
        "Accept-Encoding": "identity",
        "User-Agent": "dagu-ipsw-member-fetcher/1.0",
    }
    if start is not None and end is not None:
        headers["Range"] = f"bytes={start}-{end}"

    last_err: Optional[Exception] = None
    for attempt in range(1, HTTP_RETRIES + 1):
        try:
            req = urllib.request.Request(url, headers=headers, method="GET")
            with _OPENER(req, timeout=90) as resp:
                validate_apple_https_url(resp.geturl())
                if start is not None and resp.status not in (200, 206):
                    raise FetchError(f"Unexpected HTTP {resp.status} for range request")
                data = resp.read(max_bytes) if max_bytes is not None else resp.read()
                if start is not None and end is not None:
                    expected = end - start + 1
                    if resp.status == 206 and len(data) != expected:
                        raise OSError(f"Short range read: got {len(data)}, expected {expected}")
                return data
        except (OSError, http.client.HTTPException, urllib.error.URLError) as exc:
            last_err = exc
            if isinstance(exc, urllib.error.HTTPError) and 400 <= exc.code < 500 and exc.code != 429:
                raise FetchError(f"HTTP {exc.code} fetching {url}") from exc
            if attempt < HTTP_RETRIES:
                time.sleep(min(20.0, 1.5 ** attempt))
    raise FetchError(f"Failed to fetch {url} after {HTTP_RETRIES} attempts: {last_err}") from last_err


def load_lock(lock_path: Path) -> Tuple[Dict[str, dict], List[dict]]:
    data = tomllib.loads(lock_path.read_text(encoding="utf-8"))
    sources = data.get("source", {})
    members = data.get("member", [])
    if not sources or not members:
        raise FetchError(f"Invalid lock file (missing [source] or [[member]]): {lock_path}")
    for m in members:
        fname = m.get("file", "")
        if not fname or "/" in fname or "\\" in fname or fname in (".", ".."):
            raise FetchError(f"Unsafe member filename in lock: {fname!r}")
        if m.get("source") not in sources:
            raise FetchError(f"Member {fname} references unknown source {m.get('source')!r}")
        validate_apple_https_url(sources[m["source"]]["url"])
    return sources, members


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            blk = fh.read(1024 * 1024)
            if not blk:
                break
            h.update(blk)
    return h.hexdigest()


def verify_zip_local_header(url: str, member: dict) -> int:
    """Read and validate the ZIP local file header and return payload data offset."""
    lh_offset = int(member["header"])
    hdr = _http_get_bytes(url, lh_offset, lh_offset + 29)
    sig, _ver, _flags, method, _mt, _md, _crc, _csz, _usz, name_len, extra_len = struct.unpack(
        "<4sHHHHHIIIHH", hdr
    )
    if sig != b"PK\x03\x04":
        raise FetchError(f"Bad ZIP local header signature {sig!r} for {member['file']} at {lh_offset}")
    if method != int(member["method"]):
        raise FetchError(
            f"ZIP method mismatch for {member['file']}: header={method}, lock={member['method']}"
        )
    name_bytes = _http_get_bytes(url, lh_offset + 30, lh_offset + 30 + name_len - 1)
    if name_bytes.decode("utf-8", "replace") != member["path"]:
        raise FetchError(
            f"ZIP path mismatch at {lh_offset}: got {name_bytes!r}, expected {member['path']!r}"
        )
    return lh_offset + 30 + name_len + extra_len


def download_member(url: str, member: dict, dest_dir: Path, jobs: int = 6) -> Path:
    """Download one ZIP member using resumable multi-connection HTTP Range requests."""
    dest_dir.mkdir(parents=True, exist_ok=True)
    target = dest_dir / member["file"]
    expected_sha = member["sha256"].lower()
    expected_size = int(member["bytes"])

    if target.is_file() and target.stat().st_size == expected_size:
        if sha256_file(target) == expected_sha:
            print(f"[skip] {member['file']} ({expected_size} B, sha256 ok)")
            return target

    data_offset = verify_zip_local_header(url, member)
    comp_size = int(member["compressed"])
    method = int(member["method"])

    part_path = dest_dir / (member["file"] + ".part")
    state_path = dest_dir / (member["file"] + ".part.json")

    if method == 8:
        # Deflated entries are small (up to ~33 MiB); download compressed stream then inflate & verify.
        print(f"[get ] {member['file']} (deflate {comp_size / (1024 * 1024):.2f} MiB)")
        comp_buf = _http_get_bytes(url, data_offset, data_offset + comp_size - 1)
        plain = zlib.decompress(comp_buf, -15)
        if len(plain) != expected_size:
            raise FetchError(f"Inflated size mismatch for {member['file']}: {len(plain)} != {expected_size}")
        got_crc = f"{zlib.crc32(plain) & 0xFFFFFFFF:08x}"
        if got_crc != member["crc32"].lower():
            raise FetchError(f"CRC-32 mismatch for {member['file']}: {got_crc} != {member['crc32']}")
        got_sha = hashlib.sha256(plain).hexdigest()
        if got_sha != expected_sha:
            raise FetchError(f"SHA-256 mismatch for {member['file']}: {got_sha} != {expected_sha}")
        tmp = dest_dir / (member["file"] + ".tmp")
        tmp.write_bytes(plain)
        os.replace(tmp, target)
        print(f"[ok  ] {member['file']} ({expected_size} B)")
        return target

    if method != 0:
        raise FetchError(f"Unsupported ZIP compression method {method} for {member['file']}")

    # Stored entry (multi-GiB .dmg.aea): resumable chunked multi-connection download.
    total_chunks = (comp_size + CHUNK_SIZE_BYTES - 1) // CHUNK_SIZE_BYTES
    completed = set()
    if part_path.is_file() and state_path.is_file():
        try:
            st = json.loads(state_path.read_text(encoding="utf-8"))
            if st.get("sha256") == expected_sha and st.get("chunk_size") == CHUNK_SIZE_BYTES:
                completed = set(int(i) for i in st.get("done", []))
        except (OSError, ValueError):
            completed = set()

    if not part_path.is_file() or part_path.stat().st_size != comp_size:
        completed.clear()
        with part_path.open("wb") as fh:
            fh.truncate(comp_size)

    lock = threading.Lock()
    remaining = [idx for idx in range(total_chunks) if idx not in completed]
    print(
        f"[get ] {member['file']} ({comp_size / (1024 * 1024 * 1024):.2f} GiB, "
        f"{len(remaining)}/{total_chunks} chunks remaining, jobs={jobs})"
    )

    def fetch_chunk(idx: int) -> int:
        rel_start = idx * CHUNK_SIZE_BYTES
        rel_end = min(comp_size, rel_start + CHUNK_SIZE_BYTES) - 1
        chunk = _http_get_bytes(url, data_offset + rel_start, data_offset + rel_end)
        with part_path.open("r+b") as fh:
            fh.seek(rel_start)
            fh.write(chunk)
        with lock:
            completed.add(idx)
            state_path.write_text(
                json.dumps(
                    {
                        "file": member["file"],
                        "sha256": expected_sha,
                        "chunk_size": CHUNK_SIZE_BYTES,
                        "done": sorted(completed),
                    }
                ),
                encoding="utf-8",
            )
            if len(completed) % 16 == 0 or len(completed) == total_chunks:
                pct = 100.0 * len(completed) / total_chunks
                print(f"  {member['file']}: {len(completed)}/{total_chunks} chunks ({pct:.1f}%)", flush=True)
        return idx

    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futs = [pool.submit(fetch_chunk, idx) for idx in remaining]
        for fut in as_completed(futs):
            fut.result()

    # Verify full CRC-32 and SHA-256 before atomic promotion.
    crc = 0
    digest = hashlib.sha256()
    with part_path.open("rb") as fh:
        while True:
            blk = fh.read(4 * 1024 * 1024)
            if not blk:
                break
            crc = zlib.crc32(blk, crc)
            digest.update(blk)
    got_crc = f"{crc & 0xFFFFFFFF:08x}"
    got_sha = digest.hexdigest()
    if got_crc != member["crc32"].lower():
        raise FetchError(f"CRC-32 mismatch for {member['file']}: {got_crc} != {member['crc32']}")
    if got_sha != expected_sha:
        raise FetchError(f"SHA-256 mismatch for {member['file']}: {got_sha} != {expected_sha}")

    os.replace(part_path, target)
    state_path.unlink(missing_ok=True)
    print(f"[ok  ] {member['file']} ({expected_size} B, sha256 verified)")
    return target


# --- Clean Apple Encrypted Archive (AEA Profile 1) decryptor -----------------

def _hkdf_extract(salt: bytes, ikm: bytes) -> bytes:
    return hmac.new(salt or b"", ikm, hashlib.sha256).digest()


def _hkdf_expand(prk: bytes, info: bytes, length: int) -> bytes:
    out, block, ctr = bytearray(), b"", 1
    while len(out) < length:
        block = hmac.new(prk, block + info + bytes([ctr]), hashlib.sha256).digest()
        out.extend(block)
        ctr += 1
    return bytes(out[:length])


def _hkdf(ikm: bytes, salt: bytes, info: bytes, length: int) -> bytes:
    return _hkdf_expand(_hkdf_extract(salt, ikm), info, length)


def _hpke_p256_sha256_aes256gcm_open(private_pem: bytes, enc: bytes, ciphertext: bytes) -> bytes:
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM

    priv = serialization.load_pem_private_key(private_pem, password=None)
    if not isinstance(priv, ec.EllipticCurvePrivateKey) or priv.curve.name != "secp256r1":
        raise FetchError("FCS private key is not EC P-256")
    eph = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), enc)
    dh = priv.exchange(ec.ECDH(), eph)
    recip_pub = priv.public_key().public_bytes(
        serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint
    )
    kem_id = b"KEM" + struct.pack(">H", 0x0010)
    suite_id = b"HPKE" + struct.pack(">HHH", 0x0010, 0x0001, 0x0002)

    def l_extract(sid: bytes, salt: bytes, label: bytes, ikm: bytes) -> bytes:
        return _hkdf_extract(salt, b"HPKE-v1" + sid + label + ikm)

    def l_expand(sid: bytes, prk: bytes, label: bytes, info: bytes, ln: int) -> bytes:
        return _hkdf_expand(prk, struct.pack(">H", ln) + b"HPKE-v1" + sid + label + info, ln)

    eae_prk = l_extract(kem_id, b"", b"eae_prk", dh)
    shared = l_expand(kem_id, eae_prk, b"shared_secret", enc + recip_pub, 32)
    ks_ctx = (
        b"\x00"
        + l_extract(suite_id, b"", b"psk_id_hash", b"")
        + l_extract(suite_id, b"", b"info_hash", b"")
    )
    secret = l_extract(suite_id, shared, b"secret", b"")
    key = l_expand(suite_id, secret, b"key", ks_ctx, 32)
    nonce = l_expand(suite_id, secret, b"base_nonce", ks_ctx, 12)
    return AESGCM(key).decrypt(nonce, ciphertext, b"")


def _load_lzfse_decoder():
    """Return a callable (compressed: bytes, out_size: int) -> bytes."""
    if sys.platform == "darwin":
        lib = ctypes.CDLL("/usr/lib/libcompression.dylib")
        fn = lib.compression_decode_buffer
        fn.restype = ctypes.c_size_t
        fn.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]

        def decode_darwin(data: bytes, expected: int) -> bytes:
            out = ctypes.create_string_buffer(expected + 1)
            n = fn(out, expected + 1, data, len(data), None, 0x801)
            if n != expected:
                raise FetchError(f"LZFSE decode size mismatch: {n} != {expected}")
            return out.raw[:expected]

        return decode_darwin

    lib_name = ctypes.util.find_library("lzfse") or "liblzfse.so.1"
    try:
        lib = ctypes.CDLL(lib_name)
    except OSError as exc:
        raise FetchError("liblzfse is required to decrypt .aea on Linux (install liblzfse1)") from exc
    fn = lib.lzfse_decode_buffer
    fn.restype = ctypes.c_size_t
    fn.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p]
    scratch_sz = lib.lzfse_decode_scratch_size
    scratch_sz.restype = ctypes.c_size_t
    tls = threading.local()

    def decode_linux(data: bytes, expected: int) -> bytes:
        if not hasattr(tls, "scratch"):
            tls.scratch = ctypes.create_string_buffer(scratch_sz())
        out = ctypes.create_string_buffer(expected + 1)
        n = fn(out, expected + 1, data, len(data), tls.scratch)
        if n != expected:
            raise FetchError(f"LZFSE decode size mismatch: {n} != {expected}")
        return out.raw[:expected]

    return decode_linux


def parse_aea_metadata(aea_path: Path) -> Tuple[int, bytes, Dict[str, bytes]]:
    with aea_path.open("rb") as fh:
        hdr = fh.read(12)
        if len(hdr) != 12:
            raise FetchError(f"Truncated AEA header: {aea_path}")
        magic, profile, auth_len = struct.unpack("<4sII", hdr)
        if magic != b"AEA1" or auth_len > 1024 * 1024:
            raise FetchError(f"Invalid AEA1 header in {aea_path}")
        auth = fh.read(auth_len)
    kv: Dict[str, bytes] = {}
    pos = 0
    while pos < len(auth):
        (entry_len,) = struct.unpack_from("<I", auth, pos)
        if entry_len < 5 or pos + entry_len > len(auth):
            raise FetchError(f"Malformed AEA metadata entry in {aea_path}")
        key, sep, val = auth[pos + 4 : pos + entry_len].partition(b"\0")
        if not sep:
            raise FetchError(f"Missing NUL separator in AEA metadata of {aea_path}")
        kv[key.decode("utf-8")] = val
        pos += entry_len
    return profile, auth, kv


def decrypt_aea_member(aea_path: Path, member: dict, dest_dir: Path, workers: int = 4) -> Path:
    """Decrypt a verified AEA Profile 1 .dmg.aea into a sparse plaintext .dmg and verify plain_sha256."""
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

    plain_name = member.get("plain")
    if not plain_name:
        return aea_path
    plain_path = dest_dir / plain_name
    expected_plain_sha = member["plain_sha256"].lower()
    expected_plain_size = int(member["plain_bytes"])

    if plain_path.is_file() and plain_path.stat().st_size == expected_plain_size:
        if sha256_file(plain_path) == expected_plain_sha:
            print(f"[skip] {plain_name} (plaintext sha256 ok)")
            return plain_path

    profile, auth, meta = parse_aea_metadata(aea_path)
    if (profile & 0xFFFFFF) != AEA_PROFILE_SYMMETRIC:
        raise FetchError(f"Unsupported AEA profile {profile:#x} in {aea_path}")

    fcs_url = validate_apple_https_url(meta["com.apple.wkms.fcs-key-url"].decode("utf-8"))
    keys_dir = dest_dir / "keys"
    keys_dir.mkdir(parents=True, exist_ok=True)
    key_cache = keys_dir / (hashlib.sha256(fcs_url.encode()).hexdigest()[:16] + ".pem")
    if key_cache.is_file():
        pem = key_cache.read_bytes()
    else:
        pem = _http_get_bytes(fcs_url, max_bytes=65536)
        key_cache.write_bytes(pem)

    expected_key_sha = member.get("fcs_key_sha256", "").lower()
    got_key_sha = hashlib.sha256(pem).hexdigest()
    if expected_key_sha and got_key_sha != expected_key_sha:
        raise FetchError(f"FCS key SHA-256 mismatch: {got_key_sha} != {expected_key_sha}")

    fcs_resp = json.loads(meta["com.apple.wkms.fcs-response"].decode("utf-8"))
    amk_input = _hpke_p256_sha256_aes256gcm_open(
        pem,
        base64.b64decode(fcs_resp["enc-request"]),
        base64.b64decode(fcs_resp["wrapped-key"]),
    )

    lzfse_decode = _load_lzfse_decoder()

    def aes_ctr(key_bytes: bytes, iv_bytes: bytes, data: bytes) -> bytes:
        return Cipher(algorithms.AES(key_bytes[:32]), modes.CTR(iv_bytes)).decryptor().update(data)

    def aea_hmac(key_bytes: bytes, data: bytes, salt: bytes = b"") -> bytes:
        m = hmac.new(key_bytes, salt, hashlib.sha256)
        m.update(data)
        m.update(struct.pack("<Q", len(salt)))
        return m.digest()

    tmp_out = dest_dir / (plain_name + ".tmp")
    digest = hashlib.sha256()
    total_file_size = aea_path.stat().st_size

    with aea_path.open("rb") as src, tmp_out.open("wb") as dst:
        src.seek(12 + len(auth))
        salt = src.read(32)
        main_key = _hkdf(amk_input, salt, b"AEA_AMK" + struct.pack("<I", profile), 32)
        root_mac = src.read(32)
        root_enc = src.read(48)
        cluster_mac = src.read(32)

        rhek = _hkdf(main_key, b"", b"AEA_RHEK", 80)
        rm = hmac.new(rhek[:32], cluster_mac, hashlib.sha256)
        rm.update(auth)
        rm.update(root_enc)
        rm.update(struct.pack("<Q", 32 + len(auth)))
        if not hmac.compare_digest(rm.digest(), root_mac):
            raise FetchError(f"AEA root header MAC check failed for {aea_path}")

        root_hdr = aes_ctr(rhek[32:64], rhek[64:80], root_enc)
        plain_size, enc_size, seg_size, segs_per_cluster, comp_code, csum_code = struct.unpack_from(
            "<QQIIBB", root_hdr
        )
        if enc_size != total_file_size or plain_size != expected_plain_size:
            raise FetchError(f"AEA root size mismatch in {aea_path}")
        if csum_code not in AEA_CHECKSUM_LEN or comp_code not in (ord("-"), ord("e")):
            raise FetchError(f"Unsupported AEA parameters in {aea_path}")

        entry_sz = 8 + AEA_CHECKSUM_LEN[csum_code]
        done = 0
        cluster_idx = 0

        def decode_segment(prk: bytes, sidx: int, raw_seg: bytes, psz: int, mac_exp: bytes, csum_exp: bytes) -> bytes:
            sk = _hkdf_expand(prk, b"AEA_SK" + struct.pack("<I", sidx), 80)
            if not hmac.compare_digest(aea_hmac(sk[:32], raw_seg), mac_exp):
                raise FetchError(f"AEA segment {sidx} MAC failed")
            plain_seg = aes_ctr(sk[32:64], sk[64:80], raw_seg)
            if len(plain_seg) != psz:
                if comp_code != ord("e"):
                    raise FetchError("AEA unexpected compressed segment")
                plain_seg = lzfse_decode(plain_seg, psz)
            if csum_code == 2 and hashlib.sha256(plain_seg).digest() != csum_exp:
                raise FetchError(f"AEA segment {sidx} SHA-256 mismatch")
            return plain_seg

        with ThreadPoolExecutor(max_workers=max(1, workers)) as pool:
            while done < plain_size:
                ck = _hkdf(main_key, b"", b"AEA_CK" + struct.pack("<I", cluster_idx), 32)
                chek = _hkdf(ck, b"", b"AEA_CHEK", 80)
                hdr_enc = src.read(entry_sz * segs_per_cluster)
                macs = src.read(32 + 32 * segs_per_cluster)
                if len(macs) != 32 + 32 * segs_per_cluster:
                    raise FetchError(f"Truncated AEA cluster {cluster_idx}")
                if not hmac.compare_digest(aea_hmac(chek[:32], hdr_enc, macs), cluster_mac):
                    raise FetchError(f"AEA cluster {cluster_idx} MAC failed")
                cluster_mac = macs[:32]
                hdr_plain = aes_ctr(chek[32:64], chek[64:80], hdr_enc)
                prk = _hkdf_extract(b"", ck)
                futures = []
                queued = done
                for sidx in range(segs_per_cluster):
                    psz, packed = struct.unpack_from("<II", hdr_plain, sidx * entry_sz)
                    exp_psz = min(seg_size, plain_size - queued)
                    if psz != exp_psz:
                        raise FetchError(f"AEA segment {sidx} size mismatch")
                    if exp_psz == 0:
                        continue
                    raw_seg = src.read(packed)
                    csum_exp = hdr_plain[sidx * entry_sz + 8 : (sidx + 1) * entry_sz]
                    mac_exp = macs[32 + 32 * sidx : 64 + 32 * sidx]
                    futures.append(pool.submit(decode_segment, prk, sidx, raw_seg, psz, mac_exp, csum_exp))
                    queued += psz
                    if len(futures) >= workers * 2:
                        blk = futures.pop(0).result()
                        dst.write(blk)
                        digest.update(blk)
                        done += len(blk)
                for fut in futures:
                    blk = fut.result()
                    dst.write(blk)
                    digest.update(blk)
                    done += len(blk)
                cluster_idx += 1
                print(
                    f"  decrypt {plain_name}: {done / (1024 * 1024):.0f}/{plain_size / (1024 * 1024):.0f} MiB",
                    flush=True,
                )

    got_plain_sha = digest.hexdigest()
    if got_plain_sha != expected_plain_sha:
        tmp_out.unlink(missing_ok=True)
        raise FetchError(f"Plaintext SHA-256 mismatch for {plain_name}: {got_plain_sha} != {expected_plain_sha}")

    os.replace(tmp_out, plain_path)
    print(f"[ok  ] decrypted {plain_name} ({expected_plain_size} B, sha256 verified)")
    return plain_path


def run_self_test() -> int:
    """Offline unit self-test verifying lock parsing, Apple URL policy, and HKDF/AEA primitives."""
    sources, members = load_lock(DEFAULT_LOCK)
    assert "26C91" in sources, "Missing 26C91 source in lock"
    assert len(members) == 13, f"Expected 13 pinned 26C91 members, found {len(members)}"

    # Verify Apple URL allowlist rejects non-Apple hosts and insecure schemes.
    validate_apple_https_url(sources["26C91"]["url"])
    for bad in (
        "http://updates.cdn-apple.com/test.ipsw",
        "https://evil-cdn-apple.com/test.ipsw",
        "https://updates.cdn-apple.com.evil.org/test.ipsw",
        "https://user:pass@updates.cdn-apple.com/test.ipsw",
        "https://updates.cdn-apple.com:8443/test.ipsw",
    ):
        try:
            validate_apple_https_url(bad)
            raise AssertionError(f"URL policy failed to reject: {bad}")
        except FetchError:
            pass

    # RFC 5869 HKDF-SHA256 test vector 1
    ikm = bytes.fromhex("0b" * 22)
    salt = bytes.fromhex("000102030405060708090a0b0c")
    info = bytes.fromhex("f0f1f2f3f4f5f6f7f8f9")
    okm = _hkdf(ikm, salt, info, 42)
    expected = bytes.fromhex(
        "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"
    )
    assert okm == expected, f"HKDF-SHA256 mismatch: {okm.hex()}"

    # Validate lock member integrity invariants
    small = [m for m in members if int(m["compressed"]) <= SMALL_THRESHOLD_BYTES]
    large = [m for m in members if int(m["compressed"]) > SMALL_THRESHOLD_BYTES]
    assert len(small) == 11 and len(large) == 2
    total_small = sum(int(m["compressed"]) for m in small)
    total_all = sum(int(m["compressed"]) for m in members)
    print(
        f"PASS: fetch-macos-ipsw-members self-test (13 members, "
        f"small={total_small / (1024 * 1024):.1f} MiB, "
        f"all={total_all / (1024 * 1024 * 1024):.2f} GiB vs full IPSW 23.96 GiB)"
    )
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="On-demand Apple IPSW member fetcher (HTTP Range + AEA)")
    parser.add_argument("--lock", type=Path, default=DEFAULT_LOCK, help="Path to apple lock TOML")
    parser.add_argument("--cache", type=Path, default=DEFAULT_CACHE, help="Cache directory for downloaded members")
    parser.add_argument("--self-test", action="store_true", help="Run offline validation self-test")

    sub = parser.add_subparsers(dest="cmd")
    sub.add_parser("list", help="List pinned IPSW members and sizes")
    p_fetch = sub.add_parser("fetch", help="Download pinned IPSW members via HTTP Range")
    p_fetch.add_argument("--small", action="store_true", help="Download only small members (<= 64 MiB)")
    p_fetch.add_argument("--only", nargs="+", default=[], help="Filter by component or file name")
    p_fetch.add_argument("--decrypt", action="store_true", help="Decrypt downloaded .aea images to plaintext .dmg")
    p_fetch.add_argument("--jobs", type=int, default=6, help="Concurrent range connections for large members")
    sub.add_parser("verify", help="Verify SHA-256 of already-downloaded members in cache")

    args = parser.parse_args(argv)
    if args.self_test:
        return run_self_test()

    if not args.cmd:
        parser.print_help()
        return 1

    sources, members = load_lock(args.lock)

    if args.cmd == "list":
        for bid, src in sources.items():
            print(f"Source {bid}: {src['product']} ({src['bytes'] / (1024**3):.2f} GiB full IPSW)")
            print(f"  URL: {src['url']}")
        total = 0
        for m in members:
            total += int(m["compressed"])
            tag = "AEA" if m.get("plain") else "RAW"
            print(f"  [{tag}] {m['component']:26s} {m['file']:36s} {int(m['compressed']) / (1024*1024):9.2f} MiB")
        print(f"Total pinned members: {total / (1024**3):.2f} GiB")
        return 0

    if args.cmd == "verify":
        checked = 0
        for m in members:
            dest_dir = args.cache / m["source"]
            p = dest_dir / m["file"]
            if p.is_file():
                got = sha256_file(p)
                if got != m["sha256"].lower():
                    raise FetchError(f"SHA-256 mismatch for {p}: {got} != {m['sha256']}")
                print(f"[ok  ] {p}")
                checked += 1
            if m.get("plain"):
                pp = dest_dir / m["plain"]
                if pp.is_file():
                    got = sha256_file(pp)
                    if got != m["plain_sha256"].lower():
                        raise FetchError(f"SHA-256 mismatch for {pp}: {got} != {m['plain_sha256']}")
                    print(f"[ok  ] {pp}")
                    checked += 1
        print(f"Verified {checked} cached file(s).")
        return 0

    if args.cmd == "fetch":
        wanted = set(args.only)
        selected = []
        for m in members:
            if args.small and int(m["compressed"]) > SMALL_THRESHOLD_BYTES:
                continue
            if wanted and m["component"] not in wanted and m["file"] not in wanted:
                continue
            selected.append(m)
        if not selected:
            raise FetchError("No members matched filter")
        for m in selected:
            src = sources[m["source"]]
            dest_dir = args.cache / m["source"]
            path = download_member(src["url"], m, dest_dir, jobs=args.jobs)
            if args.decrypt and m.get("plain"):
                decrypt_aea_member(path, m, dest_dir)
        return 0

    return 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except FetchError as err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(2)
