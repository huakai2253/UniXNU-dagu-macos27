#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Download and verify individual partitions (e.g. xbl.elf) from an official Xiaomi
dagu HyperOS A/B Recovery OTA ZIP over HTTP Range requests without downloading the
entire 4.6 GB archive.

Uses only the Python standard library (zero external dependencies):
  - Reads the ZIP64 Central Directory via HTTP Range to locate `payload.bin`.
  - Parses the ChromeOS/Android `CrAU` v2 `DeltaArchiveManifest` protobuf wire format.
  - Fetches only the byte ranges needed for the requested partition(s), decompresses
    REPLACE / REPLACE_BZ / REPLACE_XZ / ZERO operations, and verifies the full
    partition SHA-256 against the signed manifest's `new_partition_info.hash`.

Default official source (Xiaomi Pad 5 Pro 12.4 China, OS2.0.10.0.ULZCNXM, Android 14):
  https://cdnorg.d.miui.com/OS2.0.10.0.ULZCNXM/dagu-ota_full-OS2.0.10.0.ULZCNXM-user-14.0-041e9e8347.zip
"""
from __future__ import annotations

import argparse
import bz2
import hashlib
import lzma
import struct
import sys
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path

DEFAULT_OTA_URL = (
    "https://cdnorg.d.miui.com/OS2.0.10.0.ULZCNXM/"
    "dagu-ota_full-OS2.0.10.0.ULZCNXM-user-14.0-041e9e8347.zip"
)
DEFAULT_OTA_MD5 = "041e9e8347d13fadf5e2bf06ea269f3c"

# InstallOperation.Type values from update_metadata.proto
OP_REPLACE = 0
OP_REPLACE_BZ = 1
OP_ZERO = 6
OP_DISCARD = 7
OP_REPLACE_XZ = 8
OP_ZSTD = 14


@dataclass
class Extent:
    start_block: int = 0
    num_blocks: int = 0


@dataclass
class InstallOp:
    op_type: int = 0
    data_offset: int = 0
    data_length: int = 0
    dst_extents: list[Extent] = field(default_factory=list)
    data_sha256_hash: bytes = b""


@dataclass
class PartitionUpdate:
    name: str = ""
    new_size: int = 0
    new_hash: bytes = b""
    ops: list[InstallOp] = field(default_factory=list)


# ---- Minimal stdlib-only Protobuf wire decoder ----

def _read_varint(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7


def _iter_fields(buf: bytes):
    pos = 0
    end = len(buf)
    while pos < end:
        tag, pos = _read_varint(buf, pos)
        field_num = tag >> 3
        wire = tag & 7
        if wire == 0:
            val, pos = _read_varint(buf, pos)
            yield field_num, wire, val
        elif wire == 1:
            yield field_num, wire, buf[pos:pos + 8]
            pos += 8
        elif wire == 2:
            ln, pos = _read_varint(buf, pos)
            yield field_num, wire, buf[pos:pos + ln]
            pos += ln
        elif wire == 5:
            yield field_num, wire, buf[pos:pos + 4]
            pos += 4
        else:
            raise ValueError(f"Unsupported protobuf wire type {wire}")


def _parse_extent(buf: bytes) -> Extent:
    ext = Extent()
    for fnum, wire, val in _iter_fields(buf):
        if fnum == 1 and wire == 0:
            ext.start_block = val
        elif fnum == 2 and wire == 0:
            ext.num_blocks = val
    return ext


def _parse_op(buf: bytes) -> InstallOp:
    op = InstallOp()
    for fnum, wire, val in _iter_fields(buf):
        if fnum == 1 and wire == 0:
            op.op_type = val
        elif fnum == 2 and wire == 0:
            op.data_offset = val
        elif fnum == 3 and wire == 0:
            op.data_length = val
        elif fnum == 6 and wire == 2:
            op.dst_extents.append(_parse_extent(val))
        elif fnum == 8 and wire == 2:
            op.data_sha256_hash = val
    return op


def _parse_part_info(buf: bytes) -> tuple[int, bytes]:
    size = 0
    h = b""
    for fnum, wire, val in _iter_fields(buf):
        if fnum == 1 and wire == 0:
            size = val
        elif fnum == 2 and wire == 2:
            h = val
    return size, h


def _parse_partition(buf: bytes) -> PartitionUpdate:
    p = PartitionUpdate()
    for fnum, wire, val in _iter_fields(buf):
        if fnum == 1 and wire == 2:
            p.name = val.decode("utf-8", "replace")
        elif fnum == 7 and wire == 2:
            p.new_size, p.new_hash = _parse_part_info(val)
        elif fnum == 8 and wire == 2:
            p.ops.append(_parse_op(val))
    return p


def parse_manifest(buf: bytes) -> tuple[int, dict[str, PartitionUpdate]]:
    block_size = 4096
    parts: dict[str, PartitionUpdate] = {}
    for fnum, wire, val in _iter_fields(buf):
        if fnum == 3 and wire == 0:
            block_size = val
        elif fnum == 13 and wire == 2:
            p = _parse_partition(val)
            parts[p.name] = p
    return block_size, parts


# ---- HTTP Range reader ----

class HttpRangeFile:
    def __init__(self, url: str):
        self.url = url
        req = urllib.request.Request(url, method="HEAD", headers={"User-Agent": "curl/8.0"})
        with urllib.request.urlopen(req, timeout=30) as r:
            cl = r.headers.get("Content-Length")
            if not cl:
                raise RuntimeError("Server did not return Content-Length")
            self.size = int(cl)
            ar = (r.headers.get("Accept-Ranges") or "").lower()
            if "bytes" not in ar:
                raise RuntimeError(f"Server does not advertise Accept-Ranges: bytes (got {ar!r})")

    def _read_once(self, start: int, length: int) -> bytes:
        end = start + length - 1
        last_err = None
        for attempt in range(4):
            try:
                req = urllib.request.Request(
                    self.url,
                    headers={"Range": f"bytes={start}-{end}", "User-Agent": "curl/8.0"},
                )
                with urllib.request.urlopen(req, timeout=30) as r:
                    if getattr(r, "status", None) != 206:
                        raise RuntimeError(
                            f"Server ignored HTTP Range request (expected 206 Partial Content, got {getattr(r, 'status', None)})"
                        )
                    chunks = []
                    rem = length
                    while rem > 0:
                        c = r.read(min(262144, rem))
                        if not c:
                            break
                        chunks.append(c)
                        rem -= len(c)
                    data = b"".join(chunks)
                if len(data) == length:
                    return data
                last_err = RuntimeError(f"Short HTTP range read: expected {length}, got {len(data)}")
            except Exception as exc:
                last_err = exc
        raise last_err

    def read(self, start: int, length: int) -> bytes:
        chunk_sz = 4 * 1024 * 1024
        if length <= chunk_sz:
            return self._read_once(start, length)
        from concurrent.futures import ThreadPoolExecutor
        spans = [(start + off, min(chunk_sz, length - off), off) for off in range(0, length, chunk_sz)]
        out = bytearray(length)
        done = 0
        with ThreadPoolExecutor(max_workers=4) as pool:
            futs = [(pool.submit(self._read_once, s, ln), off, ln) for s, ln, off in spans]
            for fut, off, ln in futs:
                out[off:off + ln] = fut.result()
                done += ln
                print(f"  Range download: {done / 1048576:.1f} / {length / 1048576:.1f} MiB ({done * 100 // length}%)", flush=True)
        return bytes(out)


def locate_payload_in_zip(rf: HttpRangeFile) -> tuple[int, int]:
    tail_len = min(65536, rf.size)
    tail = rf.read(rf.size - tail_len, tail_len)
    eocd = tail.rfind(b"PK\x05\x06")
    if eocd < 0:
        raise RuntimeError("ZIP EOCD signature not found")
    cd_size, cd_off = struct.unpack_from("<II", tail, eocd + 12)
    if cd_off == 0xFFFFFFFF or cd_size == 0xFFFFFFFF:
        loc64 = tail.rfind(b"PK\x06\x07", 0, eocd)
        if loc64 < 0:
            raise RuntimeError("ZIP64 EOCD locator not found")
        eocd64_off = struct.unpack_from("<Q", tail, loc64 + 8)[0]
        eocd64 = rf.read(eocd64_off, 56)
        cd_size, cd_off = struct.unpack_from("<QQ", eocd64, 40)

    cd = rf.read(cd_off, cd_size)
    pos = 0
    while pos < len(cd):
        if cd[pos:pos + 4] != b"PK\x01\x02":
            break
        comp = struct.unpack_from("<H", cd, pos + 10)[0]
        csz, usz, nlen, elen, clen = struct.unpack_from("<IIHHH", cd, pos + 20)
        lho = struct.unpack_from("<I", cd, pos + 42)[0]
        name = cd[pos + 46:pos + 46 + nlen].decode("utf-8", "replace")
        extra = cd[pos + 46 + nlen:pos + 46 + nlen + elen]
        ep = 0
        while ep + 4 <= len(extra):
            hid, hsz = struct.unpack_from("<HH", extra, ep)
            if hid == 1:
                vals = extra[ep + 4:ep + 4 + hsz]
                vo = 0
                if usz == 0xFFFFFFFF:
                    usz = struct.unpack_from("<Q", vals, vo)[0]
                    vo += 8
                if csz == 0xFFFFFFFF:
                    csz = struct.unpack_from("<Q", vals, vo)[0]
                    vo += 8
                if lho == 0xFFFFFFFF:
                    lho = struct.unpack_from("<Q", vals, vo)[0]
                    vo += 8
            ep += 4 + hsz
        if name == "payload.bin":
            if comp != 0:
                raise RuntimeError(f"payload.bin is compressed (method={comp}), expected stored (0)")
            lh = rf.read(lho, 30)
            assert lh[:4] == b"PK\x03\x04"
            lnlen, lelen = struct.unpack_from("<HH", lh, 26)
            data_start = lho + 30 + lnlen + lelen
            return data_start, usz
        pos += 46 + nlen + elen + clen
    raise RuntimeError("payload.bin not found in OTA ZIP")


def extract_partition(
    rf: HttpRangeFile,
    data_base: int,
    block_size: int,
    part: PartitionUpdate,
    out_path: Path,
) -> str:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    buf = bytearray(part.new_size)
    data_ops = [op for op in part.ops if op.op_type not in (OP_ZERO, OP_DISCARD) and op.data_length > 0]
    # Coalesce all operations of this partition into a single HTTP Range request when span <= 256 MiB
    blob = None
    blob_start = 0
    if data_ops:
        min_off = min(op.data_offset for op in data_ops)
        max_end = max(op.data_offset + op.data_length for op in data_ops)
        if max_end - min_off <= 256 * 1024 * 1024:
            blob_start = min_off
            blob = rf.read(data_base + min_off, max_end - min_off)

    for op in part.ops:
        if op.op_type in (OP_ZERO, OP_DISCARD):
            continue
        if blob is not None:
            rel = op.data_offset - blob_start
            raw = blob[rel:rel + op.data_length]
        else:
            raw = rf.read(data_base + op.data_offset, op.data_length)
        if op.data_sha256_hash and hashlib.sha256(raw).digest() != op.data_sha256_hash:
            raise RuntimeError(f"Operation SHA-256 mismatch in partition {part.name}")
        if op.op_type == OP_REPLACE:
            dec = raw
        elif op.op_type == OP_REPLACE_BZ:
            dec = bz2.decompress(raw)
        elif op.op_type == OP_REPLACE_XZ:
            dec = lzma.decompress(raw)
        else:
            raise RuntimeError(f"Unsupported InstallOperation type {op.op_type} in {part.name}")

        src_off = 0
        for ext in op.dst_extents:
            dst_off = ext.start_block * block_size
            dst_len = ext.num_blocks * block_size
            write_end = min(dst_off + dst_len, part.new_size)
            n = max(0, write_end - dst_off)
            if src_off + n > len(dec):
                raise RuntimeError(
                    f"Decompressed payload too short in partition {part.name}: need {src_off + n}, got {len(dec)}"
                )
            buf[dst_off:dst_off + n] = dec[src_off:src_off + n]
            src_off += dst_len

    digest = hashlib.sha256(buf).digest()
    if part.new_hash and digest != part.new_hash:
        raise RuntimeError(
            f"Partition {part.name} SHA-256 mismatch: got {digest.hex()}, "
            f"expected {part.new_hash.hex()}"
        )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_name(out_path.name + ".tmp")
    tmp_path.write_bytes(buf)
    tmp_path.replace(out_path)
    return digest.hex()


def _board_pinned_sha256(part_name: str) -> str:
    """Return pinned SHA-256 from board.toml [firmware.image] for known partitions (xbl/abl), or ''."""
    board_toml = Path(__file__).resolve().parents[1] / "board.toml"
    if not board_toml.is_file():
        return ""
    import re
    m = re.search(rf'^{re.escape(part_name)}_sha256\s*=\s*"([0-9a-fA-F]{{64}})"', board_toml.read_text(encoding="utf-8"), re.M)
    return m.group(1).lower() if m else ""


def main() -> int:
    parser = argparse.ArgumentParser(description="Range-extract firmware partitions from official Xiaomi dagu OTA ZIP.")
    parser.add_argument("--url", default=DEFAULT_OTA_URL, help="Official Xiaomi OTA ZIP URL")
    parser.add_argument("--out-dir", default=".cache/firmware", help="Output directory (default: .cache/firmware)")
    parser.add_argument("--partitions", nargs="+", default=["xbl"], help="Partition names to extract (default: xbl)")
    parser.add_argument("--list", action="store_true", help="List all partitions in payload.bin and exit")
    args = parser.parse_args()

    rf = HttpRangeFile(args.url)
    payload_off, _ = locate_payload_in_zip(rf)
    hdr = rf.read(payload_off, 24)
    if hdr[:4] != b"CrAU":
        raise SystemExit(f"FAIL: bad payload magic {hdr[:4]!r}")
    ver, manifest_len, sig_len = struct.unpack_from(">QQI", hdr, 4)
    if ver != 2:
        raise SystemExit(f"FAIL: unsupported payload version {ver}")
    manifest_bytes = rf.read(payload_off + 24, manifest_len)
    data_base = payload_off + 24 + manifest_len + sig_len
    block_size, parts = parse_manifest(manifest_bytes)

    if args.list:
        print(f"payload.bin v{ver}, block_size={block_size}, {len(parts)} partitions:")
        for name in sorted(parts):
            p = parts[name]
            print(f"  {name:24s} {p.new_size:12d} B  sha256={p.new_hash.hex()[:16]}...")
        return 0

    out_dir = Path(args.out_dir)
    for name in args.partitions:
        if "/" in name or "\\" in name or ".." in name:
            raise SystemExit(f"FAIL: unsafe partition name '{name}'")
        if name not in parts:
            raise SystemExit(f"FAIL: partition '{name}' not found in payload.bin (use --list)")
        pinned = _board_pinned_sha256(name)
        if pinned and parts[name].new_hash and parts[name].new_hash.hex().lower() != pinned:
            raise SystemExit(
                f"FAIL: remote manifest {name} sha256 ({parts[name].new_hash.hex()}) != board.toml pinned ({pinned})"
            )
        p = parts[name]
        ext = ".elf" if name in ("xbl", "abl", "tz", "hyp", "aop", "devcfg", "keymaster", "uefisecapp", "xbl_config") else ".img"
        out_path = out_dir / f"{name}{ext}"
        print(f"Downloading {name} ({p.new_size} bytes, {len(p.ops)} ops) -> {out_path} ...")
        digest = extract_partition(rf, data_base, block_size, p, out_path)
        print(f"PASS: {out_path} verified sha256={digest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
