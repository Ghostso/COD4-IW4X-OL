# -*- coding: utf-8 -*-
"""Append the engine image to codol_dedi.exe with a 64-byte footer.

Layout:  [ host PE ][ engine image ][ footer ]
footer = < 8s magic | I version | I reserved | Q offset | Q size | 32s sha256 >
"""
from __future__ import annotations
import argparse
import hashlib
import struct
import sys
from pathlib import Path

MAGIC = b"OLENG319"
FOOTER = struct.Struct("<8sIIQQ32s")
assert FOOTER.size == 64


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", type=Path, required=True, help="unpacked host exe")
    ap.add_argument("--image", type=Path, required=True, help="engine_319_clean.bin")
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()

    host = a.exe.read_bytes()
    img = a.image.read_bytes()
    if not img.startswith(b"MZ"):
        raise SystemExit("engine image is not a PE")
    sha = hashlib.sha256(img).digest()
    offset = len(host)
    footer = FOOTER.pack(MAGIC, 1, 0, offset, len(img), sha)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(host + img + footer)
    print("packed %s" % a.out)
    print("  host    : %d bytes" % len(host))
    print("  engine  : %d bytes @ 0x%x" % (len(img), offset))
    print("  sha256  : %s" % sha.hex().upper())
    print("  total   : %d bytes" % (len(host) + len(img) + FOOTER.size))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
