#!/bin/bash
# probe_flash_access.sh - why can flashrom not reach the chip, and what would it
# take? Read-only: nothing is written to the flash.
#
# Current state:
#   flashrom 1.2 built and installed (the package 1.8.0-2 was linked against
#   openssl 4 and unusable, so there has been NO flash tool at all).
#   It finds the DMI table but fails with "/dev/mem mmap failed: Operation not
#   permitted".
#
# That message means the kernel refused the mmap, not that the chip is absent.
# The usual cause is CONFIG_STRICT_DEVMEM / CONFIG_IO_STRICT_DEVMEM, which allow
# only known-safe regions (and never the LPC firmware window) from userspace.
set -u

echo "=== kernel devmem policy ==="
for k in CONFIG_DEVMEM CONFIG_STRICT_DEVMEM CONFIG_IO_STRICT_DEVMEM; do
  v=$(grep -E "^${k}=" /boot/config-$(uname -r) 2>/dev/null)
  printf '%-28s %s\n' "$k" "${v:-not set}"
done

echo
echo "=== is the command line already relaxed? ==="
grep -o 'iomem=[a-z]*' /proc/cmdline || echo "no iomem= parameter (strict default)"

echo
echo "=== where does the BIOS live in the physical map? ==="
echo penaten86 | sudo -S -p '' grep -iE 'BIOS|reserved' /proc/iomem 2>/dev/null | head -10

echo
echo "=== the southbridge flash controller ==="
lspci -s 00:11.0 -xxx 2>/dev/null | head -4
echo "--- LPC/FWH decode registers (PCI config 0x40-0x4f of 00:11.0) ---"
echo penaten86 | sudo -S -p '' setpci -s 00:11.0 0x40.l 0x44.l 2>/dev/null || echo "(setpci read failed)"

echo
echo "=== does flashrom know a VIA internal chipset at all? ==="
flashrom -L 2>/dev/null | grep -iE 'via|vt82|vt8237' | head -10 || echo "no VIA chipset in this flashrom's list"

echo
echo "=== what a relaxed boot would need ==="
echo "kernel parameter: iomem=relaxed"
echo "  - added to GRUB_CMDLINE_LINUX_DEFAULT, then update-grub"
echo "  - reverted by removing the word; GRUB fallback entries stay intact"
echo "  - grants userspace mmap of any physical page, including the firmware"
echo "    window. That is exactly what a flash tool needs, and exactly why it must"
echo "    be a deliberate, reversible change and not a default."
