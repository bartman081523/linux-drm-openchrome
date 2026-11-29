#!/bin/bash
# is_window_decompressed.sh - run with sudo. Read-only.
#
# Question: is the 0xF0000 window the *chip content* or a *shadow copy* of it?
# If the window is decompressed firmware in RAM, it must look like code and
# contain plain text, while the dump is compressed and does not - at the same
# offsets. This measures that instead of assuming it.
set -u
DUMP=${1:-/root/e5010-fw-20261129-224516/dump1.bin}

python3 - "$DUMP" <<'PY'
import mmap, os, sys, re

dump = open(sys.argv[1], "rb").read()
fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
m = mmap.mmap(fd, 0x10000, mmap.MAP_SHARED, mmap.PROT_READ, offset=0xF0000)
win = m[:]
m.close(); os.close(fd)

def printable_ratio(b):
    return sum(1 for c in b if 32 <= c < 127) / max(1, len(b))

print("### 1. readability at the SAME offsets")
print("  %-10s %-12s %-12s" % ("offset", "window", "chip dump"))
for off in (0x0000, 0x0100, 0x1000, 0x8000, 0xC000, 0xE000, 0xF000):
    print("  0x%05x    %-12.3f %-12.3f" % (off, printable_ratio(win[off:off+512]),
                                          printable_ratio(dump[-0x10000+off:][:512])))

print()
print("### 2. whole-window readability")
print("  window 0xF0000..0xFFFFF printable: %.3f" % printable_ratio(win))
print("  chip  dump  0x70000..0x7FFFF printable: %.3f" % printable_ratio(dump[-0x10000:]))

print()
print("### 3. does the window contain strings the dump also carries?")
for s in (b"Phoenix", b"TrustedCore", b"System BIOS", b"CMOS", b"PCI"):
    wi = win.find(s)
    di = dump.find(s)
    print("  %-12s window:%s  dump:%s" % (s.decode(),
          ("0x%05x" % wi) if wi >= 0 else "no",
          ("0x%05x" % di) if di >= 0 else "no"))

print()
print("### 4. extract readable strings from the window")
pats = re.findall(rb"[\x20-\x7e]{6,}", win)
print("  %d strings, longest %d chars" % (len(pats), max((len(p) for p in pats), default=0)))
for p in pats[:12]:
    print("    %r" % p[:60])

print()
print("### 5. verdict by measurement")
wr = printable_ratio(win)
dr = printable_ratio(dump[-0x10000:])
if wr > 0.35 and dr < 0.25:
    print("  RESULT window-is-shadow  OK  window is text/code, chip block is not")
    print("  -> the dump is the chip's stored (compressed) image; the window is")
    print("     the decompressed copy the firmware builds in shadow RAM.")
    print("     A dump/window byte comparison therefore CANNOT match, and the")
    print("     fact that it does not is expected, not an error.")
elif abs(wr - dr) < 0.1:
    print("  RESULT window-is-shadow  INCONCLUSIVE  similar readability %.3f vs %.3f" % (wr, dr))
else:
    print("  RESULT window-is-shadow  UNEXPECTED  window %.3f dump %.3f" % (wr, dr))
PY
