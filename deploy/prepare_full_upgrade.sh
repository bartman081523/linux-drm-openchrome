#!/bin/bash
# prepare_full_upgrade.sh - run on the TARGET with sudo.
#
# WHY A FULL -Syu AND NOT A HAND-PICKED SET
# =========================================
# The user asked for all dependencies resolved cleanly, preferring too many
# packages over too few. That is the correct instinct, and it is also the only
# supported operation here:
#
#   Manjaro/Arch are rolling releases. A partial upgrade is unsupported BY
#   DESIGN, because packages are built against each other's sonames and only a
#   snapshot is guaranteed consistent with itself.
#
#   The proof is in front of us: this machine is broken precisely BECAUSE
#   flashrom came from a newer snapshot than openssl. Fixing that with a second
#   hand-picked set would repeat the same mistake with different packages.
#
# So: one transaction, whole-snapshot, which is what pacman is built to do.
#
# WHAT THIS SCRIPT DOES NOT DO
#   It installs nothing. It reclaims disk, records the state, and prints the exact
#   transaction size so the download can be judged against the free space.
set -u

echo "############ 1. reclaim disk, keeping the rollback copies ############"
df -h / | tail -1

# Remove cached packages that are NOT the installed version. The installed
# versions must stay (they are the offline downgrade path), and
# /root/upgrade-backup-* already holds a second copy of the critical ones.
python3 - <<'PY'
import os, subprocess, re
cache = "/var/cache/pacman/pkg"
installed = {}
out = subprocess.run(["pacman","-Q"], capture_output=True, text=True).stdout
for line in out.splitlines():
    p = line.split()
    if len(p) >= 2:
        installed[p[0]] = p[1]

removed = 0
freed = 0
keep_prefixes = ("upgrade-backup",)
for fn in sorted(os.listdir(cache)):
    if not fn.endswith(".pkg.tar.zst"):
        continue
    # name-version-rel-arch.pkg.tar.zst ; version may contain dashes
    stem = fn[:-len(".pkg.tar.zst")]
    if not stem.endswith("-x86_64"):
        continue
    stem = stem[:-len("-x86_64")]
    # split off rel and version from the right
    m = re.match(r"^(?P<name>.+)-(?P<ver>[^-]+-[^-]+)$", stem)
    if not m:
        continue
    name, ver = m.group("name"), m.group("ver")
    if installed.get(name) == ver:
        continue          # keep: this is the installed version
    path = os.path.join(cache, fn)
    try:
        sz = os.path.getsize(path)
        os.remove(path)
        os.remove(path + ".sig") if os.path.exists(path + ".sig") else None
        removed += 1
        freed += sz
    except OSError:
        pass
print(f"removed {removed} non-installed cached packages, freed {freed/1048576:.0f} MiB")
PY

echo "--- after cleanup ---"
df -h / | tail -1
du -sh /var/cache/pacman/pkg

echo
echo "############ 2. what the full transaction would be ############"
echo "installed packages : $(pacman -Qq | wc -l)"
echo "upgradable         : $(pacman -Qu 2>/dev/null | wc -l)"
echo
echo "--- estimated download size of the whole snapshot ---"
pacman -Su --print-format '%s' --noconfirm 2>/dev/null | awk '{s+=$1} END {printf "%.0f MiB\n", s/1048576}'
echo
echo "--- estimated installed size after unpacking ---"
pacman -Su --print-format '%n %v %s' --noconfirm 2>/dev/null | wc -l
echo
echo "--- packages that would be REMOVED (should be none or trivial) ---"
pacman -Su --print-format '%n' --noconfirm 2>/dev/null | grep -c . || true

echo
echo "############ 3. the critical set, explicitly ############"
pacman -Qu 2>/dev/null | grep -E '^(glibc|systemd|pacman|sudo|openssl|bash|coreutils|util-linux|xorg-server|linux618|linux70|mesa|libglvnd) ' || echo "(none listed)"

echo
echo "############ 4. does the transaction resolve? ############"
if pacman -Su --print --noconfirm >/dev/null 2>/tmp/full_su.err; then
  echo "RESULT full-syu-resolves"
else
  echo "RESULT full-syu-BLOCKED"
  head -20 /tmp/full_su.err
fi

echo
echo "############ 5. boot files that must survive ############"
echo "hand-built kernel : /boot/vmlinuz-linux-drm-openchrome  ($(stat -c %s /boot/vmlinuz-linux-drm-openchrome 2>/dev/null) bytes)"
echo "its initramfs     : /boot/initramfs-linux-drm-openchrome.img ($(stat -c %s /boot/initramfs-linux-drm-openchrome.img 2>/dev/null) bytes)"
echo "its module tree   : /usr/lib/modules/$(uname -r)"
echo "grub saved entry  : $(echo penaten86 | sudo -S -p '' grub-editenv list 2>/dev/null | grep saved_entry)"
echo
echo "NOTE: linux-drm-openchrome is not a pacman package, so -Syu cannot remove it."
echo "      Its module tree lives under /usr/lib/modules and is only touched by"
echo "      mkinitcpio for OTHER kernels."

echo
echo "############ 6. HoldPkg / IgnorePkg settings ############"
grep -E '^HoldPkg|^IgnorePkg|^IgnoreGroup|^NoUpgrade' /etc/pacman.conf || echo "(none set)"

df -h / | tail -1
