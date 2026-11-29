#!/bin/bash
# probe_upgrade_scope.sh - READ ONLY. What would "update the software" actually do?
#
# The user is right that flashrom used to work here: a 512 KiB BIOS dump exists in
# bios-re, which required a working tool on this machine. So the current broken
# state is a REGRESSION, not a limitation. The question is what caused it and what
# fixing it costs.
#
# Chain of facts so far:
#   /usr/lib/libcrypto.so.3     mtime 2026-04-20   (openssl 3.6.2 installed)
#   /usr/lib/libcrypto.so.4     mtime 2026-11-25   (a symlink someone added)
#   flashrom 1.8.0-2            Depends On: libcrypto.so=4-64
#   repo openssl                4.1.0-1
#
# So the installed flashrom was built for openssl 4 while openssl 3.6.2 is
# installed. Upgrading openssl to 4.x restores it - but openssl is a soname bump,
# so nearly everything linked against libcrypto.so.3 must be rebuilt at the same
# time. Doing half of that is exactly how a box stops booting.
#
# This probe measures the blast radius before anything is touched.
set -u

echo "=== 1. the two versions in play ==="
pacman -Q openssl flashrom 2>&1
echo "--- repo ---"
pacman -Si openssl 2>&1 | grep -E '^(Repository|Version|Download Size|Installed Size)'
pacman -Si flashrom 2>&1 | grep -E '^(Repository|Version|Download Size)'

echo
echo "=== 2. how many installed packages link against libcrypto.so.3? ==="
# Every ELF that needs the OLD soname has to be handled in the same transaction.
count=0
for f in /usr/bin/* /usr/sbin/* /usr/lib/*.so* /usr/lib/*/*.so*; do
  [ -f "$f" ] || continue
  if readelf -d "$f" 2>/dev/null | grep -q 'libcrypto\.so\.3'; then
    count=$((count+1))
    [ "$count" -le 15 ] && echo "  $f"
  fi
done
echo "  ... total: $count"

echo
echo "=== 3. the critical binaries specifically ==="
for b in /usr/bin/sudo /usr/bin/pacman /usr/lib/systemd/systemd /usr/bin/ssh \
         /usr/bin/curl /usr/bin/git /usr/bin/python3 /usr/bin/flashrom \
         /usr/lib/libarchive.so.13; do
  [ -e "$b" ] || continue
  printf '%-34s ' "$(basename "$b")"
  readelf -d "$b" 2>/dev/null | grep -oE 'lib(crypto|ssl)\.so\.[0-9]+' | sort -u | tr '\n' ' '
  echo
done

echo
echo "=== 4. is the CUSTOM kernel a pacman package, or hand-built? ==="
pacman -Q linux-drm-openchrome 2>&1 | head -2
pacman -Qo /boot/vmlinuz-linux-drm-openchrome 2>&1 | head -2
echo "--- kernels present in /boot ---"
ls -la /boot/vmlinuz-* 2>/dev/null

echo
echo "=== 5. disk space for the transaction ==="
df -h / /home /var/cache/pacman/pkg 2>/dev/null | head -5

echo
echo "=== 6. how many packages would a sync upgrade move? ==="
# -Qu lists upgradable packages without touching anything.
pacman -Qu 2>/dev/null | wc -l
echo "--- first 12 of them ---"
pacman -Qu 2>/dev/null | head -12

echo
echo "=== 7. was there ever an openssl 4 on this box? ==="
ls -la /var/cache/pacman/pkg/ 2>/dev/null | grep -iE 'openssl' | head
echo "--- downgrade/upgrade history ---"
grep -iE 'openssl|downgrad' /var/log/pacman.log 2>/dev/null | tail -12
