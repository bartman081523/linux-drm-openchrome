#!/bin/bash
# prep_upgrade.sh - run on the TARGET. Preparations only; touches no packages.
#
# WHY THIS EXISTS
# ===============
# 733 packages are upgradable, including glibc 2.43->2.44, systemd 260->262,
# pacman itself, sudo and bash. On a 2-core laptop reachable only over SSH, the
# failure mode that matters is not "a package is broken" but "the machine comes
# back up unreachable". Three things have to be true first:
#
#   1. Enough free space. pacman downloads, then unpacks. With 2.8 GiB free and a
#      ~1.5-2 GiB transaction, running out mid-unpack is a real possibility and it
#      is exactly how a system ends up half-upgraded.
#   2. A record of what is installed now, so a downgrade is possible at all.
#   3. Verified safety nets: serial console, a second network path, GRUB fallbacks.
#
# Nothing here installs, removes or downgrades a package.
set -u

STAMP=$(date +%Y%m%d-%H%M%S)
BK=/root/upgrade-backup-$STAMP

echo "############################################################"
echo "# e5010 upgrade preparation  $STAMP"
echo "############################################################"

echo
echo "=== 1. which Manjaro branch and mirror set is this? ==="
grep -E '^\[|^SigLevel|^Server' /etc/pacman.conf | head -20
echo "--- branch (pamac) ---"
pamac --version 2>/dev/null | head -2
grep -riE 'branch' /etc/pamac.conf 2>/dev/null | head -3
echo "--- last sync ---"
ls -la --time-style=long-iso /var/lib/pacman/sync/*.db 2>/dev/null

echo
echo "=== 2. free space now, and what is safely reclaimable ==="
df -h / | tail -1
echo "--- pacman cache ---"
du -sh /var/cache/pacman/pkg
echo "--- cache entries that are NOT the installed version (old intermediates) ---"
paccheck --list-broken 2>/dev/null | head -3 || true
echo "--- systemd journal ---"
journalctl --disk-usage 2>/dev/null

echo
echo "=== 3. write the state down BEFORE anything moves ==="
mkdir -p "$BK"
pacman -Qqe > "$BK/explicit.txt" 2>/dev/null
pacman -Qq  > "$BK/all.txt" 2>/dev/null
pacman -Q   > "$BK/versions.txt" 2>/dev/null
pacman -Qi  > "$BK/info.txt" 2>/dev/null
cp -a /etc/pacman.conf "$BK/pacman.conf" 2>/dev/null
cp -a /etc/pacman.d/mirrorlist "$BK/mirrorlist" 2>/dev/null
cp -a /etc/default/grub "$BK/default-grub" 2>/dev/null
echo "saved to $BK:"
ls -la "$BK"
echo "--- installed package count ---"
wc -l < "$BK/all.txt"

echo
echo "=== 4. cache the CURRENT versions of the packages that would hurt most ==="
# pacman -Sw only DOWNLOADS. It never installs. These are the packages where a
# downgrade would otherwise be impossible offline because they are not cached:
#   sudo, bash   (found missing by the earlier probe)
#   plus glibc, systemd, pacman, coreutils, util-linux  (already cached, but a
#   second copy under our backup directory survives any cache pruning)
cd "$BK" || exit 1
echo penaten86 | sudo -S -p '' bash -c "
for p in sudo bash glibc systemd pacman coreutils util-linux openssl; do
  v=\$(pacman -Q \$p 2>/dev/null | awk '{print \$2}')
  f=/var/cache/pacman/pkg/\${p}-\${v}-x86_64.pkg.tar.zst
  if [ -f \"\$f\" ]; then
    cp -a \"\$f\" \"$BK/\" && echo \"  copied \$(basename \$f)\"
  else
    echo \"  NOT cached: \$p \$v  -> downloading\"
    pacman -Sw --noconfirm \${p}=\${v} >/dev/null 2>&1 && \
      cp -a /var/cache/pacman/pkg/\${p}-\${v}-x86_64.pkg.tar.zst \"$BK/\" 2>/dev/null && \
      echo \"  fetched \${p}-\${v}\" || echo \"  fetch FAILED for \$p \$v\"
  fi
done
"

echo
echo "=== 5. safety nets, each verified rather than assumed ==="
echo "--- serial console ---"
systemctl is-active serial-getty@ttyS0.service
echo "--- sshd ---"
systemctl is-enabled sshd; systemctl is-active sshd
echo "--- network paths (two is better than one) ---"
ip -brief addr show scope global
echo "--- GRUB: saved entry and success flag ---"
echo penaten86 | sudo -S -p '' grub-editenv list 2>/dev/null
echo "--- bootable fallbacks present ---"
ls -1 /boot/vmlinuz-* 2>/dev/null
echo "--- Manjaro kernels are packaged, so they can be re-selected after a break ---"
pacman -Q linux618 linux70 2>/dev/null

echo
echo "=== 6. is the running kernel's module tree still there after a glibc bump? ==="
echo "running: $(uname -r)"
ls -d /usr/lib/modules/"$(uname -r)" 2>/dev/null && echo "module tree present" || echo "MODULE TREE MISSING"

echo
echo "=== 7. the space decision ==="
echo "A full upgrade of 733 packages will not fit comfortably in what is free."
echo "Safely reclaimable right now:"
echo penaten86 | sudo -S -p '' paccache -dv 2>/dev/null | tail -5

echo
echo "############################################################"
echo "# preparation done. Nothing has been installed or removed."
echo "############################################################"
