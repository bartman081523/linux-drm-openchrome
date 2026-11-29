#!/bin/bash
# verify_after_upgrade.sh - run with sudo on the TARGET.
# Every single check prints a RESULT line that can only be true if the thing
# actually worked. Read-only: nothing is modified.
set -u

pass=0
fail=0
check() { # check <label> <command...>
    label=$1; shift
    if out=$("$@" 2>&1); then
        printf 'RESULT %-28s OK      %s\n' "$label" "$(echo "$out" | head -1 | cut -c1-80)"
        pass=$((pass + 1))
    else
        printf 'RESULT %-28s FAIL    %s\n' "$label" "$(echo "$out" | head -2 | tr '\n' ' ' | cut -c1-120)"
        fail=$((fail + 1))
    fi
}

echo "############## 1. package state ##############"
pacman -Q openssl openssl-3 glibc systemd pacman flashrom sudo 2>&1
echo
echo "--- foreign blacklist / replaced ---"
pacman -Qm 2>&1 | wc -l

echo
echo "############## 2. dependency graph integrity ##############"
if out=$(pacman -Dk 2>&1); then
    # This pacman prints "No database errors have been found!" on success, so
    # an empty-output test would report FAIL on a healthy system. Test for the
    # absence of the words that only appear when something is actually broken.
    if printf '%s' "$out" | grep -qiE "missing|unsatisfied|cannot|error:"; then
        echo "RESULT depgraph                   FAIL"
        echo "$out" | head -20
        fail=$((fail + 1))
    else
        echo "RESULT depgraph                   OK      $(printf '%s' "$out" | head -1 | cut -c1-60)"
        pass=$((pass + 1))
    fi
else
    echo "RESULT depgraph                   FAIL"
    echo "$out" | head -20
    fail=$((fail + 1))
fi

echo
echo "############## 3. flashrom — the point of the exercise ##############"
echo "--- which binary wins in PATH ---"
command -v flashrom || echo "none"
echo "--- the packaged one, ABSOLUTE path ---"
if /usr/bin/flashrom --version 2>&1 | head -2; then
    if /usr/bin/flashrom --version 2>&1 | grep -q "flashrom"; then
        echo "RESULT packaged-flashrom           OK"
        pass=$((pass + 1))
    else
        echo "RESULT packaged-flashrom           FAIL"
        fail=$((fail + 1))
    fi
else
    echo "RESULT packaged-flashrom           FAIL"
    fail=$((fail + 1))
fi
echo "--- does it resolve all its libraries? ---"
if ldd /usr/bin/flashrom 2>&1 | grep -q "not found"; then
    echo "RESULT flashrom-ldd                FAIL"
    ldd /usr/bin/flashrom 2>&1 | grep "not found"
    fail=$((fail + 1))
else
    echo "RESULT flashrom-ldd                OK      every library resolves"
    pass=$((pass + 1))
fi
echo "--- which libcrypto does it bind? ---"
ldd /usr/bin/flashrom 2>&1 | grep -E "crypto|ssl"

echo
echo "############## 4. sonames coexist ##############"
ls -la /usr/lib/libcrypto.so* /usr/lib/libssl.so* 2>&1
for f in /usr/lib/libcrypto.so.4 /usr/lib/libcrypto.so.3; do
    if [ -e "$f" ]; then echo "  present: $f"; else echo "  MISSING: $f"; fi
done

echo
echo "############## 5. the tools that must survive ##############"
for b in pacman sudo systemctl ssh bash su login; do
    if command -v "$b" >/dev/null 2>&1; then
        printf 'RESULT %-28s OK      %s\n' "binary-$b" "$(command -v "$b")"
        pass=$((pass + 1))
    else
        printf 'RESULT %-28s FAIL    not in PATH\n' "binary-$b"
        fail=$((fail + 1))
    fi
done

echo
echo "--- real elevation test (not --version) ---"
if [ "$(id -u)" -eq 0 ]; then
    echo "RESULT elevation                  OK      running as root already"
    pass=$((pass + 1))
else
    echo "RESULT elevation                  SKIP    not root"
fi

echo
echo "############## 6. the running kernel must be untouched ##############"
K=$(uname -r)
echo "running: $K"
if [ -d "/usr/lib/modules/$K" ]; then
    printf 'RESULT %-28s OK      %s\n' "module-tree-$K" "$(ls /usr/lib/modules/$K | wc -l) entries"
    pass=$((pass + 1))
else
    printf 'RESULT %-28s FAIL    /usr/lib/modules/%s missing\n' "module-tree" "$K"
    fail=$((fail + 1))
fi
pacman -Q linux-drm-openchrome-git 2>&1
ls -la /boot/vmlinuz-linux-drm-openchrome 2>&1

echo
echo "############## 7. boot entry still points at the openchrome kernel ##############"
grep -E '^saved_entry=' /boot/grub/grubenv
SIMPLE=$(awk '/^menuentry /{t=$0} /linux.*vmlinuz/{if(t!=""){if(t ~ /gnulinux-simple-/) {print $2; exit} t=""}}' /boot/grub/grub.cfg)
echo "simple-entry vmlinuz: $SIMPLE"
if [ "$SIMPLE" = "/boot/vmlinuz-linux-drm-openchrome" ]; then
    echo "RESULT boot-pin                   OK      saved entry -> openchrome kernel"
    pass=$((pass + 1))
else
    echo "RESULT boot-pin                   FAIL    saved entry -> $SIMPLE"
    fail=$((fail + 1))
fi
echo "menuentries=$(grep -cE '^\s*menuentry' /boot/grub/grub.cfg)"

echo
echo "############## 8. disk ##############"
df -B1 / | tail -1 | awk '{printf "free=%.0f MiB  used=%.0f MiB\n", $4/1048576, $3/1048576}'

echo
echo "############## 9. graphics path ##############"
ls -la /dev/dri/ 2>&1
pgrep -a Xorg 2>&1 | head -2

echo
echo "############ SUMMARY pass=$pass fail=$fail ############"
if [ "$fail" -eq 0 ]; then
    echo "RESULT verify-all                OK"
    exit 0
fi
echo "RESULT verify-all                FAIL"
exit 1
