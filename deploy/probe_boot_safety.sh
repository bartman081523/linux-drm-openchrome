#!/bin/bash
# probe_boot_safety.sh - READ ONLY. The life insurance before a 733-package upgrade.
#
# Facts already established:
#   pacman -Dk : "missing 'libcrypto.so=4-64' dependency for 'flashrom'"
#                -> the system IS in a partial-upgrade state. flashrom was pulled
#                   from a newer snapshot than openssl, so it cannot run. The
#                   user is right: this is a regression, not a limitation.
#   733 packages upgradable, including glibc 2.43->2.44, systemd 260->262,
#   pacman itself, sudo, bash, coreutils, util-linux, openssl 3.6.2->4.1.0.
#   /boot/vmlinuz-linux-drm-openchrome belongs to NO package (hand-built).
#   /boot also holds vmlinuz-6.18-x86_64 and vmlinuz-7.0-x86_64.
#
# Before touching 733 packages, two things must be true or the box can become
# unreachable: there must be a bootable fallback, and there must be a way in when
# X or the network stack misbehaves.
set -u

echo "=== 1. GRUB: what would actually appear at the menu? ==="
ls -la /boot/grub/grub.cfg 2>&1 | head -2
echo "--- entry count (needs root to read) ---"
echo penaten86 | sudo -S -p '' grep -cE '^\s*(menuentry|submenu) ' /boot/grub/grub.cfg 2>/dev/null
echo "--- the entries themselves ---"
echo penaten86 | sudo -S -p '' grep -E '^\s*(menuentry|submenu) ' /boot/grub/grub.cfg 2>/dev/null | head -20
echo "--- which one is saved as default ---"
echo penaten86 | sudo -S -p '' grub-editenv list 2>/dev/null

echo
echo "=== 2. the three kernels in /boot: what are they? ==="
for k in /boot/vmlinuz-*; do
  printf '%-42s %8s  ' "$k" "$(stat -c %s "$k" 2>/dev/null)"
  # version string embedded in the image
  strings -a "$k" 2>/dev/null | grep -m1 -E '^[0-9]+\.[0-9]+\.[0-9]+' || echo "(no version string)"
done
echo "--- matching initramfs ---"
ls -1 /boot/initramfs-* /boot/*.img 2>/dev/null | head -10

echo
echo "=== 3. does the boot partition have room for new kernels? ==="
df -h /boot 2>&1 | tail -2

echo
echo "=== 4. how do I get in if X dies? ==="
systemctl is-enabled sshd 2>&1
systemctl is-active sshd 2>&1
echo "--- sshd on which addresses ---"
ss -tlnp 2>/dev/null | grep ':22 ' | head -2

echo
echo "=== 5. how do I get in if the NETWORK stack dies? ==="
systemctl is-active serial-getty@ttyS0.service 2>&1
echo "--- gettys on virtual consoles ---"
systemctl list-units 'getty@*' --no-legend 2>/dev/null | head -4
echo "--- autologin configured? ---"
grep -rE 'autologin|--autologin' /etc/systemd/system/getty@tty1.service.d/ 2>/dev/null | head -3

echo
echo "=== 6. pacman cache: the only offline rollback there is ==="
du -sh /var/cache/pacman/pkg 2>/dev/null
ls /var/cache/pacman/pkg/*.pkg.tar.zst 2>/dev/null | wc -l
echo "--- are the critical CURRENT versions still cached? ---"
for p in openssl glibc systemd pacman sudo bash coreutils util-linux xorg-server; do
  v=$(pacman -Q "$p" 2>/dev/null | awk '{print $2}')
  f=$(ls /var/cache/pacman/pkg/${p}-${v}-x86_64.pkg.tar.zst 2>/dev/null | head -1)
  printf '%-14s %-30s %s\n' "$p" "$v" "$([ -n "$f" ] && echo CACHED || echo 'not cached')"
done

echo
echo "=== 7. free space, and what a big transaction needs ==="
df -h / 2>&1 | tail -1
echo "--- pacman needs ~2x the download size free (cache + unpack) ---"
echo "--- biggest installed packages, in case space must be found ---"
pacman -Qi 2>/dev/null | awk '/^Installed Size/{print $4$5}' | head -0
du -xh --max-depth=1 /usr 2>/dev/null | sort -rh | head -6
