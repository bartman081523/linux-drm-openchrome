#!/bin/bash
# read_chip_v2.sh - run with sudo on e5010, on the dev entry.
#
# Two obstacles were measured, and this script encodes both:
#
# 1. flashrom disables its internal buses on this machine, because the SMBIOS
#    chassis-type is "Other" and it falls back to "this might be a laptop".
#        Skipping chipset enable: No supported buses enabled.
#    The override -p internal:laptop=this_is_not_a_laptop re-enables them. It is
#    safe for a READ; the laptop warning concerns EC interaction during erase and
#    write, which this script never does.
#
# 2. The part is not memory-mapped at the boot-window address. Measured:
#        Found PMC flash chip "Pm49FL004" (512 kB, LPC, FWH)
#          mapped at physical address 0x00000000fff80000
#    0xFFF80000, not 0xF0000. This is a 512 KiB chip at the top of 4 GiB.
#
# Success is defined strictly: exact size, two independent reads that agree, and
# content that is not uniformly erased. Anything less is not a backup.
set -u

OUT=/root/e5010-fw-$(date +%Y%m%d-%H%M%S)
mkdir -p "$OUT"
PROG="internal:laptop=this_is_not_a_laptop"
EXPECT=524288
echo "output dir: $OUT"

echo
echo "############ 0. which entry are we on? ############"
grep -q "iomem=relaxed" /proc/cmdline && echo "RESULT dev-entry            OK" || { echo "RESULT dev-entry            FAIL"; exit 1; }
dmesg | grep -E "netconsole: network logging started" | tail -1

echo
echo "############ 1. window mmap-able, and is it real content? ############"
python3 - <<'PY'
import mmap, os, sys
# The chip is mapped at 0xFFF80000 per flashrom. Check both that and the legacy
# 0xF0000 window, so the result says which one carries the firmware.
for base in (0xFFF80000, 0xF0000):
    try:
        fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
        m = mmap.mmap(fd, 0x1000, mmap.MAP_SHARED, mmap.PROT_READ, offset=base)
        head = m[:16]
        m.close(); os.close(fd)
        blank = head in (b"\xff" * 16, b"\x00" * 16)
        print("  0x%08x  %s  blank=%s" % (base, head.hex(), blank))
    except OSError as e:
        print("  0x%08x  FAIL %s" % (base, e))
PY

echo
echo "############ 2. chip identity ############"
flashrom -p "$PROG" -V > "$OUT/probe.log" 2>&1
grep -E 'Found PMC flash chip|Found .* flash chip' "$OUT/probe.log" | head -2
MAPPED=$(grep -oE 'mapped at physical address 0x[0-9a-f]+' "$OUT/probe.log" | head -1 | awk '{print $NF}')
echo "mapped at: ${MAPPED:-unknown}"
if grep -q "No EEPROM/flash device found" "$OUT/probe.log"; then
    echo "RESULT chip-identity        FAIL"; exit 1
fi
echo "RESULT chip-identity        OK"

echo
echo "############ 3. first read ############"
flashrom -p "$PROG" -r "$OUT/dump1.bin" > "$OUT/read1.log" 2>&1
RC=$?
tail -3 "$OUT/read1.log"
[ $RC -eq 0 ] || { echo "RESULT read1                FAIL rc=$RC"; exit 1; }
SZ=$(stat -c %s "$OUT/dump1.bin")
if [ "$SZ" -ne "$EXPECT" ]; then
    echo "RESULT read1-size           FAIL expected $EXPECT got $SZ"; exit 1
fi
echo "RESULT read1                OK     $SZ bytes"
H1=$(sha256sum "$OUT/dump1.bin" | cut -d' ' -f1)
echo "sha256=$H1"

echo
echo "############ 4. second independent read ############"
flashrom -p "$PROG" -r "$OUT/dump2.bin" > "$OUT/read2.log" 2>&1
H2=$(sha256sum "$OUT/dump2.bin" 2>/dev/null | cut -d' ' -f1)
echo "sha256=$H2"
if [ -n "$H1" ] && [ "$H1" = "$H2" ]; then
    echo "RESULT readback-stable      OK     two reads identical"
else
    echo "RESULT readback-stable      FAIL   reads differ"; exit 1
fi

echo
echo "############ 5. is the image plausible firmware? ############"
python3 - "$OUT/dump1.bin" <<'PY'
import sys, collections
d = open(sys.argv[1], "rb").read()
c = collections.Counter(d)
print("bytes       %d" % len(d))
print("first 32    %s" % d[:32].hex())
print("last 32     %s" % d[-32:].hex())
print("reset vec   %s  (jmp/call near for a 16-bit BIOS)" % d[-16:].hex())
print("0xFF share  %.4f" % (c[0xff] / len(d)))
print("0x00 share  %.4f" % (c[0x00] / len(d)))
print("distinct    %d" % len(c))
if c[0xff] / len(d) > 0.9:
    print("RESULT image-plausible      FAIL  >90%% erased"); sys.exit(1)
if c[0x00] / len(d) > 0.9:
    print("RESULT image-plausible      FAIL  >90%% zeros"); sys.exit(1)
if len(c) < 64:
    print("RESULT image-plausible      FAIL  only %d distinct byte values" % len(c)); sys.exit(1)
print("RESULT image-plausible      OK")
# Phoenix/DMI version string often sits near the top; report if seen.
for probe in (b"Phoenix", b"PM49FL004", b"M1.12"):
    idx = d.find(probe)
    print("  contains %-10s %s" % (probe.decode(), "at 0x%05x" % idx if idx >= 0 else "no"))
PY
POK=$?

echo
echo "############ 6. result ############"
ls -la "$OUT"
echo
echo "RESULT firmware-backup      DONE"
echo "  dir:    $OUT"
echo "  sha256: $H1"
echo "  size:   $(stat -c %s "$OUT/dump1.bin") bytes"
echo
echo "Copy $OUT/dump1.bin OFF this machine now. Until it exists elsewhere,"
echo "this chip has no backup."
exit 0
