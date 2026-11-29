#!/bin/bash
# probe_flash_repo_state.sh - read-only. No -Sy, no installs.
#
# The state to explain: flashrom 1.8.0-2 is installed and demands
# OPENSSL_4.0.0, while openssl 3.6.2-2 is installed and provides only
# OPENSSL_3.x. A dangling symlink libcrypto.so.4 -> libcrypto.so.3 was created
# by someone to paper over it. That cannot work: symbol VERSION NODES are
# recorded in the binary's own .gnu.version_d, so a renamed librrary without
# the node is rejected by ld.so before main() runs.
#
# Before touching anything, find out which side is out of date.
set -u

echo "=== installed vs repo versions (read-only: -Si, never -Sy) ==="
for p in openssl flashrom; do
  echo "--- $p ---"
  pacman -Q "$p" 2>&1
  pacman -Si "$p" 2>&1 | grep -E '^(Repository|Version)' | head -4
done

echo
echo "=== does the repo offer an older flashrom? ==="
pacman -Ss '^flashrom$' 2>&1 | head -6

echo
echo "=== cached package files ==="
ls -la /var/cache/pacman/pkg/ 2>/dev/null | grep -iE 'flashrom|openssl' | head -8

echo
echo "=== dependency record: what flashrom says it needs ==="
pacman -Qi flashrom 2>&1 | grep -A6 'Depends On'

echo
echo "=== openssl versions available to the linker right now ==="
ls -la /usr/lib/libcrypto.so* /usr/lib/libssl.so* 2>/dev/null

echo
echo "=== is libpci enough to build flashrom from source without openssl? ==="
pkg-config --modversion libpci 2>&1
ls /usr/include/pci/pci.h 2>&1
