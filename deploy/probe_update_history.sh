#!/bin/bash
# probe_update_history.sh - READ ONLY. What actually happened to openssl here?
#
# The user's claim: flashrom DID work on this machine before. That is testable,
# and if true it changes the whole picture - it would mean the current state is a
# regression from a working configuration, not an inherent limitation.
#
# Evidence available:
#   /var/log/pacman.log    when openssl and flashrom were installed/upgraded
#   bios-re dumps          the 512 KiB BIOS image exists, which required a working
#                          flashrom on this machine
#   /usr/lib/libcrypto*    mtimes vs the pacman log
set -u

echo "=== pacman history for the packages that matter ==="
grep -E 'installed (openssl|flashrom|pacman|systemd|libarchive|curl|sudo)-' /var/log/pacman.log 2>/dev/null | tail -40

echo
echo "=== every openssl-related action, chronological ==="
grep -iE 'openssl' /var/log/pacman.log 2>/dev/null | tail -20

echo
echo "=== when was flashrom installed / last touched? ==="
grep -iE 'flashrom' /var/log/pacman.log 2>/dev/null | tail -10

echo
echo "=== mtimes as found on disk ==="
ls -la --time-style=long-iso /usr/lib/libcrypto.so* /usr/lib/libssl.so* 2>/dev/null
echo "--- the symlink someone made ---"
ls -la --time-style=long-iso /usr/lib/libcrypto.so.4 2>/dev/null

echo
echo "=== the BIOS dump that proves flashrom ran here ==="
ls -la --time-style=long-iso /run/media/julian/ML6/bios-re/images/e5010/*.bin 2>/dev/null

echo
echo "=== when did this machine last boot / how long is it up? ==="
uptime -s
uptime -p

echo
echo "=== first and last lines of the pacman log ==="
head -3 /var/log/pacman.log 2>/dev/null
tail -5 /var/log/pacman.log 2>/dev/null
