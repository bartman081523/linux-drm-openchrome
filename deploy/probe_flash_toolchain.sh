#!/bin/bash
# probe_flash_toolchain.sh - runs on the TARGET, not the host.
#
# The host shell is zsh and repeatedly mangled quoting inside ssh commands, so
# multi-step diagnostics live in a script that is copied over and executed with
# bash. Every check below is read-only.
set -u

echo "=== packages ==="
pacman -Q openssl flashrom 2>&1

echo
echo "=== what the flashrom binary actually demands ==="
readelf --version-info /usr/bin/flashrom 2>/dev/null \
  | grep -o 'Name: OPENSSL_[0-9.]*' | sort -u

echo
echo "=== what libcrypto.so.3 provides ==="
strings /usr/lib/libcrypto.so.3 2>/dev/null | grep -oE 'OPENSSL_3\.[0-9]+\.[0-9]+' | sort -u | head -5
echo "count of OPENSSL_4.0.0 strings:"
strings /usr/lib/libcrypto.so.3 2>/dev/null | grep -c 'OPENSSL_4\.0\.0'

echo
echo "=== the fake symlink that was supposed to bridge them ==="
ls -la /usr/lib/libcrypto.so.4 2>&1

echo
echo "=== alternative flash tools present ==="
for t in flashprog flashrom buspirate_spi dediprog; do
  printf '%-16s ' "$t"
  command -v "$t" >/dev/null 2>&1 && echo "$(command -v $t)" || echo MISSING
done

echo
echo "=== can the chip be reached at all? (kernel side, read-only) ==="
ls /sys/kernel/debug/ 2>/dev/null | head -5
echo "--- lspci southbridge ---"
lspci -s 00:11.0 2>/dev/null
echo "--- is there an SPI/LPC controller driver bound? ---"
ls /sys/bus/platform/drivers/ 2>/dev/null | grep -iE 'lpc|ich|spi|fwh|via' || echo "none"
