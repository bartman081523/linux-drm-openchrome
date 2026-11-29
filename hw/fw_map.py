#!/usr/bin/env python3
"""Structure and string map of a real firmware dump. Read-only analysis.

Why this exists: earlier notes in this repo described the e5010 image as
"fully compressed, no readable strings". The measured dump contradicts that for
the top 128 KiB, so the image needs a fresh, honest map.
"""
import sys
import re
import collections

path = sys.argv[1] if len(sys.argv) > 1 else "e5010_bios_pm49fl004.bin"
d = open(path, "rb").read()
n = len(d)

print("image : %s" % path)
print("size  : %d bytes (%.0f KiB)" % (n, n / 1024))

print()
print("=== reset vector ===")
print("  last 16 bytes: %s" % d[-16:].hex(" "))
op = d[-16]
if op == 0xEA:
    off = int.from_bytes(d[-14:-12], "little")
    seg = int.from_bytes(d[-12:-10], "little")
    print("  far jump -> %04x:%04x" % (seg, off))
elif op == 0xE9:
    rel = int.from_bytes(d[-15:-12], "little", signed=True)
    print("  near jump -> 0x%05x" % (n - 16 + 3 + rel))

print()
print("=== 16 KiB blocks: entropy and readability ===")
print("  %-14s %-8s %-6s %-8s %s" % ("range", "entropy", "uniqu", "print", "note"))
for i in range(0, n, 16384):
    blk = d[i:i + 16384]
    c = collections.Counter(blk)
    ent = 0.0
    for v in c.values():
        p = v / len(blk)
        ent -= p * __import__("math").log2(p)
    pr = sum(1 for b in blk if 32 <= b < 127) / len(blk)
    note = ""
    if ent > 7.95:
        note = "compressed"
    elif ent < 6.5:
        note = "structured"
    print("  0x%05x-0x%05x %-8.2f %-6d %-8.3f %s" % (i, i + len(blk) - 1, ent, len(c), pr, note))

print()
print("=== readable strings, top 128 KiB only ===")
top = d[-131072:]
pats = [(m.start() + n - 131072, m.group()) for m in re.finditer(rb"[\x20-\x7e]{5,}", top)]
print("  %d strings" % len(pats))
seen = set()
shown = 0
for off, s in pats:
    key = s[:20]
    if key in seen:
        continue
    seen.add(key)
    if len(s) >= 6:
        print("  0x%05x  %r" % (off, s[:70]))
        shown += 1
    if shown >= 45:
        break

print()
print("=== option-ROM / vendor blocks ===")
for sig, name in ((b"\x55\xaa", "55AA (ROM/option marker)"), (b"$PnP", "$PnP"),
                  (b"BCPSEGME", "BCPSEGME"), (b"BCPMPT", "BCPMPT")):
    hits = [m.start() for m in re.finditer(re.escape(sig), d)]
    print("  %-28s %d hit(s) %s" % (name, len(hits), ["0x%05x" % h for h in hits[:6]]))
