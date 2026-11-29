#!/bin/bash
# probe_serial_bypass.sh - is the equivalent of the ASRock "headless" patch
# ALREADY present on this machine?
#
# WHY THIS IS THE RIGHT QUESTION
# ------------------------------
# On the ASRock 870 the goal was: still boot when there is no usable display
# adapter. That board is UEFI, so it needed a DXE/PE32 patch (headless_v2) that
# satisfies the console with a null VESA text buffer.
#
# The e5010 is a different animal: legacy Phoenix TrustedCore NB, 16-bit
# real-mode, 512 KB LPC flash. But it does not need the same patch, because the
# mechanism that makes a headless boot possible is already configured one layer
# up - at the bootloader and kernel:
#
#   GRUB_TERMINAL="console serial"
#   GRUB_SERIAL_COMMAND="serial --unit=0 --speed=115200 ..."
#   cmdline: console=tty0 console=ttyS0,115200n8 earlycon=... earlyprintk=serial
#
# If that actually works, a dead GPU costs the picture but not the machine: the
# serial console is the VGA bypass. If it does NOT work, then no amount of
# firmware patching is worth attempting, because there would be no way to
# recover a failed boot in the first place.
#
# So this measures the serial path instead of assuming it.
set -u

echo "=== is a real UART behind ttyS0, or just the 8250 driver's placeholder? ==="
cat /proc/tty/driver/serial 2>/dev/null | head -4
echo "--- note: 'uart:unknown' means the port is claimed but not probed ---"

echo
echo "=== does the kernel see the 16550 registers? ==="
echo penaten86 | sudo -S -p '' dmesg 2>/dev/null | grep -iE 'ttyS0|serial8250|00:0[0-9].*tty' | head -8

echo
echo "=== is there a COM header in the DMI/SMBIOS? ==="
echo penaten86 | sudo -S -p '' dmidecode -t 8 2>/dev/null | head -12

echo
echo "=== current console configuration, verbatim ==="
grep -E 'GRUB_TERMINAL|GRUB_SERIAL_COMMAND' /etc/default/grub
echo "--- kernel cmdline ---"
tr ' ' '\n' < /proc/cmdline | grep -E 'console|earlycon|earlyprintk|nomodeset'

echo
echo "=== is something already listening/talking on ttyS0? ==="
fuser -v /dev/ttyS0 2>&1 | head -5
echo "--- getty on serial? ---"
systemctl list-units --type=service --state=running 2>/dev/null | grep -i serial || echo "no serial getty"

echo
echo "=== write a marker and see whether it errors (does NOT test the wire) ==="
# Writing succeeds even with nothing attached; this only proves the driver path.
( printf '\n[SERIAL-PATH-PROBE]\n' > /dev/ttyS0 ) 2>&1 && echo "write to /dev/ttyS0 accepted" \
  || echo "write to /dev/ttyS0 FAILED"

echo
echo "=== the honest limit of this test ==="
echo "A successful write proves the driver path. It CANNOT prove that a cable is"
echo "attached or that the firmware puts the 16-bit POST console on this port."
echo "Only a reboot with the cable in place can prove the latter."
