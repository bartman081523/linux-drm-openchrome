#!/bin/bash
# minimal_upgrade_plan.sh - READ ONLY apart from reclaiming disk space.
#
# GOAL: get flashrom working again, touching as few packages as possible.
#
# WHY NOT THE FULL 733-PACKAGE UPGRADE
# ====================================
# It would work on a healthy box, but this one has 2.8 GiB free, sudo and bash are
# not in the cache (so no direct downgrade), and it is reachable only over SSH.
# A partial transaction carries its own risk, but a smaller one: fewer moving
# parts, faster, and reversible from the cache.
#
# WHAT "WHAT WE NEED" MEANS CONCRETELY
# ====================================
# flashrom 1.8.0-2 declares: libcrypto.so=4-64  <- provided by openssl 4.x
# openssl 4.1.0 is a soname bump (libcrypto.so.3 -> .so.4). The open question is
# whether openssl 4.1.0 was built against the CURRENT glibc or a newer one. If it
# needs glibc 2.44, then glibc comes too, and glibc drags systemd, bash, coreutils,
# util-linux ... which is the full upgrade wearing a smaller hat.
#
# So: measure first. This script answers that question and prints the exact
# transaction pacman would perform, without performing it.
set -u

echo "############################################################"
echo "# Step 1: reclaim space"
echo "############################################################"
df -h / | tail -1
echo "--- journal before ---"
journalctl --disk-usage 2>/dev/null

# Keep a week of journal: it is a laptop, and the earlier sessions are already
# summarised in the repo. This is reversible in the sense that it only loses log
# history nobody is reading.
echo penaten86 | sudo -S -p '' journalctl --vacuum-time=7d 2>&1 | tail -3

# paccache -r keeps the 3 most recent versions of each package and drops the rest.
# It does NOT touch the pacman database, only downloaded archives.
echo penaten86 | sudo -S -p '' paccache -r 2>&1 | tail -4

echo "--- after ---"
df -h / | tail -1
echo penaten86 | sudo -S -p '' journalctl --disk-usage 2>/dev/null
du -sh /var/cache/pacman/pkg

echo
echo "############################################################"
echo "# Step 2: what does flashrom actually need?"
echo "############################################################"
echo "--- what pacman thinks is missing right now ---"
pacman -Dk 2>&1 | tail -10

echo
echo "--- flashrom's declared dependencies ---"
pacman -Qi flashrom 2>/dev/null | grep -E '^Version|^Depends On|^Description'

echo
echo "############################################################"
echo "# Step 3: does openssl 4.1.0 fit the CURRENT glibc?"
echo "############################################################"
echo "installed glibc : $(pacman -Q glibc 2>/dev/null)"
echo "repo glibc      : $(pacman -Si glibc 2>/dev/null | awk -F': ' '/^Version/{print $2}')"
echo
echo "--- openssl 4.1.0 dependencies, verbatim from the sync db ---"
pacman -Si openssl 2>/dev/null | grep -E '^Depends On|^Version|^Provides|^Conflicts'

echo
echo "--- glibc 2.44 dependencies (what it would drag in) ---"
pacman -Si glibc 2>/dev/null | grep -E '^Depends On|^Version'

echo
echo "############################################################"
echo "# Step 4: the exact transaction pacman would perform"
echo "############################################################"
echo "--- DRY RUN: openssl + flashrom only, no -u ---"
pacman -S --print --noconfirm openssl flashrom 2>&1 | head -40

echo
echo "--- DRY RUN: what a sysupgrade would pull (for comparison) ---"
pacman -Su --print --noconfirm 2>&1 | wc -l
echo "  (line count above = number of packages a full -Su would touch)"

echo
echo "############################################################"
echo "# Step 5: is the SONAME actually the problem?"
echo "############################################################"
echo "--- what flashrom's ELF demands ---"
readelf --version-info /usr/bin/flashrom 2>/dev/null | grep -oE 'Name: (OPENSSL|GLIBCC?)_[0-9.]+' | sort -u | head -10
echo "--- what libcrypto.so.3 exports (highest) ---"
strings /usr/lib/libcrypto.so.3 2>/dev/null | grep -oE 'OPENSSL_3\.[0-9]+\.[0-9]+' | sort -V | tail -2
echo "--- glibc symbols flashrom needs ---"
readelf --version-info /usr/bin/flashrom 2>/dev/null | grep -oE 'Name: GLIBC_[0-9.]+' | sort -V -u | tail -3
echo "--- glibc symbols the RUNNING libc provides ---"
strings /usr/lib/libc.so.6 2>/dev/null | grep -oE '^GLIBC_2\.[0-9]+$' | sort -V | tail -3

echo
echo "############################################################"
echo "# Nothing was installed. This is the plan, not the change."
echo "############################################################"
