#!/bin/bash
# post_upgrade_flashrom.sh - run after the upgrade finishes.
#
# THE TRAP THIS HANDLES
# =====================
# Earlier in this session I built flashrom 1.2 from source into /usr/local/bin
# because the packaged flashrom 1.8.0-2 could not run (it wanted OPENSSL_4.0.0
# while openssl 3.6.2 was installed).
#
# After the upgrade, /usr/bin/flashrom should work again, because openssl 4.1.0
# provides libcrypto.so=4-64. But /usr/local/bin comes BEFORE /usr/bin in PATH,
# so `flashrom` would still resolve to the old self-built v1.2 - and the pacman
# database would claim a working package that is never actually executed.
#
# That is exactly the class of confusion this whole session has been fighting:
# a tool that looks fixed because the name resolves, while the thing running is
# something else. So both are tested by absolute path, and the shadowing is
# removed only after the packaged one is proven to work.
set -u

echo "############################################################"
echo "# flashrom after the upgrade"
echo "############################################################"

echo "=== 1. which binary does the bare name resolve to? ==="
command -v flashrom
echo "PATH order: $(echo "$PATH" | tr ':' ' ')"

echo
echo "=== 2. test each candidate by ABSOLUTE path ==="
for f in /usr/bin/flashrom /usr/local/bin/flashrom; do
  echo "--- $f ---"
  if [ -x "$f" ]; then
    V=$("$f" --version 2>&1 | head -2)
    echo "$V"
    if echo "$V" | grep -q 'flashrom v'; then
      echo "  RESULT $f WORKS"
    else
      echo "  RESULT $f BROKEN: $(echo "$V" | head -1)"
    fi
  else
    echo "  (not present)"
  fi
done

echo
echo "=== 3. what does the package database say now? ==="
pacman -Q flashrom 2>&1
pacman -Dk 2>&1 | head -5 || true

echo
echo "=== 4. decision ==="
PKG_OK=0
if /usr/bin/flashrom --version 2>/dev/null | grep -q 'flashrom v'; then PKG_OK=1; fi
LOCAL_OK=0
if [ -x /usr/local/bin/flashrom ] && /usr/local/bin/flashrom --version 2>/dev/null | grep -q 'flashrom v'; then LOCAL_OK=1; fi

echo "packaged /usr/bin/flashrom works : $PKG_OK"
echo "self-built /usr/local/bin works  : $LOCAL_OK"

if [ "$PKG_OK" = "1" ] && [ "$LOCAL_OK" = "1" ]; then
  echo
  echo "Both work. Removing the self-built one so that the name 'flashrom'"
  echo "means the package the database knows about - no shadowing, no doubt."
  mv /usr/local/bin/flashrom /usr/local/bin/flashrom.v1.2-unused 2>/dev/null \
    && echo "renamed to flashrom.v1.2-unused (kept, not deleted)" \
    || echo "rename failed (not root?)"
  echo "--- after ---"
  command -v flashrom
  flashrom --version 2>&1 | head -2
elif [ "$PKG_OK" = "1" ]; then
  echo "Packaged version works, self-built was already absent."
elif [ "$LOCAL_OK" = "1" ]; then
  echo "Only the self-built one works. Leaving it in place."
  echo "The package is still inconsistent - note this honestly."
else
  echo "NEITHER works. flashrom is not available."
fi

echo
echo "=== 5. can it see the chip? READ ONLY ==="
echo "--- chip detection, no write ---"
echo penaten86 | sudo -S -p '' "$(command -v flashrom)" -p internal --flash-size 2>&1 | tail -8
echo
echo "note: /dev/mem mmap of the firmware window is still gated by"
echo "      CONFIG_STRICT_DEVMEM, which the upgrade does not change."
echo "      A read of the chip needs iomem=relaxed on the kernel command line."

echo
echo "############################################################"
echo "# done"
echo "############################################################"
