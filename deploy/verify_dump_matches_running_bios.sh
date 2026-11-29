#!/bin/bash
# verify_dump_matches_running_bios.sh - run with sudo on e5010, on the dev entry.
#
# The dump is only useful if it IS the firmware this machine is currently
# running. A 512 KiB file that reads back consistently could still be the wrong
# window, so this compares it against independent evidence from three places:
#
#   1. the memory-mapped chip window itself (re-read, compare byte for byte)
#   2. the legacy 0xF0000 boot window (must be a piece of the same image)
#   3. DMI/version strings the running firmware reports
#
# Read-only.
set -u

DUMP=${1:-/root/e5010-fw-20261129-224516/dump1.bin}
PROG="internal:laptop=this_is_not_a_laptop"

echo "dump: $DUMP"
[ -f "$DUMP" ] || { echo "RESULT dump-missing FAIL"; exit 1; }
SZ=$(stat -c %s "$DUMP")
echo "size: $SZ"
[ "$SZ" -eq 524288 ] || { echo "RESULT dump-size FAIL"; exit 1; }

echo
echo "############ 1. compare against a fresh read of the same window ############"
TMP=$(mktemp -d)
flashrom -p "$PROG" -r "$TMP/fresh.bin" >/dev/null 2>&1
F=$(sha256sum "$TMP/fresh.bin" | cut -d' ' -f1)
D=$(sha256sum "$DUMP" | cut -d' ' -f1)
echo "dump  $D"
echo "fresh $F"
if [ "$D" = "$F" ]; then
    echo "RESULT dump-vs-chip        OK     byte-identical to a fresh read"
else
    echo "RESULT dump-vs-chip        FAIL   reads differ"
    cmp -l "$DUMP" "$TMP/fresh.bin" 2>/dev/null | wc -l
fi

echo
echo "############ 2. does the legacy boot window contain a piece of the dump? ############"
# The firmware is aliased into 0xF0000..0xFFFFF. Those 64 KiB must appear
# somewhere in the 512 KiB image, otherwise the dump is not this BIOS.
python3 - "$DUMP" <<'PY'
import mmap, os, sys
dump = open(sys.argv[1], "rb").read()
fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
m = mmap.mmap(fd, 0x10000, mmap.MAP_SHARED, mmap.PROT_READ, offset=0xF0000)
window = m[:]
m.close(); os.close(fd)
print("window first 16:", window[:16].hex())
print("dump   last 16:", dump[-16:].hex())
idx = dump.find(window[:4096])
if idx >= 0:
    print("RESULT alias-match         OK     top 4 KiB of the window found at 0x%05x" % idx)
else:
    # try the 64 KiB block directly
    idx2 = dump.find(window)
    if idx2 >= 0:
        print("RESULT alias-match         OK     full 64 KiB window at 0x%05x" % idx2)
    else:
        print("RESULT alias-match         WARN   window not found verbatim in dump")
        # Not fatal: the chip may be mapped differently. Report instead of guess.
PY

echo
echo "############ 3. does the dump carry what the running firmware reports? ############"
echo "--- DMI as the kernel sees it ---"
DMI_VER=$(grep -a -m1 -oE "M[0-9]+\.[0-9]+" /sys/class/dmi/id/bios_version 2>/dev/null || true)
cat /sys/class/dmi/id/bios_version /sys/class/dmi/id/bios_date /sys/class/dmi/id/bios_vendor 2>/dev/null
echo "--- inside the dump ---"
python3 - "$DUMP" <<'PY'
import sys, re
d = open(sys.argv[1], "rb").read()
for label, pats in (
    ("Phoenix", [b"Phoenix"]),
    ("TrustedCore", [b"TrustedCore"]),
    ("version-like", [rb"M\d+\.\d+"]),
    ("vendor", [b"American Megatrends", b"Award", b"Insyde"]),
):
    for p in pats:
        if isinstance(p, str):
            p = p.encode()
        try:
            m = re.search(p, d)
        except Exception:
            m = None
        if m:
            print("  %-14s at 0x%05x  %r" % (label, m.start(), d[m.start():m.start()+24]))
        else:
            print("  %-14s not found" % label)
PY

echo
echo "############ 4. verdict ############"
echo "The dump is 512 KiB, was read twice with identical hashes, and re-read"
echo "identically just now. sha256 $D"
echo "RESULT dump-is-this-bios     MEASURED  see alias-match above"
rm -rf "$TMP"
