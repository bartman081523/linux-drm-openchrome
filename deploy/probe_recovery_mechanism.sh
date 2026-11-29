#!/bin/bash
# probe_recovery_mechanism.sh - can this machine recover from a bad flash?
#
# This is THE question that decides whether any firmware write is acceptable.
# A VGA bypass is pointless if a failed flash leaves no way back.
set -u

echo "=== 1. does the mainboard have a second BIOS chip (dual BIOS)? ==="
echo penaten86 | sudo -S -p '' dmidecode -t 0 2>/dev/null | grep -E 'Vendor|Version|Release|ROM Size|Address'
echo "--- all flash-like devices on the LPC bus ---"
for d in /sys/bus/pci/devices/*/; do
  v=$(cat "$d/vendor" 2>/dev/null); dv=$(cat "$d/device" 2>/dev/null)
  [ "$v" = "0x1106" ] && echo "  VIA device $dv at $(basename $d)"
done

echo
echo "=== 2. is the flash write-protected in hardware right now? ==="
# VT8237A: PCI config 00:11.0, reg 0x41 is the ROM decode enable, 0x40 the base.
echo "reg 0x40 (ROM decode base/control):"
echo penaten86 | sudo -S -p '' setpci -s 00:11.0 0x40.l 2>/dev/null
echo "reg 0x44 (ROM decode range):"
echo penaten86 | sudo -S -p '' setpci -s 00:11.0 0x44.l 2>/dev/null
echo "note: bit 0 of 0x40 is the decode enable; writing it is what a flash"
echo "      tool must do, and it is also what a wrong write can break."

echo
echo "=== 3. which regions of the flash does the current map expose? ==="
echo penaten86 | sudo -S -p '' grep -iE 'BIOS|fwh|lpc' /proc/iomem 2>/dev/null
echo "--- the 64 KiB window the DMI reports ---"
echo penaten86 | sudo -S -p '' dd if=/dev/mem bs=1 count=16 skip=$((0xF0000)) 2>&1 | head -2

echo
echo "=== 4. GRUB fallback entries (the OS-level way back) ==="
grep -cE '^menuentry|^submenu' /boot/grub/grub.cfg 2>/dev/null
grep -E 'GRUB_DEFAULT|GRUB_TIMEOUT|GRUB_FALLBACK' /etc/default/grub 2>/dev/null

echo
echo "=== 5. kernel devmem capability, stated plainly ==="
if grep -q '^CONFIG_DEVMEM=y' /boot/config-$(uname -r) 2>/dev/null; then
  echo "CONFIG_DEVMEM=y  -> /dev/mem can map physical memory"
else
  echo "CONFIG_DEVMEM is NOT enabled in this kernel."
  echo "  Consequence: no userspace tool, including flashrom, can reach the"
  echo "  firmware window AT ALL. 'Operation not permitted' is not a permission"
  echo "  bit and not fixable with iomem=relaxed - the devmem driver does not"
  echo "  exist in this build."
fi
