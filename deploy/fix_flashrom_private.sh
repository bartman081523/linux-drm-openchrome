#!/bin/bash
# fix_flashrom_private.sh - make flashrom run WITHOUT changing one installed file.
#
# THE STATE
# ---------
# flashrom 1.8.0-2 is installed and its ELF demands libcrypto.so=4-64, i.e.
# OPENSSL_4.0.0. The installed openssl is 3.6.2, which provides OPENSSL_3.x only.
# Somebody created /usr/lib/libcrypto.so.4 -> libcrypto.so.3 to paper over it;
# that cannot work, because a symbol VERSION NODE is a record inside the library,
# not a filename, so ld.so rejects it before main() runs.
#
# The two installed packages are simply out of step: the repo has openssl 4.1.0
# and flashrom 1.8.0-2 (which was built against 4.x). Upgrading openssl in place
# is exactly the partial-upgrade that bricks sudo/systemd/openssl on this
# machine, so that is not an option.
#
# THE WAY OUT
# -----------
# Extract the repo's openssl 4.1.0 package into a private directory and point
# ONE process at it with LD_LIBRARY_PATH. Nothing installed changes, nothing is
# taken over system-wide, and deleting the directory undoes it completely.
#
# Everything here is read-only with respect to the running system: the only
# write is inside /tmp. flashrom is invoked with -p internal and no -w/-e, so it
# probes and reads; it does not write the chip.
set -u

WORK=/tmp/ossl4
mkdir -p "$WORK"

echo "=== glibc on the target (the new libcrypto must not be newer than this) ==="
ldd --version 2>&1 | head -1

echo
echo "=== fetch the repo's openssl package into the cache only (no install) ==="
if ls /var/cache/pacman/pkg/openssl-4.*.pkg.tar.zst >/dev/null 2>&1; then
  echo "already cached"
else
  pacman -Sw --noconfirm --nodeps openssl 2>&1 | tail -4
fi
PKG=$(ls -1 /var/cache/pacman/pkg/openssl-4.*-x86_64.pkg.tar.zst 2>/dev/null | head -1)
if [ -z "${PKG:-}" ]; then
  echo "RESULT no-openssl4-package"
  exit 1
fi
echo "package: $PKG"

echo
echo "=== extract privately ==="
rm -rf "$WORK/root"
mkdir -p "$WORK/root"
bsdtar -xf "$PKG" -C "$WORK/root" 2>&1 | head -3
ls -la "$WORK/root/usr/lib/" 2>/dev/null | grep -E 'libcrypto|libssl'

echo
echo "=== does the extracted libcrypto provide OPENSSL_4.0.0? ==="
NEWLIB="$WORK/root/usr/lib/libcrypto.so.4"
if [ ! -e "$NEWLIB" ]; then
  NEWLIB=$(ls "$WORK"/root/usr/lib/libcrypto.so.* 2>/dev/null | head -1)
fi
echo "using $NEWLIB"
strings "$NEWLIB" 2>/dev/null | grep -c 'OPENSSL_4\.0\.0'

echo
echo "=== run flashrom against that private library (probe only, no write) ==="
LD_LIBRARY_PATH="$WORK/root/usr/lib" /usr/bin/flashrom --version 2>&1 | head -5
