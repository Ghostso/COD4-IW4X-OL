# -*- coding: utf-8 -*-
"""Classify IFS entry-table slots in engine_319_clean.bin.

Layout (from 0x49CA70):
  bucket[0x1D4C0]  at 0x1E2D338, each a slot number (or 0)
  entry[0x1D4C0]   at 0x239B120, 28 bytes each; entry[0] is the name pointer
  entry.next       at +0x14
"""
import struct

IMG = r"D:\BaiduNetdiskDownload\使命召唤OL\CODOL_DEDICATED_319_20261130\engine_319_clean.bin"
BUCKETS = 0x1D4C0
BUCKET_VA = 0x1E2D338
ENTRY_VA = 0x239B120
BASE = 0x400000
IMG_END = 0xEA59000

d = open(IMG, "rb").read()


def rd(va):
    o = va - BASE
    if o < 0 or o + 4 > len(d):
        return None
    return struct.unpack_from("<I", d, o)[0]


def read_cstr(va, n=64):
    o = va - BASE
    if o < 0 or o >= len(d):
        return None
    end = d.find(b"\x00", o, o + n)
    if end < 0:
        return None
    return d[o:end]


used_buckets = 0
bad_slots = 0
good_entries = 0
bad_entries = 0
samples = []

for i in range(BUCKETS):
    slot = rd(BUCKET_VA + i * 4)
    if slot is None:
        continue
    if slot == 0:
        continue
    used_buckets += 1
    if slot >= BUCKETS:
        bad_slots += 1
        continue
    # walk the chain
    cur = slot
    hops = 0
    while cur and hops < 16:
        ent = ENTRY_VA + cur * 28
        name = rd(ent)
        if name is None:
            bad_entries += 1
            break
        if BASE <= name < IMG_END:
            s = read_cstr(name)
            if s and len(s) > 0:
                good_entries += 1
                if len(samples) < 12:
                    samples.append((i, cur, s))
            else:
                bad_entries += 1
        else:
            bad_entries += 1
        nxt = rd(ent + 0x14)
        if nxt is None or nxt == cur:
            break
        cur = nxt
        hops += 1

print("buckets used      :", used_buckets)
print("bad slot numbers  :", bad_slots)
print("good entries      :", good_entries)
print("bad entries       :", bad_entries)
print("samples:")
for b, s, nm in samples:
    print("  bucket %#x slot %#x -> %r" % (b, s, nm))
