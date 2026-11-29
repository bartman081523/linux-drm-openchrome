#!/bin/bash
# fix_dev_cmdline.sh - run with sudo on e5010.
#
# Measured problem with the current dev entry:
#
#   [0.262662] Unknown kernel command line parameters
#              "... netconsole=6665@192.168.178.85/enp0s18,6666@.../74:...",
#              will be passed to user space.
#
# The kernel's netconsole module parameter takes ONE value. A second
# netconsole= is not a second target, it is rejected - the "Unknown ..." line is
# the kernel saying so, and the rename analysis behind the two-target idea was
# wasted regardless: the netdev is already renamed to enp0s18 before any packet
# can leave, so there is no binding race to solve.
#
# Also measured: the parameter is accepted at 2.08 s ("network logging started")
# but delivered NOTHING, because the switch port has no link that early
# (via-rhine carrier comes up ~13 s). So it is a best-effort channel for the
# case where early userspace hangs, not a reliable one. The reliable path is
# netconsole-early.service, which waits for carrier and then configures configfs.
#
# This script keeps exactly one parameter (the early name, eth0) and removes the
# rejected duplicate, so the boot log is free of a warning that would mislead a
# future reader into thinking two channels are configured.
set -u
STAMP=$(date +%Y%m%d-%H%M%S)
BK=/root/cmdline-fix-backup-$STAMP
mkdir -p "$BK"
cp -v /boot/grub/grub.cfg "$BK/grub.cfg"
cp -v /etc/grub.d/09_e5010_dev "$BK/09_e5010_dev"

echo
echo "############ 1. rewrite the entry with ONE netconsole parameter ############"
UUID=710170c2-d591-4556-accf-9a342acf00f5
KERNEL=/boot/vmlinuz-linux-drm-openchrome
INITRD="/boot/intel-ucode.img /boot/amd-ucode.img /boot/acpi_override.img /boot/initramfs-linux-drm-openchrome.img"
CMDLINE="root=UUID=$UUID rw console=tty0 loglevel=7 ignore_loglevel log_buf_len=16M printk.devkmsg=on nomodeset iomem=relaxed netconsole=6665@192.168.178.85/eth0,6666@192.168.178.21/74:56:3c:ed:62:21"

cat > /etc/grub.d/09_e5010_dev <<EOF
#!/bin/sh
exec tail -n +3 \$0
# Development entry, $STAMP by deploy/fix_dev_cmdline.sh
# One netconsole target only: the module parameter takes a single value and the
# kernel rejects a second one as "Unknown kernel command line parameters".
# It is best-effort (link comes up ~13 s after module load); the reliable
# channel is netconsole-early.service, which waits for carrier.
menuentry "e5010 DEV (openchrome, netconsole, iomem=relaxed)" --id e5010-dev --class manjaro --class gnu-linux --class gnu --class os {
	load_video
	set gfxpayload=keep
	insmod gzio
	insmod part_msdos
	insmod ext2
	search --no-floppy --fs-uuid --set=root $UUID
	linux $KERNEL $CMDLINE
	initrd $INITRD
}
EOF
chmod 755 /etc/grub.d/09_e5010_dev

echo
echo "############ 2. regenerate ############"
if ! grub-mkconfig -o /boot/grub/grub.cfg >/tmp/mkconfig-fix.log 2>&1; then
    echo "RESULT mkconfig FAIL"; tail -10 /tmp/mkconfig-fix.log
    cp "$BK/09_e5010_dev" /etc/grub.d/09_e5010_dev
    cp "$BK/grub.cfg" /boot/grub/grub.cfg
    exit 1
fi
echo "RESULT mkconfig OK"

echo
echo "############ 3. verify: exactly one netconsole, id present, default ok ############"
LINE=$(sed -n '/id e5010-dev/,/^}/p' /boot/grub/grub.cfg | grep -E '^\s*linux' | head -1)
COUNT=$(printf '%s' "$LINE" | grep -o 'netconsole=' | wc -l)
echo "netconsole occurrences on the linux line: $COUNT (want 1)"
[ "$COUNT" -eq 1 ] && echo "RESULT single-param        OK" || { echo "RESULT single-param        FAIL"; exit 1; }
grep -q 'id e5010-dev' /boot/grub/grub.cfg && echo "RESULT entry-present      OK" || echo "RESULT entry-present      FAIL"
echo "GRUB_DEFAULT=$(grep -E '^GRUB_DEFAULT=' /etc/default/grub | cut -d'"' -f2)"
echo "menu entries: $(grep -cE '^\s*menuentry' /boot/grub/grub.cfg)"
echo
echo "--- final linux line ---"
printf '%s\n' "$LINE" | tr '\t' ' ' | fold -w 108
echo
echo "RESULT cmdline-clean"
