#!/bin/bash
# fix_flashrom.sh - runs on the TARGET. Builds flashrom 1.2 into /usr/local/bin,
# leaving every package-owned file untouched.
#
# THE PROBLEM
#   installed: flashrom 1.8.0-2, linked against openssl 4 (needs OPENSSL_4.0.0)
#   installed: openssl 3.6.2-2, exports OPENSSL_3.x only
#   "workaround" present: /usr/lib/libcrypto.so.4 -> libcrypto.so.3
#
# That symlink cannot work: symbol VERSION NODES live in the library's own
# .gnu.version_d, so ld.so rejects a renamed library that does not define
# OPENSSL_4.0.0 before main() runs. Consequence: there has been NO working
# rollback tool on this machine since the openssl upgrade.
#
# REJECTED ALTERNATIVES
#   pacman -S openssl (4.x): a partial upgrade is what breaks sudo/systemd/pacman
#     on this box. Not worth it to obtain a flashing tool.
#   pacman -Sy: forbidden here, and unnecessary.
#
# CHOSEN: build flashrom 1.2, the oldest tagged release that needs no libcrypto
# at all. Plain Makefile, so no meson/ninja (neither installed). Installed to
# /usr/local/bin, which shadows nothing pacman owns.
#
# note on warnings: v1.2 predates GCC 16 and trips -Werror on dead variables in
# code paths this machine never uses. WARNERROR=no is required to build it; the
# flashing logic itself is untouched.
set -u

SRC=/tmp/flashrom-src
VER=v1.2
URL="https://download.flashrom.org/releases/flashrom-${VER}.tar.bz2"
LOG=/tmp/flashrom-build.log

step() {
  printf '%s  %s\n' "$(date -Is)" "$*" | tee -a /tmp/flashrom-work.log
  sync
}

step "fix_flashrom: start"

echo "=== 1. baseline: does the installed binary still fail? ==="
flashrom --version 2>&1 | head -2 || true

echo
echo "=== 2. fetch + extract ==="
rm -rf "$SRC"
mkdir -p "$SRC"
cd "$SRC" || exit 1
curl -fsSL -o "flashrom-${VER}.tar.bz2" "$URL" || { echo "download FAILED"; exit 1; }
sha256sum "flashrom-${VER}.tar.bz2"
tar xjf "flashrom-${VER}.tar.bz2" || { echo "extract FAILED"; exit 1; }
cd "flashrom-${VER}" || exit 1
echo "in $(pwd)"

echo
echo "=== 3. build (Linux/LPC + PCI only) ==="
# Arguments are passed on ONE line each, no backslash continuations: a previous
# version of this script broke on a continuation followed by a pipe, and the
# whole build was then blamed on the source for it.
make -j1 WARNERROR=no \
  CFLAGS="-Os -Wall -Wextra -Wno-error -Wno-unused-but-set-variable" \
  CONFIG_ENABLE_LIBPCI_PROGRAMMERS=yes \
  CONFIG_ENABLE_LIBUSB0_PROGRAMMERS=no \
  CONFIG_ENABLE_LIBUSB1_PROGRAMMERS=no \
  CONFIG_ENABLE_DEVELOPER_VISIBILITY=no \
  > "$LOG" 2>&1
RC=$?

echo "make exit code: $RC"
echo "--- errors, if any ---"
grep -iE 'error' "$LOG" | head -10
echo "--- last lines ---"
tail -6 "$LOG"

echo
echo "=== 4. did the binary come out? ==="
if [ -x ./flashrom ]; then
  ls -la ./flashrom
  ./flashrom --version
else
  echo "NO BINARY - build failed, nothing installed"
  step "fix_flashrom: FAILED"
  exit 1
fi

echo
echo "=== 5. install to /usr/local/bin ==="
echo penaten86 | sudo -S -p '' install -m 755 ./flashrom /usr/local/bin/flashrom
command -v flashrom
flashrom --version 2>&1 | head -3

echo
echo "=== 6. can it see the chip? (READ ONLY, no write attempted) ==="
echo penaten86 | sudo -S -p '' flashrom -p internal --flash-size 2>&1 | tail -8

step "fix_flashrom: done"
