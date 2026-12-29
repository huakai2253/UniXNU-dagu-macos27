#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Local Offline A/B Incremental Updater & Boot Guard Controller
for Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC, macOS 27.3).

Design guarantees:
  - 100% local / offline / LAN workflow (never requires GitHub or cloud servers).
  - Strict A/B slot isolation: updates ALWAYS write to the INACTIVE slot (`slot_a` or `slot_b`)
    and NEVER overwrite the currently booted working slot.
  - Ed25519 detached signature (`manifest.sig`) over `manifest.json` + SHA-256 over every payload member.
  - Streaming tar member bounds (anti-decompression-bomb & path-traversal protection).
  - Crash-safe atomic slot swap (staging + fsync + backup swap + rollback on failure) and
    fsync-sealed 32-byte Boot Guard record (`DAGUBGD1`, matching `DaguBootGuard.h` bit-for-bit).
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import shutil
import struct
import subprocess
import tarfile
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BG_MAGIC = b"DAGUBGD1"
BG_FMT = "<8sBBBBBBBBIIII"
BG_SIZE = struct.calcsize(BG_FMT)
assert BG_SIZE == 32

MAX_MEMBER_BYTES = 256 * 1024 * 1024  # 256 MiB per archive member
MAX_TOTAL_BYTES = 512 * 1024 * 1024   # 512 MiB total decompressed archive


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def bg_crc32(raw28: bytes) -> int:
    return zlib.crc32(raw28) & 0xFFFFFFFF


