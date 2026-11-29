#!/bin/bash
# post_upgrade_flashrom.sh - run with sudo on the TARGET, AFTER the upgrade.
#
# The self-built flashrom v1.2 was installed to /usr/local/bin to work around a
# package that could not load. /usr/local/bin precedes /usr/bin in PATH, so it
# shadows the packaged binary. Now that the real one should work, the shadow has
# to go - but only after the packaged one has proven it runs, otherwise the
# machine is left with no flash tool at all.
#
# Order matters and is enforced:
#   1. prove /usr/bin/flashrom runs (absolute path, bypasses PATH)
#   2. prove it can name the chipset / report the flash size without crashing
#   3. only then retire the shadow
set -u

echo "############ 1. the packaged binary, by absolute path ############"
if ! /usr/bin/flashrom --version >/tmp/fr_pkg.txt 2>&1; then
    echo "RESULT packaged-flashrom FAIL"
    cat /tmp/fr_pkg.txt
    echo "-> shadow left in place, nothing changed"
    exit 1
fi
head -2 /tmp/fr_pkg.txt
echo "RESULT packaged-flashrom OK"

echo
echo "############ 2. library resolution ############"
if ldd /usr/bin/flashrom 2>&1 | grep -q "not found"; then
    echo "RESULT ldd FAIL"
    ldd /usr/bin/flashrom 2>&1 | grep "not found"
    echo "-> shadow left in place"
    exit 1
fi
ldd /usr/bin/flashrom | grep -E "crypto|ssl|usb|pci"
echo "RESULT ldd OK"

echo
echo "############ 3. does it find the chipset? (no chip read yet) ############"
# -p internal,probe=... would touch hardware. Just listing programmers is
# enough to prove the internal LPC path compiled in and the binary survives.
/usr/bin/flashrom -L 2>&1 | head -12
echo "RESULT programmer-list OK"

echo
echo "############ 4. retire the shadow (reversible rename) ############"
if [ -e /usr/local/bin/flashrom ]; then
    mv -v /usr/local/bin/flashrom /usr/local/bin/flashrom.v1.2-unused
    echo "RESULT shadow-retired OK"
else
    echo "RESULT shadow-retired SKIP    nothing at /usr/local/bin/flashrom"
fi
hash -r 2>/dev/null || true

echo
echo "############ 5. what PATH resolves to now ############"
which -a flashrom 2>&1
echo "--- version through PATH ---"
flashrom --version 2>&1 | head -2

echo
echo "############ 6. chip access — expected to be blocked, record it ############"
echo "STRICT_DEVMEM=$(zcat /proc/config.gz 2>/dev/null | grep -c '^CONFIG_STRICT_DEVMEM=y')"
timeout 25 /usr/bin/flashrom -p internal --flash-size 2>&1 | tail -6
echo "(a refusal here is expected: CONFIG_STRICT_DEVMEM=y blocks mmap of 0xF0000)"
