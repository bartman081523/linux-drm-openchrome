#!/bin/bash
# create_dev_entry.sh - run with sudo on e5010.
#
# A dedicated development entry, made the GRUB default, so that a broken boot is
# always visible and always recoverable without a screen or a serial port.
#
# WHY netconsole ON THE CMDLINE
# -----------------------------
# netconsole-udp.service runs after network-online.target. That is far too late
# to see a boot failure: if userspace hangs, the service never starts and the box
# is silent. A `netconsole=` kernel parameter is applied when the module loads
# out of the initramfs (netconsole is in MODULES= there), so it can deliver from
# the earliest moment the kernel prints at all.
#
# WHY TWO TARGETS WITH DIFFERENT INTERFACE NAMES
# ----------------------------------------------
# Measured on this machine:
#   [2.289082]  via-rhine ... eth0: VIA Rhine II at ...
#   [13.673081] via-rhine ... enp0s18: renamed from eth0
# The initramfs loads via_rhine and netconsole at ~2 s, while the udev rename to
# enp0s18 only happens at ~13 s. A parameter naming enp0s18 therefore cannot bind
# at module load, and one naming eth0 cannot bind if the rename got there first.
# So both are given as separate targets; whichever name exists at load time binds
# and then keeps working, because renaming does not unregister the netdev.
#
# WHY iomem=relaxed IS HERE
# -------------------------
# flashrom needs mmap() of the LPC firmware window at 0xF0000. With
# CONFIG_STRICT_DEVMEM=y that returns EPERM. iomem=relaxed lifts that check.
# It is a diagnostic setting, which is why it belongs in a dev entry.
#
# WHY NOT console=ttyS0
# ---------------------
# Measured: there is no UART at 0x3F8. All registers read 0xFF, the scratch
# register does not hold a written value, /sys/class/tty/ttyS0/type is
# PORT_UNKNOWN, writes return EIO, and agetty restart-looped every 10 s.
#
# SAFETY
#   - backups of /etc/default/grub and /boot/grub/grub.cfg
#   - every existing menu entry is left untouched
#   - fixed id 'e5010-dev' so GRUB_DEFAULT names it instead of an index
#   - GRUB_TIMEOUT stays 8 s, so a human at the keyboard can always pick another
#   - GRUB_SAVEDEFAULT=false, so a one-off fallback pick does not silently
#     become the permanent default
#   - netconsole-udp.service stays ENABLED as a late fallback
set -u

STAMP=$(date +%Y%m%d-%H%M%S)
BK=/root/dev-entry-backup-$STAMP
mkdir -p "$BK"
cp -v /etc/default/grub "$BK/default-grub"
cp -v /boot/grub/grub.cfg "$BK/grub.cfg"
echo "backup: $BK"

KERNEL=/boot/vmlinuz-linux-drm-openchrome
INITRD="/boot/intel-ucode.img /boot/amd-ucode.img /boot/acpi_override.img /boot/initramfs-linux-drm-openchrome.img"
UUID=710170c2-d591-4556-accf-9a342acf00f5

# Two netconsole targets, same destination, two possible interface names.
NC_A="netconsole=6665@192.168.178.85/eth0,6666@192.168.178.21/74:56:3c:ed:62:21"
NC_B="netconsole=6665@192.168.178.85/enp0s18,6666@192.168.178.21/74:56:3c:ed:62:21"

CMDLINE="root=UUID=$UUID rw console=tty0 loglevel=7 ignore_loglevel log_buf_len=16M printk.devkmsg=on nomodeset iomem=relaxed $NC_A $NC_B"

echo
echo "############ 1. do the pieces exist? ############"
for f in $KERNEL /boot/initramfs-linux-drm-openchrome.img /boot/acpi_override.img; do
    if [ -e "$f" ]; then printf 'RESULT %-40s OK\n' "$(basename "$f")"
    else printf 'RESULT %-40s MISSING\n' "$(basename "$f")"; exit 1; fi
