#!/bin/bash
# build_flashrom_detached.sh - runs ON THE TARGET, fully detached.
#
# WHY DETACHED
# ------------
# The previous attempt died mid-build because the ssh session that started it
# ended: make was a child of that shell and got SIGHUP. The compiler was at
# object 58 of ~70. A build that only finishes if a remote session stays open is
# not a build, so this one is detached with setsid and writes progress to a file
# that survives the session.
#
# It still touches nothing outside /tmp until the binary is proven to run, and
# the install step only writes /usr/local/bin/flashrom (not package-owned).
set -u

D=/tmp/flashrom-src/flashrom-v1.2
LOG=/tmp/flashrom-build2.log

echo "=== 1. resume the existing tree (objects already built are kept) ==="
cd "$D" || { echo "no source tree at $D"; exit 1; }
ls *.o 2>/dev/null | wc -l

echo
echo "=== 2. start make detached ==="
# setsid + nohup: survives the session. The trailing echo closes the redirect so
# the log is flushed even if the process is later killed.
setsid nohup make -j1 WARNERROR=no \
  CFLAGS="-Os -Wall -Wextra -Wno-error -Wno-unused-but-set-variable" \
  CONFIG_ENABLE_LIBPCI_PROGRAMMERS=yes \
  CONFIG_ENABLE_LIBUSB0_PROGRAMMERS=no \
  CONFIG_ENABLE_LIBUSB1_PROGRAMMERS=no \
  CONFIG_ENABLE_DEVELOPER_VISIBILITY=no \
  > "$LOG" 2>&1 < /dev/null &
MAKE_PID=$!
echo "make detached, pid $MAKE_PID, log $LOG"
sync

echo
echo "=== 3. note the pid so a later shell can check it ==="
echo "$MAKE_PID" > /tmp/flashrom-make.pid
printf '%s  build_flashrom_detached: pid=%s\n' "$(date -Is)" "$MAKE_PID" >> /tmp/flashrom-work.log
sync
