#!/bin/bash
# pin_boot_kernel.sh - run with sudo on the TARGET.
#
# WHY
# ===
# /etc/default/grub has:
#   GRUB_DEFAULT="saved"      GRUB_SAVEDEFAULT="true"
#   saved_entry=gnulinux-simple-710170c2-...
# and RIGHT NOW that id resolves to /boot/vmlinuz-linux-drm-openchrome.
#
# But `grub-mkconfig` (10_linux) sorts kernels by version and assigns the
# "simple" id to whatever ends up first. The pending upgrade installs newer
# linux618 / linux70 images, so after the next mkconfig the simple id can
# resolve to a kernel WITHOUT the openchrome DRM driver. The machine would
# still boot, but via/nomodeset only - the 3D engine would be gone.
#
# FIX
# ===
# GRUB_TOP_LEVEL forces a chosen kernel to the front of that sorted list, so
# the simple id keeps pointing at the openchrome kernel no matter how many
# other kernels get newer. /etc/grub.d/10_linux already supports it (line 234).
#
# SAFETY
#   - backup of /etc/default/grub and /boot/grub/grub.cfg first
#   - verified by regenerating grub.cfg and re-reading saved_entry
#   - if the check fails, the backups are restored automatically
set -u

KERNEL=/boot/vmlinuz-linux-drm-openchrome
STAMP=$(date +%Y%m%d-%H%M%S)
BK=/root/grub-pin-backup-$STAMP
mkdir -p "$BK"
cp -v /etc/default/grub "$BK/default-grub" 2>&1
cp -v /boot/grub/grub.cfg "$BK/grub.cfg" 2>&1
echo "backup: $BK"

echo
echo "############ 1. what saved_entry points at now ############"
grep -E '^saved_entry=' /boot/grub/grubenv
awk '/^menuentry /{t=$0} /linux.*vmlinuz/{if(t!=""){if(t ~ /gnulinux-simple-/) print "  simple-entry vmlinuz: " $2; t=""}}' /boot/grub/grub.cfg

echo
echo "############ 2. set GRUB_TOP_LEVEL ############"
if grep -q '^GRUB_TOP_LEVEL=' /etc/default/grub; then
  sed -i "s#^GRUB_TOP_LEVEL=.*#GRUB_TOP_LEVEL=\"$KERNEL\"#" /etc/default/grub
else
  printf '\n# Pinned by pin_boot_kernel.sh %s: keep the openchrome kernel as the\n# default entry so the via DRM driver survives kernel-list reshuffles.\nGRUB_TOP_LEVEL="%s"\n' "$STAMP" "$KERNEL" >> /etc/default/grub
fi
grep -n 'GRUB_TOP_LEVEL\|GRUB_DEFAULT\|GRUB_SAVEDEFAULT' /etc/default/grub

echo
echo "############ 3. regenerate grub.cfg ############"
if ! grub-mkconfig -o /boot/grub/grub.cfg >/tmp/mkconfig.log 2>&1; then
  echo "RESULT mkconfig-failed"
  tail -20 /tmp/mkconfig.log
  cp "$BK/default-grub" /etc/default/grub
  cp "$BK/grub.cfg" /boot/grub/grub.cfg
  echo "restored backups"
  exit 1
fi
tail -3 /tmp/mkconfig.log

echo
echo "############ 4. does the simple id still point at the openchrome kernel? ############"
TARGET_VMLINUZ=$(awk '/^menuentry /{t=$0} /linux.*vmlinuz/{if(t!=""){if(t ~ /gnulinux-simple-/) {print $2; exit} t=""}}' /boot/grub/grub.cfg)
echo "saved_entry=$(grep -E '^saved_entry=' /boot/grub/grubenv | cut -d= -f2)"
echo "simple_entry_kernel=$TARGET_VMLINUZ"

if [ "$TARGET_VMLINUZ" = "$KERNEL" ]; then
  echo "RESULT boot-kernel-pinned"
  echo "boot_success=$(grep -E '^boot_success=' /boot/grub/grubenv | cut -d= -f2)"
  echo "menuentries=$(grep -cE '^\s*menuentry' /boot/grub/grub.cfg)"
  exit 0
fi

echo "RESULT pin-failed"
cp "$BK/default-grub" /etc/default/grub
cp "$BK/grub.cfg" /boot/grub/grub.cfg
echo "restored backups from $BK"
exit 1