done

echo
echo "############ 2. write the grub.d script ############"
cat > /etc/grub.d/09_e5010_dev <<EOF
#!/bin/sh
exec tail -n +3 \$0
# Development entry, created $STAMP by deploy/create_dev_entry.sh
# Fixed id 'e5010-dev' so GRUB_DEFAULT can name it instead of an index.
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
echo "written, mode $(stat -c %a /etc/grub.d/09_e5010_dev)"

echo
echo "############ 3. make it the default, explicitly ############"
sed -i 's/^GRUB_DEFAULT=.*/GRUB_DEFAULT="e5010-dev"/' /etc/default/grub
sed -i 's/^GRUB_SAVEDEFAULT=.*/GRUB_SAVEDEFAULT=false/' /etc/default/grub
grep -E '^(GRUB_DEFAULT|GRUB_SAVEDEFAULT|GRUB_TIMEOUT|GRUB_TOP_LEVEL)=' /etc/default/grub

echo
echo "############ 4. regenerate ############"
if ! grub-mkconfig -o /boot/grub/grub.cfg >/tmp/mkconfig-dev.log 2>&1; then
    echo "RESULT mkconfig FAIL"
    tail -20 /tmp/mkconfig-dev.log
    cp "$BK/default-grub" /etc/default/grub
    cp "$BK/grub.cfg" /boot/grub/grub.cfg
    rm -f /etc/grub.d/09_e5010_dev
    echo "restored"
    exit 1
fi
tail -3 /tmp/mkconfig-dev.log
echo "RESULT mkconfig OK"

echo
echo "############ 5. is the entry there, with the right cmdline? ############"
if grep -q 'id e5010-dev' /boot/grub/grub.cfg; then
    echo "RESULT entry-present OK"
else
    echo "RESULT entry-present FAIL"; exit 1
fi
echo "--- its linux line ---"
sed -n '/id e5010-dev/,/^}/p' /boot/grub/grub.cfg | grep -E '^\s*linux' | tr '\t' ' ' | fold -w 110

echo
echo "############ 6. does the default actually resolve to it? ############"
DEF=$(grep -E '^GRUB_DEFAULT=' /etc/default/grub | cut -d'"' -f2)
echo "GRUB_DEFAULT=$DEF"
if [ -n "$DEF" ] && grep -q "id $DEF" /boot/grub/grub.cfg; then
    echo "RESULT default-resolves OK   -> id $DEF exists"
else
    echo "RESULT default-resolves FAIL -> id $DEF not found"
    exit 1
fi

echo
echo "############ 7. cmdline sanity ############"
LINE=$(sed -n '/id e5010-dev/,/^}/p' /boot/grub/grub.cfg | grep -E '^\s*linux' | head -1)
for want in "iomem=relaxed" "netconsole=6665@192.168.178.85/eth0" "netconsole=6665@192.168.178.85/enp0s18" "6666@192.168.178.21/74:56:3c:ed:62:21" "nomodeset"; do
    if printf '%s' "$LINE" | grep -qF "$want"; then
        printf 'RESULT %-44s OK\n' "has $want"
    else
        printf 'RESULT %-44s MISSING\n' "has $want"; exit 1
    fi
done
echo "ttyS0 on cmdline: $(printf '%s' "$LINE" | grep -c 'ttyS0')  (expected 0: no UART exists)"

echo
echo "############ 8. quiet the useless serial getty, keep netconsole fallback ############"
systemctl stop serial-getty@ttyS0.service 2>/dev/null
systemctl mask serial-getty@ttyS0.service 2>&1 | tail -1
# The service stays enabled: it is the late fallback if neither cmdline target
# bound. It configures configfs, which is a no-op if netpoll is already attached.
systemctl is-enabled netconsole-udp 2>&1

echo
echo "############ 9. summary ############"
echo "menu entries: $(grep -cE '^\s*menuentry' /boot/grub/grub.cfg)"
echo "RESULT dev-entry-ready"
