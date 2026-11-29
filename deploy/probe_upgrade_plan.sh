#!/bin/bash
# probe_upgrade_plan.sh - READ ONLY, fast. The facts that decide the upgrade path.
set -u

echo "=== A. is this system in a PARTIAL-UPGRADE state? ==="
# The signature: an installed package whose dependency soname is newer than the
# provider that is installed. flashrom wants libcrypto.so=4-64; openssl 3.6.2
# provides soname 3. That is the definition of a partial upgrade, and it is the
# reason flashrom cannot run.
printf 'flashrom needs : %s\n' "$(pacman -Qi flashrom 2>/dev/null | sed -n 's/^Depends On *: //p' | tr -s ' ')"
printf 'openssl provides: %s\n' "$(pacman -Q openssl 2>/dev/null)"
echo "--- what pacman thinks of the dependency graph ---"
pacman -Dk 2>&1 | tail -8

echo
echo "=== B. the custom kernel: package or hand-built? ==="
pacman -Q linux-drm-openchrome 2>&1
echo "--- owner of the running kernel ---"
pacman -Qo /boot/vmlinuz-linux-drm-openchrome 2>&1 | head -2
echo "--- all kernels in /boot ---"
ls -1 /boot/vmlinuz-* 2>/dev/null

echo
echo "=== C. how big is a full upgrade? ==="
n=$(pacman -Qu 2>/dev/null | wc -l)
echo "upgradable packages: $n"
echo "--- the ones that would break boot or login if half-done ---"
pacman -Qu 2>/dev/null | grep -E '^(glibc|systemd|pacman|sudo|openssl|bash|coreutils|util-linux|xorg-server|libx11) ' || echo "(none of the critical set is listed)"

echo
echo "=== D. space: is there room to download AND unpack? ==="
df -h / /var/cache/pacman/pkg 2>/dev/null | sed -n '1,3p'
echo "--- estimated download ---"
pacman -Qu 2>/dev/null | awk '{print $1}' | wc -l

echo
echo "=== E. current sonames on the system, so the before/after is checkable ==="
echo "libcrypto.so.3 present: $([ -e /usr/lib/libcrypto.so.3 ] && echo yes || echo no)"
echo "libcrypto.so.4 present: $([ -e /usr/lib/libcrypto.so.4 ] && echo yes || echo no)"

echo
echo "=== F. is iomem=relaxed needed regardless of the upgrade? ==="
zcat /proc/config.gz | grep -E '^CONFIG_(STRICT_DEVMEM|IO_STRICT_DEVMEM|DEVMEM)='
echo "--- current iomem= setting ---"
grep -o 'iomem=[a-z]*' /proc/cmdline || echo "(none -> strict)"

echo
echo "=== G. boot safety net ==="
grep -E '^GRUB_DEFAULT|^GRUB_TIMEOUT' /etc/default/grub
echo "menu entries in grub.cfg: $(grep -cE '^menuentry|^submenu' /boot/grub/grub.cfg 2>/dev/null)"
echo "--- is there a fallback kernel? ---"
ls -1 /boot/*fallback* /boot/vmlinuz-linux 2>/dev/null || echo "(no stock linux kernel installed)"