def _fsync_dir(dir_path: Path) -> None:
    if os.name == "nt":
        return
    try:
        fd = os.open(str(dir_path), os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
    except OSError:
        pass


def _write_bytes_fsync(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())


def ed25519_keygen(priv_out: Path, pub_out: Path) -> None:
    """Generate a local Ed25519 keypair (PEM) using cryptography or openssl CLI."""
    priv_out.parent.mkdir(parents=True, exist_ok=True)
    pub_out.parent.mkdir(parents=True, exist_ok=True)
    try:
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

        priv = Ed25519PrivateKey.generate()
        priv_pem = priv.private_bytes(
            serialization.Encoding.PEM,
            serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        )
        pub_pem = priv.public_key().public_bytes(
            serialization.Encoding.PEM,
            serialization.PublicFormat.SubjectPublicKeyInfo,
        )
        _write_bytes_fsync(priv_out, priv_pem)
        os.chmod(priv_out, 0o600)
        _write_bytes_fsync(pub_out, pub_pem)
        return
    except ImportError:
        pass

    openssl = shutil.which("openssl")
    if not openssl:
        raise RuntimeError("Ed25519 keygen requires Python 'cryptography' or 'openssl' CLI on PATH")
    subprocess.run([openssl, "genpkey", "-algorithm", "ED25519", "-out", str(priv_out)], check=True, capture_output=True)
    os.chmod(priv_out, 0o600)
    subprocess.run([openssl, "pkey", "-in", str(priv_out), "-pubout", "-out", str(pub_out)], check=True, capture_output=True)


def ed25519_sign(priv_key_path: Path, message: bytes) -> bytes:
    """Sign message bytes with Ed25519 private PEM, returning 64-byte raw signature."""
    try:
        from cryptography.hazmat.primitives import serialization

        priv = serialization.load_pem_private_key(priv_key_path.read_bytes(), password=None)
        return priv.sign(message)
    except ImportError:
        pass

    openssl = shutil.which("openssl")
    if not openssl:
        raise RuntimeError("Ed25519 signing requires Python 'cryptography' or 'openssl' CLI on PATH")
    with tempfile.TemporaryDirectory() as td:
        msg_p = Path(td) / "msg.bin"
        sig_p = Path(td) / "msg.sig"
        msg_p.write_bytes(message)
        subprocess.run(
            [openssl, "pkeyutl", "-sign", "-inkey", str(priv_key_path), "-rawin", "-in", str(msg_p), "-out", str(sig_p)],
            check=True, capture_output=True,
        )
        return sig_p.read_bytes()


def ed25519_verify(pub_key_path: Path, message: bytes, signature: bytes) -> None:
    """Verify 64-byte Ed25519 signature over message bytes; raises ValueError on mismatch."""
    if len(signature) != 64:
        raise ValueError(f"Invalid Ed25519 signature length: {len(signature)} != 64")
    try:
        from cryptography.exceptions import InvalidSignature
        from cryptography.hazmat.primitives import serialization

        pub = serialization.load_pem_public_key(pub_key_path.read_bytes())
        try:
            pub.verify(signature, message)
            return
        except InvalidSignature as exc:
            raise ValueError("Ed25519 manifest signature verification failed") from exc
    except ImportError:
        pass

    openssl = shutil.which("openssl")
    if not openssl:
        raise RuntimeError("Ed25519 verification requires Python 'cryptography' or 'openssl' CLI on PATH")
    with tempfile.TemporaryDirectory() as td:
        msg_p = Path(td) / "msg.bin"
        sig_p = Path(td) / "msg.sig"
        msg_p.write_bytes(message)
        sig_p.write_bytes(signature)
        res = subprocess.run(
            [openssl, "pkeyutl", "-verify", "-pubin", "-inkey", str(pub_key_path),
             "-rawin", "-in", str(msg_p), "-sigfile", str(sig_p)],
            capture_output=True, text=True,
        )
        if res.returncode != 0:
            raise ValueError(f"Ed25519 manifest signature verification failed: {(res.stderr or res.stdout).strip()}")


def bg_pack(state: dict) -> bytes:
    head = struct.pack(
        "<8sBBBBBBBBIII",
        BG_MAGIC, 1,
        state["active_slot"], state["pending_slot"],
        state["boot_attempts"], state["max_attempts"],
        state["last_boot_healthy"], state["rollback_triggered"],
        state["next_boot_once"],
        state["slot_a_rev"], state["slot_b_rev"], state["last_panic_code"],
    )
    return head + struct.pack("<I", bg_crc32(head))


def bg_unpack(raw: bytes) -> dict:
    if len(raw) != BG_SIZE:
        raise ValueError(f"Boot Guard size {len(raw)} != 32")
    vals = struct.unpack(BG_FMT, raw)
    if vals[0] != BG_MAGIC or vals[1] != 1:
        raise ValueError("Invalid Boot Guard magic/version")
    if bg_crc32(raw[:28]) != vals[12]:
        raise ValueError("Boot Guard CRC32 mismatch")
    return {
        "active_slot": vals[2],
        "pending_slot": vals[3],
        "boot_attempts": vals[4],
        "max_attempts": vals[5],
        "last_boot_healthy": vals[6],
        "rollback_triggered": vals[7],
        "next_boot_once": vals[8],
        "slot_a_rev": vals[9],
        "slot_b_rev": vals[10],
        "last_panic_code": vals[11],
    }


def bg_default() -> dict:
    return {
        "active_slot": 0, "pending_slot": 0xFF, "boot_attempts": 0, "max_attempts": 2,
        "last_boot_healthy": 1, "rollback_triggered": 0, "next_boot_once": 0,
        "slot_a_rev": 1, "slot_b_rev": 0, "last_panic_code": 0,
    }


def guard_path(esp_dir: Path) -> Path:
    return esp_dir / "EFI/DAGU/boot-guard.bin"


def load_guard(esp_dir: Path) -> dict:
    p = guard_path(esp_dir)
    if not p.is_file():
        st = bg_default()
        save_guard(esp_dir, st)
        return st
    return bg_unpack(p.read_bytes())


def save_guard(esp_dir: Path, st: dict) -> None:
    p = guard_path(esp_dir)
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_suffix(".bin.tmp")
    _write_bytes_fsync(tmp, bg_pack(st))
    tmp.replace(p)
    _fsync_dir(p.parent)


def _validate_member_path(name: str) -> None:
    if not name or name.startswith("/") or "\\" in name or ".." in Path(name).parts:
        raise ValueError(f"Unsafe path in update bundle: {name}")


def pack_update(
    revision: int,
    uefi: Path | None,
    userland: Path | None,
    kernel: Path | None,
    out_path: Path,
    sign_key: Path | None = None,
) -> dict:
    if not (1 <= int(revision) <= 0xFFFFFFFF):
        raise ValueError(f"Invalid revision: {revision}")
    items: list[tuple[str, bytes]] = []
    files_meta = []
    for role, src in (("uefi", uefi), ("userland", userland), ("kernel", kernel)):
        if src is None:
            continue
        if not src.is_file():
            raise SystemExit(f"Missing update input for {role}: {src}")
        raw = src.read_bytes()
        arc_name = f"payload/{role}/{src.name}"
        _validate_member_path(arc_name)
        items.append((arc_name, raw))
        files_meta.append({
            "role": role,
            "path": arc_name,
            "bytes": len(raw),
            "sha256": sha256_bytes(raw),
        })
    if not items:
        raise SystemExit("At least one of --uefi, --userland, or --kernel must be provided")

    manifest = {
        "format": "DAGUUPD1",
        "device": "dagu",
        "model": "Xiaomi Pad 5 Pro 12.4 (22081281AC)",
        "soc": "SM8250-AC",
        "os_profile": "macos-27.3-26C5035r",
        "revision": int(revision),
        "signed": bool(sign_key is not None),
        "files": files_meta,
    }
    manifest_bytes = (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
    archive_members: list[tuple[str, bytes]] = [("manifest.json", manifest_bytes)]
    if sign_key is not None:
        sig_bytes = ed25519_sign(sign_key, manifest_bytes)
        archive_members.append(("manifest.sig", sig_bytes))
    archive_members.extend(items)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = out_path.with_suffix(out_path.suffix + ".tmp")
    with tarfile.open(tmp_out, "w:gz") as tf:
        for name, data in archive_members:
            ti = tarfile.TarInfo(name=name)
            ti.size = len(data)
            ti.mode = 0o644
            tf.addfile(ti, io.BytesIO(data))
    tmp_out.replace(out_path)
    _fsync_dir(out_path.parent)

    return {
        "bundle": str(out_path),
        "revision": int(revision),
        "signed": bool(sign_key is not None),
        "bytes": out_path.stat().st_size,
        "sha256": sha256_bytes(out_path.read_bytes()),
        "components": len(files_meta),
    }


def _read_bounded(stream, max_bytes: int, member_name: str) -> bytes:
    chunks: list[bytes] = []
    total = 0
    while True:
        chunk = stream.read(65536)
        if not chunk:
            break
        total += len(chunk)
        if total > max_bytes:
            raise ValueError(f"Archive member '{member_name}' exceeds maximum size limit ({max_bytes} B)")
        chunks.append(chunk)
    return b"".join(chunks)


def verify_update(
    bundle_path: Path,
    pubkey: Path | None = None,
    *,
    max_member_bytes: int = MAX_MEMBER_BYTES,
    max_total_bytes: int = MAX_TOTAL_BYTES,
) -> tuple[dict, dict[str, bytes]]:
    blobs: dict[str, bytes] = {}
    total_read = 0
    with tarfile.open(bundle_path, "r:gz") as tf:
        for member in tf.getmembers():
            _validate_member_path(member.name)
            if member.isdir():
                continue
            if not member.isfile():
                raise ValueError(f"Unsupported non-regular tar member in update bundle: {member.name}")
            if member.size < 0 or member.size > max_member_bytes:
                raise ValueError(f"Member '{member.name}' size {member.size} exceeds limit ({max_member_bytes} B)")
            f = tf.extractfile(member)
            if f is None:
                raise ValueError(f"Cannot extract member '{member.name}'")
            data = _read_bounded(f, max_member_bytes, member.name)
            total_read += len(data)
            if total_read > max_total_bytes:
                raise ValueError(f"Decompressed archive exceeds total size limit ({max_total_bytes} B)")
            blobs[member.name] = data

    if "manifest.json" not in blobs:
        raise ValueError("Update bundle missing manifest.json")
    manifest_bytes = blobs["manifest.json"]
    if pubkey is not None:
        if "manifest.sig" not in blobs:
            raise ValueError("Unsigned update bundle rejected (missing manifest.sig while --pubkey is enforced)")
        ed25519_verify(pubkey, manifest_bytes, blobs["manifest.sig"])

    manifest = json.loads(manifest_bytes.decode("utf-8"))
    if manifest.get("format") != "DAGUUPD1" or manifest.get("device") != "dagu" or manifest.get("soc") != "SM8250-AC":
        raise ValueError(f"Bundle target mismatch: {manifest.get('device')}/{manifest.get('soc')}")

    rev = manifest.get("revision")
    if not isinstance(rev, int) or isinstance(rev, bool) or not (1 <= rev <= 0xFFFFFFFF):
        raise ValueError(f"Invalid revision in manifest: {rev!r}")

    files = manifest.get("files")
    if not isinstance(files, list) or not files:
        raise ValueError("Update manifest has empty files list")

    for entry in files:
        p = entry["path"]
        _validate_member_path(p)
        if p not in blobs:
            raise ValueError(f"Missing payload member: {p}")
        raw = blobs[p]
        if len(raw) != entry["bytes"] or sha256_bytes(raw) != entry["sha256"]:
            raise ValueError(f"Integrity mismatch for {p}")
    return manifest, blobs


def apply_update(bundle_path: Path, esp_dir: Path, pubkey: Path | None = None, *, allow_downgrade: bool = False) -> dict:
    manifest, blobs = verify_update(bundle_path, pubkey=pubkey)
    rev = int(manifest["revision"])
    st = load_guard(esp_dir)
    # Anti-brick A/B isolation: never overwrite the only known-good backup slot while a trial
    # update is still pending confirmation (`last_boot_healthy != 1` or `pending_slot != 0xFF`).
    if st["last_boot_healthy"] != 1 or st["pending_slot"] != 0xFF:
        raise RuntimeError(
            "Refusing update while an unconfirmed trial slot is active/pending "
            f"(active_slot={st['active_slot']}, pending_slot={st['pending_slot']}, last_boot_healthy={st['last_boot_healthy']}); "
            "reboot and confirm healthy or roll back first."
        )
    cur_rev = int(st["slot_a_rev"] if st["active_slot"] == 0 else st["slot_b_rev"])
    if not allow_downgrade and cur_rev > 0 and rev <= cur_rev:
        raise ValueError(f"Refusing downgrade/replay: bundle revision {rev} <= active revision {cur_rev}")
    target_slot = 1 if st["active_slot"] == 0 else 0
    slot_name = "slot_b" if target_slot == 1 else "slot_a"
    slots_root = esp_dir / "EFI/DAGU/slots"
    slot_dir = slots_root / slot_name
    tmp_dir = slots_root / (slot_name + ".staging")
    prev_dir = slots_root / (slot_name + ".prev")
    if tmp_dir.exists():
        shutil.rmtree(tmp_dir)
    if prev_dir.exists():
        shutil.rmtree(prev_dir)
    tmp_dir.mkdir(parents=True, exist_ok=True)

    for entry in manifest["files"]:
        dst = tmp_dir / entry["path"]
        _write_bytes_fsync(dst, blobs[entry["path"]])
        if sha256_bytes(dst.read_bytes()) != entry["sha256"]:
            shutil.rmtree(tmp_dir)
            raise RuntimeError(f"Read-back verification failed for {dst}")

    _write_bytes_fsync(tmp_dir / "slot-meta.json", (json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    _fsync_dir(tmp_dir)

    # Crash-safe slot swap: move old slot to .prev before placing .staging; restore on error
    had_old = slot_dir.exists()
    try:
        if had_old:
            slot_dir.replace(prev_dir)
        tmp_dir.replace(slot_dir)
        _fsync_dir(slots_root)
    except Exception:
        if had_old and prev_dir.exists() and not slot_dir.exists():
            prev_dir.replace(slot_dir)
        raise
    if prev_dir.exists():
        shutil.rmtree(prev_dir)
        _fsync_dir(slots_root)

    if target_slot == 0:
        st["slot_a_rev"] = rev
    else:
        st["slot_b_rev"] = rev
    st["active_slot"] = target_slot
    st["pending_slot"] = target_slot
    st["boot_attempts"] = 0
    st["last_boot_healthy"] = 0
    st["rollback_triggered"] = 0
    save_guard(esp_dir, st)
    return {"staged_slot": slot_name.upper(), "revision": rev, "signed": bool(pubkey is not None), "guard": st}


def simulate_boot(esp_dir: Path) -> dict:
    st = load_guard(esp_dir)
    rolled = False
    if st["last_boot_healthy"] == 0:
        if st["boot_attempts"] >= st["max_attempts"]:
            st["active_slot"] = 1 if st["active_slot"] == 0 else 0
            st["pending_slot"] = 0xFF
            st["boot_attempts"] = 0
            st["last_boot_healthy"] = 1
            st["rollback_triggered"] = 1
            rolled = True
        else:
            st["boot_attempts"] += 1
    save_guard(esp_dir, st)
    return {"boot_slot": "SLOT_B" if st["active_slot"] == 1 else "SLOT_A", "rolled_back": rolled, "guard": st}


def mark_healthy(esp_dir: Path) -> dict:
    st = load_guard(esp_dir)
    st["pending_slot"] = 0xFF
    st["boot_attempts"] = 0
    st["last_boot_healthy"] = 1
    st["rollback_triggered"] = 0
    save_guard(esp_dir, st)
    return st


def manual_rollback(esp_dir: Path) -> dict:
    st = load_guard(esp_dir)
    st["active_slot"] = 1 if st["active_slot"] == 0 else 0
    st["pending_slot"] = 0xFF
    st["boot_attempts"] = 0
    st["last_boot_healthy"] = 1
    st["rollback_triggered"] = 1
    save_guard(esp_dir, st)
    return st


def cmd_self_test(_args: argparse.Namespace) -> None:
    uefi_img = ROOT / "out/uefi/Mu-dagu-DEBUG.img"
    userland_addon = ROOT / "out/dagu-userland.ngpuadd2"
    with tempfile.TemporaryDirectory() as td:
        work = Path(td)
        esp = work / "esp"
        priv = work / "updater-priv.pem"
        pub = work / "updater-pub.pem"
        ed25519_keygen(priv, pub)

        if not uefi_img.is_file():
            uefi_img = work / "synth-uefi.img"
            uefi_img.write_bytes(b"ANDROID!" + b"\x00" * 4096)
        if not userland_addon.is_file():
            userland_addon = work / "synth-userland.ngpuadd2"
            userland_addon.write_bytes(b"NGPUADD2" + b"\x00" * 1024)

        # 1. Pack & apply Ed25519-signed rev 2 onto inactive Slot B
        upd2 = work / "dagu-update-rev2.daguupd"
        p2 = pack_update(2, uefi_img, userland_addon, None, upd2, sign_key=priv)
        assert p2["signed"] is True
        res2 = apply_update(upd2, esp, pubkey=pub)
        assert res2["staged_slot"] == "SLOT_B" and res2["guard"]["last_boot_healthy"] == 0

        # 2. Simulate 2 consecutive failed boots -> 3rd boot auto-rolls back to Slot A
        b1 = simulate_boot(esp)
        assert b1["boot_slot"] == "SLOT_B" and not b1["rolled_back"] and b1["guard"]["boot_attempts"] == 1
        b2 = simulate_boot(esp)
        assert b2["boot_slot"] == "SLOT_B" and not b2["rolled_back"] and b2["guard"]["boot_attempts"] == 2
        b3 = simulate_boot(esp)
        assert b3["boot_slot"] == "SLOT_A" and b3["rolled_back"] and b3["guard"]["rollback_triggered"] == 1

        # 3. Pack & apply signed rev 3 onto Slot B (atomic backup-swap over old Slot B!) -> commit healthy
        upd3 = work / "dagu-update-rev3.daguupd"
        pack_update(3, uefi_img, userland_addon, None, upd3, sign_key=priv)
        res3 = apply_update(upd3, esp, pubkey=pub)
        assert res3["staged_slot"] == "SLOT_B" and res3["revision"] == 3
        b4 = simulate_boot(esp)
        assert b4["boot_slot"] == "SLOT_B" and not b4["rolled_back"]
        st = mark_healthy(esp)
        assert st["active_slot"] == 1 and st["last_boot_healthy"] == 1 and st["boot_attempts"] == 0

        # 4. Payload tamper check (SHA-256)
        bad = work / "tampered-payload.daguupd"
        m_ok, b_ok = verify_update(upd3, pubkey=pub)
        first_file = m_ok["files"][0]["path"]
        corrupt_payload = bytearray(b_ok[first_file])
        corrupt_payload[0] ^= 0xFF
        b_tamper = dict(b_ok)
        b_tamper[first_file] = bytes(corrupt_payload)
        with tarfile.open(bad, "w:gz") as tf:
            for name, data in b_tamper.items():
                ti = tarfile.TarInfo(name=name)
                ti.size = len(data)
                ti.mode = 0o644
                tf.addfile(ti, io.BytesIO(data))
        try:
            verify_update(bad, pubkey=pub)
            raise AssertionError("Tampered payload was not rejected")
        except ValueError as exc:
            assert "Integrity mismatch" in str(exc)

        # 5. Forged manifest+recomputed SHA-256 check (Ed25519 MUST reject!)
        forged = work / "forged-manifest.daguupd"
        forged_m = dict(m_ok)
        forged_m["revision"] = 999
        b_forged = dict(b_ok)
        b_forged["manifest.json"] = (json.dumps(forged_m, indent=2) + "\n").encode("utf-8")
        with tarfile.open(forged, "w:gz") as tf:
            for name, data in b_forged.items():
                ti = tarfile.TarInfo(name=name)
                ti.size = len(data)
                ti.mode = 0o644
                tf.addfile(ti, io.BytesIO(data))
        try:
            verify_update(forged, pubkey=pub)
            raise AssertionError("Forged manifest was not rejected by Ed25519")
        except ValueError as exc:
            assert "signature" in str(exc).lower()

        # 6. Unsigned bundle rejected when pubkey is enforced
        unsigned = work / "unsigned.daguupd"
        pack_update(4, uefi_img, None, None, unsigned, sign_key=None)
        try:
            verify_update(unsigned, pubkey=pub)
            raise AssertionError("Unsigned bundle was not rejected when --pubkey enforced")
        except ValueError as exc:
            assert "Unsigned" in str(exc)

        # 7. Decompression bomb limit check
        try:
            verify_update(upd3, pubkey=pub, max_member_bytes=4096)
            raise AssertionError("Oversized member was not rejected")
        except ValueError as exc:
            assert "limit" in str(exc).lower()

    print(f"PASS: dagu-updater self-test (Ed25519 signed A/B + atomic swap + 2x auto-rollback + forged-manifest/unsigned/bomb/tamper rejected, bundle={p2['bytes']} B)")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_kg = sub.add_parser("keygen", help="Generate a local Ed25519 signing keypair (keep private key out of git)")
    p_kg.add_argument("--private", type=Path, required=True)
    p_kg.add_argument("--public", type=Path, required=True)

    p_pack = sub.add_parser("pack", help="Pack a local offline .daguupd incremental update bundle")
    p_pack.add_argument("--revision", type=int, required=True)
    p_pack.add_argument("--uefi", type=Path, default=None)
    p_pack.add_argument("--userland", type=Path, default=None)
    p_pack.add_argument("--kernel", type=Path, default=None)
    p_pack.add_argument("--sign-key", type=Path, default=None, help="Optional Ed25519 private PEM to sign manifest.json")
    p_pack.add_argument("--out", type=Path, required=True)

    p_ver = sub.add_parser("verify", help="Verify SHA-256, target metadata, and optional Ed25519 signature")
    p_ver.add_argument("bundle", type=Path)
    p_ver.add_argument("--pubkey", type=Path, default=None, help="Enforce Ed25519 manifest.sig verification with public PEM")

    p_app = sub.add_parser("apply", help="Apply update atomically to inactive A/B slot and arm Boot Guard")
    p_app.add_argument("bundle", type=Path)
    p_app.add_argument("--esp-dir", type=Path, required=True)
    p_app.add_argument("--pubkey", type=Path, default=None, help="Enforce Ed25519 manifest.sig verification with public PEM")

    for cname in ("simulate-boot", "mark-healthy", "rollback", "status"):
        p_c = sub.add_parser(cname)
        p_c.add_argument("--esp-dir", type=Path, required=True)

    sub.add_parser("self-test", help="Run full Ed25519 signed offline A/B update + auto-rollback self-test")

    args = ap.parse_args()
    if args.cmd == "keygen":
        ed25519_keygen(args.private, args.public)
        print(json.dumps({"private": str(args.private), "public": str(args.public)}, indent=2))
    elif args.cmd == "pack":
        print(json.dumps(pack_update(args.revision, args.uefi, args.userland, args.kernel, args.out, sign_key=args.sign_key), indent=2))
    elif args.cmd == "verify":
        m, _ = verify_update(args.bundle, pubkey=args.pubkey)
        print(json.dumps(m, indent=2))
    elif args.cmd == "apply":
        print(json.dumps(apply_update(args.bundle, args.esp_dir, pubkey=args.pubkey), indent=2))
    elif args.cmd == "simulate-boot":
        print(json.dumps(simulate_boot(args.esp_dir), indent=2))
    elif args.cmd == "mark-healthy":
        print(json.dumps(mark_healthy(args.esp_dir), indent=2))
    elif args.cmd == "rollback":
        print(json.dumps(manual_rollback(args.esp_dir), indent=2))
    elif args.cmd == "status":
        print(json.dumps(load_guard(args.esp_dir), indent=2))
    elif args.cmd == "self-test":
        cmd_self_test(args)


if __name__ == "__main__":
    main()
