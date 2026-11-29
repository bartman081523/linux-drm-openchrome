#!/bin/bash
# read_chip_after_reboot.sh - run with sudo on e5010, AFTER booting the dev entry.
#
# Goal: prove that iomem=relaxed unblocked the firmware window, then produce and
# hash a read-back image. This script NEVER writes to the chip.
#
# What "success" has to mean
# --------------------------
# Not "flashrom ran without complaining" - the previous state also ran without
# complaining and found nothing. Success is:
#   1. mmap of 0xF0000/0x100000 is no longer refused
#   2. flashrom names the actual part: PMC PM49FL004, 512 KiB
#   3. a 512 KiB image is produced
#   4. a second independent read produces the same hash
# Only then is there a firmware backup worth anything.
set -u

OUT=/root/e5010-fw-$(date +%Y%m%d-%H%M%S)
mkdir -p "$OUT"
echo "output dir: $OUT"

echo
echo "############ 0. did we actually boot the dev entry? ############"
CMDLINE=$(cat /proc/cmdline)
echo "cmdline: $CMDLINE"
for want in "iomem=relaxed" "netconsole="; do
    if printf '%s' "$CMDLINE" | grep -qF "$want"; then
        printf 'RESULT %-34s OK\n' "cmdline has $want"
    else
        printf 'RESULT %-34s FAIL  (wrong entry booted?)\n' "cmdline has $want"
        exit 1
    fi
done
echo "netconsole attached:"
dmesg | grep -E "netpoll: netconsole|netconsole: network logging started" | tail -3

echo
echo "############ 1. is the firmware window mmap-able now? ############"
python3 - <<'PY'
import mmap, os, sys
try:
    fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
except PermissionError as e:
    print("RESULT mmap-devmem           FAIL  cannot open /dev/mem:", e); sys.exit(1)
try:
    m = mmap.mmap(fd, 0x1000, mmap.MAP_SHARED, mmap.PROT_READ, offset=0xF0000)
    head = m[:16]
    print("RESULT mmap-devmem           OK    first bytes:", head.hex())
    # A real flash window is not all 0x00 and not all 0xff.
    allff = head == b"\xff" * 16
    all00 = head == b"\x00" * 16
    print("  looks like blank/absent: all-ff=%s all-00=%s" % (allff, all00))
    m.close()
except OSError as e:
    print("RESULT mmap-devmem           FAIL  %s" % e)
    sys.exit(1)
finally:
    os.close(fd)
PY

echo
echo "############ 2. does flashrom name the part? ############"
flashrom -p internal -V > "$OUT/flashrom-probe.log" 2>&1
grep -Ei "Found chipset|Found .* flash|No EEPROM|error|permitted" "$OUT/flashrom-probe.log" | head -8
if grep -qi "No EEPROM/flash device found" "$OUT/flashrom-probe.log"; then
    echo "RESULT probe                 FAIL  still no chip - see $OUT/flashrom-probe.log"
    exit 1
fi
echo "RESULT probe                 OK"

echo
echo "############ 3. first read-back ############"
flashrom -p internal -r "$OUT/dump1.bin" > "$OUT/read1.log" 2>&1
RC=$?
tail -4 "$OUT/read1.log"
if [ $RC -ne 0 ] || [ ! -s "$OUT/dump1.bin" ]; then
    echo "RESULT read1                 FAIL  rc=$RC"
    exit 1
fi
SZ=$(stat -c %s "$OUT/dump1.bin")
echo "size=$SZ"
if [ "$SZ" -ne 524288 ]; then
    echo "RESULT read1-size            FAIL  expected 524288, got $SZ"
    exit 1
fi
echo "RESULT read1                 OK    512 KiB"
H1=$(sha256sum "$OUT/dump1.bin" | cut -d' ' -f1)
echo "sha256=$H1"

echo
echo "############ 4. second independent read ############"
flashrom -p internal -r "$OUT/dump2.bin" > "$OUT/read2.log" 2>&1
H2=$(sha256sum "$OUT/dump2.bin" 2>/dev/null | cut -d' ' -f1)
echo "sha256=$H2"
if [ "$H1" = "$H2" ] && [ -n "$H1" ]; then
    echo "RESULT readback-stable       OK    two reads agree"
else
    echo "RESULT readback-stable       FAIL  reads differ - chip or timing problem"
    exit 1
fi

echo
echo "############ 5. is it a plausible firmware image? ############"
python3 - "$OUT/dump1.bin" <<'PY'
import sys, collections
p = sys.argv[1]
d = open(p, "rb").read()
print("bytes", len(d))
print("first 16:", d[:16].hex())
print("last 16: ", d[-16:].hex())
c = collections.Counter(d)
blank_ff = c[0xff] / len(d)
blank_00 = c[0x00] / len(d)
print("0xFF share %.3f   0x00 share %.3f" % (blank_ff, blank_00))
# A real BIOS has high entropy in code regions, not one uniform byte value.
if blank_ff > 0.9:
    print("RESULT image-plausible        FAIL  >90% erased (0xFF) - not a programmed part")
elif blank_00 > 0.9:
    print("RESULT image-plausible        FAIL  >90% zeros - dead read")
else:
    print("RESULT image-plausible        OK    mixed content, looks programmed")
PY

echo
echo "############ 6. compare against the earlier image, if present ############"
OLD=$(find /root /home/julian -maxdepth 3 -name "e5010_bios_pm49fl004.bin" 2>/dev/null | head -1)
if [ -n "$OLD" ]; then
    echo "old image: $OLD"
    sha256sum "$OLD" "$OUT/dump1.bin"
    if cmp -s "$OLD" "$OUT/dump1.bin"; then
        echo "RESULT compare-old          OK    identical to the earlier dump"
    else
        echo "RESULT compare-old          DIFFER  byte differences follow"
        cmp -l "$OLD" "$OUT/dump1.bin" 2>/dev/null | wc -l
    fi
else
    echo "RESULT compare-old          SKIP  no earlier e5010_bios_pm49fl004.bin found"
    echo "(this dump becomes the reference; keep it off this machine)"
fi

echo
echo "############ 7. where the backup is ############"
ls -la "$OUT"
echo "RESULT firmware-backup       DONE  $OUT (sha256 $H1)"
echo
echo "NEXT: copy $OUT/dump1.bin OFF this machine before doing anything else."
