#!/bin/bash
# explain_alias.sh - run with sudo. Read-only.
# Why does the 0xF0000 window not appear verbatim in the 512 KiB dump?
# Candidate explanations:
#   a) the boot window is a *copy* that the chipset serves from a different offset
#   b) the firmware decompresses into RAM and the window is the decompressed form
#   c) I compared the wrong 64 KiB slice
# Test all three instead of picking one.
set -u
DUMP=${1:-/root/e5010-fw-20261129-224516/dump1.bin}

echo "############ A. dump structure: where is the boot block? ############"
python3 - "$DUMP" <<'PY'
import sys, collections
d = open(sys.argv[1], "rb").read()
n = len(d)
print("size %d, blocks of 64 KiB: %d" % (n, n // 65536))
for i in range(0, n, 65536):
    blk = d[i:i+65536]
    c = collections.Counter(blk)
    ff = c[0xff] / len(blk)
    print("  0x%05x..0x%05x  distinct=%3d  0xFF=%.3f  first8=%s" %
          (i, i+65535, len(c), ff, blk[:8].hex()))
PY

echo
echo "############ B. is the live window equal to ANY 64 KiB slice of the dump? ############"
python3 - "$DUMP" <<'PY'
import mmap, os, sys
dump = open(sys.argv[1], "rb").read()
fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
m = mmap.mmap(fd, 0x10000, mmap.MAP_SHARED, mmap.PROT_READ, offset=0xF0000)
win = m[:]
m.close(); os.close(fd)
print("window sha256-equivalent length %d, first16 %s" % (len(win), win[:16].hex()))
hits = []
for i in range(0, len(dump) - 65536 + 1, 4096):
    if dump[i:i+65536] == win:
        hits.append(i)
print("full 64 KiB matches at:", hits or "none")
# Also check a 4 KiB probe every 4 KiB, to catch an offset shift.
probe = win[:4096]
h = [i for i in range(0, len(dump) - 4096 + 1, 4096) if dump[i:i+4096] == probe]
print("first 4 KiB of window matches at:", h[:10] or "none")
# And the reverse: does the dump's top 64 KiB equal the window?
print("dump top 64K first16: %s" % dump[-65536:][:16].hex())
print("dump top 64K == window:", dump[-65536:] == win)
PY

echo
echo "############ C. what does the window look like vs the dump tail? ############"
python3 - "$DUMP" <<'PY'
import mmap, os, sys
dump = open(sys.argv[1], "rb").read()
fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
m = mmap.mmap(fd, 0x10000, mmap.MAP_SHARED, mmap.PROT_READ, offset=0xF0000)
win = m[:]
m.close(); os.close(fd)
tail = dump[-65536:]
print("offset  window[0:16]            dump_tail[0:16]")
for off in (0, 0x100, 0x1000, 0x8000, 0xF000, 0xFFF0):
    print("0x%05x  %-24s %-24s %s" % (off, win[off:off+8].hex(), tail[off:off+8].hex(),
          "same" if win[off:off+8] == tail[off:off+8] else "DIFF"))
# Are they related at all? count differing bytes.
diff = sum(1 for a, b in zip(win, tail) if a != b)
print("bytes differing in 64 KiB: %d of 65536 (%.1f%%)" % (diff, 100.0*diff/65536))
PY

echo
echo "############ D. does the firmware shadow/decompress at boot? ############"
dmesg | grep -iE "BIOS|shadow|e820|reserve.*f0000|efi=" | head -8
echo "--- e820 at the top of RAM ---"
dmesg | grep -iE "BIOS-e820" | tail -8
