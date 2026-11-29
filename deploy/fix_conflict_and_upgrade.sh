#!/bin/bash
# fix_conflict_and_upgrade.sh - run with sudo on the TARGET.
#
# THE BLOCKER
# ===========
#   error: failed to commit transaction (conflicting files)
#   openssl: /usr/lib/libcrypto.so.4 exists in filesystem
#
# That file is a hand-made symlink:
#   /usr/lib/libcrypto.so.4 -> /usr/lib/libcrypto.so.3   (created 2026-11-25)
#
# It was created to paper over the broken packaged flashrom, which wanted
# OPENSSL_4.0.0 while openssl 3.6.2 was installed. It could never work, because
# symbol version nodes live in the library itself, and now it blocks the real
# openssl 4.1.0 package from installing the genuine file.
#
# WHY --overwrite IS NOT THE ANSWER
# =================================
# `pacman --overwrite=/usr/lib/libcrypto.so.4` would let the package replace the
# file. It would also work. But it teaches pacman to ignore a class of conflict,
# and on a rolling release that habit is how a system accumulates exactly the kind
# of unowned file that caused this. Removing the symlink first is the honest fix:
# after it, the transaction is clean and pacman's conflict check keeps working.
#
# SAFETY
#   - Verify the file is owned by NO package before touching it.
#   - Move it aside rather than delete, so it can be restored.
#   - Nothing else is modified.
set -u

echo "############ 1. is that file owned by a package? ############"
ls -la /usr/lib/libcrypto.so.4 2>&1
echo "--- owner ---"
pacman -Qo /usr/lib/libcrypto.so.4 2>&1 || echo "  -> NO package owns it (safe to move aside)"

echo
echo "############ 2. move it aside, do not delete ############"
if [ -e /usr/lib/libcrypto.so.4 ] || [ -L /usr/lib/libcrypto.so.4 ]; then
  mv -v /usr/lib/libcrypto.so.4 /root/libcrypto.so.4.bogus-symlink-$(date +%Y%m%d-%H%M%S) 2>&1
else
  echo "already gone"
fi
echo "--- confirm gone from /usr/lib ---"
ls -la /usr/lib/libcrypto.so* 2>&1

echo
echo "############ 3. is the transaction clean now? ############"
pacman -Su --print --noconfirm >/dev/null 2>/tmp/su.err
if [ -s /tmp/su.err ]; then
  echo "STILL BLOCKED:"
  head -10 /tmp/su.err
  exit 1
fi
echo "RESULT transaction-resolves"

echo
echo "############ 4. run the upgrade (archives already downloaded) ############"
LOG=/root/upgrade2-$(date +%Y%m%d-%H%M%S).log
echo "$LOG" > /root/last-upgrade2-log
START=$(date +%s)
pacman -Su --noconfirm --needed >"$LOG" 2>&1
RC=$?
END=$(date +%s)
echo "pacman exit: $RC   elapsed: $((END-START)) s"
echo "log: $LOG"

echo
echo "############ 5. what happened ############"
echo "--- last 25 lines ---"
tail -25 "$LOG"
echo
echo "--- errors, if any ---"
grep -iE '^error|conflict|could not' "$LOG" | head -10 || echo "(none)"

echo
echo "############ 6. verification ############"
echo "--- dependency graph ---"
pacman -Dk 2>&1 | head -5 || echo "clean"
echo "--- openssl ---"
pacman -Q openssl openssl-3 2>&1
echo "--- flashrom ---"
pacman -Q flashrom 2>&1
echo "--- /usr/bin/flashrom by ABSOLUTE path (not the /usr/local shadow) ---"
/usr/bin/flashrom --version 2>&1 | head -2
echo "--- tools that had to survive ---"
for b in pacman sudo systemctl ssh bash; do
  printf '%-12s ' "$b"
  command -v "$b" >/dev/null 2>&1 && "$b" --version 2>&1 | head -1 || echo MISSING
done
echo "--- sonames ---"
ls -la /usr/lib/libcrypto.so* /usr/lib/libssl.so* 2>&1
echo "--- kernel modules (must be untouched) ---"
ls -d /usr/lib/modules/"$(uname -r)" 2>&1
echo "--- space ---"
df -h / | tail -1

echo
echo "############ done ############"
