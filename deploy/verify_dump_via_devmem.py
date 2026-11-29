#!/usr/bin/env python3
"""Independent check that the dump IS the chip content.

flashrom read the chip through its own LPC/FWH access path. This reads the same
chip through the chipset's memory-mapped window at 0xFFF80000 and compares the
two byte for byte. Two completely different access paths agreeing is much
stronger evidence than flashrom agreeing with itself.

Read-only. Requires iomem=relaxed and root.
"""
import mmap
import os
import sys
import hashlib

DUMP = sys.argv[1] if len(sys.argv) > 1 else "/root/e5010-fw-20261129-224516/dump1.bin"
BASE = 0xFFF80000
SIZE = 524288

dump = open(DUMP, "rb").read()
print("dump   : %s" % DUMP)
print("size   : %d bytes" % len(dump))
print("sha256 : %s" % hashlib.sha256(dump).hexdigest())

fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
try:
    m = mmap.mmap(fd, SIZE, mmap.MAP_SHARED, mmap.PROT_READ, offset=BASE)
    live = m[:]
    m.close()
except OSError as e:
    print("RESULT mem-window  FAIL  mmap 0x%08X: %s" % (BASE, e))
    os.close(fd)
    sys.exit(1)
finally:
    try:
        os.close(fd)
    except OSError:
        pass

print("window : 0x%08X .. 0x%08X" % (BASE, BASE + SIZE - 1))
print("sha256 : %s" % hashlib.sha256(live).hexdigest())
print("first16 dump=%s" % dump[:16].hex())
print("first16 live=%s" % live[:16].hex())

if live == dump:
    print()
    print("RESULT dump-is-chip  OK  512 KiB identical through a second access path")
    print("        flashrom (LPC/FWH) and the chipset memory window agree exactly.")
    sys.exit(0)

diff = [i for i in range(0, SIZE, 1) if dump[i] != live[i]]
print()
print("bytes differing: %d of %d (%.3f%%)" % (len(diff), SIZE, 100.0 * len(diff) / SIZE))
if diff:
    print("first 10 differing offsets: %s" % ["0x%05x" % o for o in diff[:10]])
# Per 64 KiB block, so a partially decoded window is visible instead of a
# single opaque number.
print()
print("per 64 KiB block:")
for b in range(0, SIZE, 65536):
    blk_d = dump[b:b + 65536]
    blk_l = live[b:b + 65536]
    n = sum(1 for x, y in zip(blk_d, blk_l) if x != y)
    print("  0x%05x  differ=%6d %s" % (b, n, "same" if n == 0 else ""))
print()
print("RESULT dump-is-chip  DIFF")
sys.exit(1)
