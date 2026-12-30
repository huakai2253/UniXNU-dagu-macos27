#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""NGPUADD2 container & Apple TrustCache v2 bundle primitives for Xiaomi Pad 5 Pro 12.4
(dagu, SM8250-AC) TurnipMetal.bundle + macOS 27.3.1 userland packaging.

Provides lossless NGPUADD2 pack/unpack and TrustCache v2 validation/generation used by
scripts/build-dagu-turnip-metal.py, scripts/build-dagu-userland.py, and scripts/check-dagu.py.
"""
from __future__ import annotations

import argparse
import re
import struct
import uuid
import zlib
from pathlib import Path


def pad8(data: bytes) -> bytes:
    return data + bytes(-len(data) % 8)


def parse_cdhash(output: str) -> str:
    m = re.search(r"^CDHash=([0-9a-f]{40})$", output, re.M)
    if not m:
        raise SystemExit(f"Failed to parse CDHash from signer output:\n{output}")
    if not re.search(r"^Page size=4096$", output, re.M):
        raise SystemExit(f"Expected 4096-byte page size:\n{output}")
    return m.group(1)


def extract_ngpuadd2(path: Path) -> list[tuple[str, int, bytes]]:
    raw = path.read_bytes()
    if len(raw) < 24:
        raise ValueError(f"Invalid NGPUADD2 file (truncated header): {path}")
    magic, count, zero, total = struct.unpack_from("<8sIIQ", raw, 0)
    if magic != b"NGPUADD2" or zero != 0 or total != len(raw):
        raise ValueError(f"Invalid NGPUADD2 file: {path}")
    off = 24
    entries: list[tuple[str, int, bytes]] = []
    for _ in range(count):
        if off + 24 > len(raw):
            raise ValueError(f"Truncated NGPUADD2 entry header at offset {off}: {path}")
        plen, mode, size, csize = struct.unpack_from("<IIQQ", raw, off)
        off += 24
        if plen < 1 or plen > 160 or off + ((plen + 7) & ~7) > len(raw):
            raise ValueError(f"Invalid NGPUADD2 path length ({plen}) at offset {off}: {path}")
        name = raw[off : off + plen - 1].decode("utf-8")
        if name.startswith("/") or "\\" in name or ".." in name.split("/"):
            raise ValueError(f"Unsafe path in NGPUADD2 archive: {name!r}")
        off += (plen + 7) & ~7
        if off + ((csize + 7) & ~7) > len(raw):
            raise ValueError(f"Truncated NGPUADD2 compressed body for {name!r}: {path}")
        body = zlib.decompress(raw[off : off + csize])
        if len(body) != size:
            raise ValueError(f"NGPUADD2 size mismatch for {name!r}: expected {size}, got {len(body)}")
        off += (csize + 7) & ~7
        entries.append((name, mode, body))
    return entries


def pack_ngpuadd2(entries: list[tuple[str, int, bytes]]) -> bytes:
    body = bytearray()
    for name, mode, data in entries:
        encoded = name.encode("utf-8") + b"\x00"
        if len(encoded) > 160 or ".." in name.split("/") or name.startswith("/"):
            raise SystemExit(f"Bad addon path: {name}")
        packed = zlib.compress(data, 9)
        body += struct.pack("<IIQQ", len(encoded), mode, len(data), len(packed)) + pad8(encoded) + pad8(packed)
    return b"NGPUADD2" + struct.pack("<IIQ", len(entries), 0, 24 + len(body)) + bytes(body)


def valid_trustcache_bundle(data: bytes) -> bool:
    if len(data) < 4:
        return False
    count = struct.unpack_from("<I", data, 0)[0]
    if not 0 < count <= 128 or len(data) < 4 + 4 * count:
        return False
    for index in range(count):
        start = struct.unpack_from("<I", data, 4 + 4 * index)[0]
        end = struct.unpack_from("<I", data, 8 + 4 * index)[0] if index + 1 < count else len(data)
        if start < 4 + 4 * count or (start & 3) or end > len(data) or end - start < 24:
            return False
        if struct.unpack_from("<I", data, start)[0] != 2:
            return False
        entries = struct.unpack_from("<I", data, start + 20)[0]
        if end - start != 24 + entries * 24:
            return False
        for entry in range(entries):
            at = start + 24 + entry * 24
            if not 1 <= data[at + 20] <= 4:
                return False
            if entry and data[at - 24 : at - 4] >= data[at : at + 20]:
                return False
    return True


def build_trustcache(base_tc: Path, extra_cdhashes: list[str], out_tc: Path) -> None:
    raw = base_tc.read_bytes()
    orig_count = struct.unpack_from("<I", raw, 0)[0]
    offs = struct.unpack_from(f"<{orig_count}I", raw, 4)
    modules = []
    for i in range(orig_count):
        s = offs[i]
        e = offs[i + 1] if i + 1 < orig_count else len(raw)
        modules.append(raw[s:e])

    hashes = sorted({bytes.fromhex(h) for h in extra_cdhashes})
    ident = uuid.uuid5(uuid.NAMESPACE_URL, "org.dagu.macos27.owner:" + "".join(h.hex() for h in hashes))
    own_mod = struct.pack("<I16sI", 2, ident.bytes, len(hashes)) + b"".join(h + bytes([2, 0, 0, 0]) for h in hashes)
    modules.append(own_mod)

    n = len(modules)
    cursor = 4 + 4 * n
    starts = []
    for m in modules:
        starts.append(cursor)
        cursor += len(m)
    bundle = struct.pack(f"<{1 + n}I", n, *starts) + b"".join(modules)
    if not valid_trustcache_bundle(bundle):
        raise SystemExit("Generated TrustCache bundle failed loader validation!")
    out_tc.write_bytes(bundle)
    print(f"PASS: TrustCache {out_tc} ({len(bundle)} B, {n} modules, owner module has {len(hashes)} CDHashes)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--inspect", type=Path, required=True, help="Inspect and verify an NGPUADD2 container")
    args = ap.parse_args()
    entries = extract_ngpuadd2(args.inspect)
    for name, mode, data in entries:
        print(f"  {mode:o} {len(data):>10} {name}")
    print(f"PASS: {args.inspect} ({len(entries)} files verified)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
