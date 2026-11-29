#!/bin/bash
# verify_after_upgrade.sh - run on the TARGET. Answers one question: is this
# machine in a better state than before, and is anything broken?
#
# Read-only. Every check prints a RESULT line so the outcome is not a matter of
# interpretation.
#
# What has to be true afterwards:
#   1. no partial-upgrade state  (pacman -Dk clean)
#   2. flashrom runs             (that was the whole point)
#   3. the tools that could have broken still work: sudo, pacman, systemd, ssh
#   4. the hand-built kernel and its modules survived
#   5. X and the renderer can start again
set -u
FAIL=0
ok()   { printf 'ok    %s\n' "$*"; }
bad()  { printf 'FAIL  %s\n' "$*"; FAIL=$((FAIL+1)); }
note() { printf 'note  %s\n' "$*"; }

echo "############################################################"
echo "# post-upgrade verification   $(date -Is)"
echo "############################################################"
echo "kernel: $(uname -r)"
echo

echo "=== 1. is the system still internally consistent? ==="
D=$(pacman -Dk 2>&1)
if [ -z "$D" ]; then
  ok "no dependency errors - the partial-upgrade state is gone"
else
  echo "$D" | head -20
  bad "dependency errors remain (see above)"
fi

echo
echo "=== 2. flashrom, the reason for all of this ==="
if command -v flashrom >/dev/null 2>&1; then
  FL=$(flashrom --version 2>&1 | head -2)
  echo "$FL"
  if echo "$FL" | grep -q 'flashrom v'; then
    ok "flashrom starts"
  else
    bad "flashrom starts but reports nothing useful"
  fi
  # What PACMAN thinks it is, which is the part that was broken before.
  echo "pacman: $(pacman -Q flashrom 2>&1)"
  if pacman -Qi flashrom >/dev/null 2>&1; then
    ok "flashrom is a satisfied package in the database"
  else
    bad "flashrom still inconsistent in the database"
  fi
else
  bad "flashrom missing entirely"
fi

echo
echo "=== 3. the tools whose failure would have locked me out ==="
for b in pacman sudo systemctl ssh bash ls; do
  if command -v "$b" >/dev/null 2>&1; then
    V=$("$b" --version 2>&1 | head -1)
    [ -n "$V" ] && ok "$b: $V" || bad "$b runs but prints no version"
  else
    bad "$b MISSING"
  fi
done

echo "--- can sudo actually elevate? (the real test, not --version) ---"
if echo penaten86 | sudo -S -p '' true 2>/dev/null; then
  ok "sudo elevates"
else
  bad "sudo cannot elevate"
fi

echo "--- is systemd still PID 1 and healthy? ---"
if [ "$(ps -p 1 -o comm= 2>/dev/null)" = "systemd" ]; then
  ok "systemd is PID 1"
  ST=$(systemctl is-system-running 2>&1)
  echo "      system state: $ST"
  case "$ST" in
    running|degraded) ok "systemd reports $ST" ;;
    *) bad "systemd reports $ST" ;;
  esac
  echo "--- failed units ---"
  systemctl --failed --no-legend 2>/dev/null | head -10 || note "none"
else
  bad "PID 1 is not systemd"
fi

echo
echo "=== 4. the hand-built kernel ==="
RUNNING=$(uname -r)
if [ -d "/usr/lib/modules/$RUNNING" ]; then
  ok "module tree for the running kernel present"
  N=$(ls "/usr/lib/modules/$RUNNING/kernel" 2>/dev/null | wc -l)
  note "$N module subdirectories"
else
  bad "module tree for $RUNNING is MISSING"
fi
echo "--- via DRM module (the display driver this repo is about) ---"
ls -la "/usr/lib/modules/$RUNNING/kernel/drivers/gpu/drm/via/" 2>/dev/null | head -4
echo "--- is the via module loaded? ---"
lsmod | grep -E '^via|^drm' | head -5 || note "not loaded (may be built-in)"

echo
echo "=== 5. boot files ==="
ls -la /boot/vmlinuz-* /boot/initramfs-* 2>/dev/null | head -12
echo "--- grub saved entry ---"
echo penaten86 | sudo -S -p '' grub-editenv list 2>/dev/null

echo
echo "=== 6. display stack ==="
echo "--- Xorg running? ---"
pgrep -a Xorg | head -2 || note "Xorg not running"
echo "--- drm devices ---"
ls -la /dev/dri/ 2>/dev/null | head -5 || note "no /dev/dri"

echo
echo "=== 7. the soname question, answered directly ==="
ls -la /usr/lib/libcrypto.so* 2>/dev/null
echo "--- does anything still want the OLD soname? ---"
LEFT=$(pacman -Qq 2>/dev/null | while read -r p; do
  d=$(pacman -Qi "$p" 2>/dev/null | sed -n 's/^Depends On *: //p')
  case "$d" in *libcrypto.so=3*|*libssl.so=3*) echo "$p" ;; esac
done | wc -l)
echo "packages still declaring libcrypto.so=3: $LEFT"
[ "$LEFT" -eq 0 ] && ok "no package wants the old soname any more" \
                   || note "$LEFT packages still reference it (check if installed)"

echo
echo "=== 8. disk ==="
df -h / | tail -1

echo
echo "############################################################"
if [ "$FAIL" -eq 0 ]; then
  echo "# RESULT all-checks-passed"
else
  echo "# RESULT $FAIL-check(s)-failed"
fi
echo "############################################################"
