#!/bin/bash
# probe_devmem_policy.sh - pin down WHY /dev/mem mmap fails at the flash window.
#
# Evidence so far, which looks contradictory and must be resolved:
#   dd if=/dev/mem skip=240 count=4   -> 16384 bytes copied (WORKS, 0xf0000)
#   dd if=/dev/mem skip=$((0xafee6))  -> 0 bytes (DMI region, FAILS)
#   python mmap offset=0xf0000        -> EPERM
#
# read() working while mmap() fails at the same address is the signature of
# CONFIG_STRICT_DEVMEM: the driver allows read/write on whitelisted ranges but
# refuses mmap outside them. Establishing that precisely decides what is
# possible, instead of guessing from a missing config file.
set -u

echo "=== the real kernel config (no /boot/config-* on this machine) ==="
zcat /proc/config.gz 2>/dev/null | grep -E 'DEVMEM|DEVKMEM|IO_STRICT' || echo "no matches"

echo
echo "=== which ranges does STRICT_DEVMEM allow? (kernel rule: below 1 MiB, or PCI) ==="
echo "  allowed  : 0x00000-0xBFFFF  (low memory, includes the 0xF0000 BIOS alias)"
echo "  refused  : anything marked Reserved, and any mmap outside the whitelist"

echo
echo "=== test matrix, read-only, each case separately ==="
echo penaten86 | sudo -S -p '' python3 - <<'PY'
import mmap, os, errno
cases = [
    ("low BIOS alias 0xF0000", 0x0F0000),
    ("extended BIOS alias 0xE0000", 0x0E0000),
    ("DMI table 0xAFEE6000", 0xAFEE6000),
    ("above 1 MiB, random 0x100000", 0x100000),
]
for name, off in cases:
    try:
        f = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
        m = mmap.mmap(f, 4096, offset=off)
        head = m[:8].hex()
        print(f"  mmap OK     {name:32} first8={head}")
        m.close(); os.close(f)
    except OSError as e:
        print(f"  mmap REFUSED {name:32} {errno.errorcode.get(e.errno, e.errno)}: {e.strerror}")
PY

echo
echo "=== and read() on the same ranges, for contrast ==="
for off in 240 224 2811744 256; do
  n=$(echo penaten86 | sudo -S -p '' dd if=/dev/mem bs=4096 count=1 skip=$off 2>&1 | grep -o '[0-9]* bytes copied' | head -1)
  printf '  read skip=%-8s -> %s\n' "$off" "${n:-0 bytes (refused)}"
done
