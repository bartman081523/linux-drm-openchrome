#!/bin/bash
# Swap in the patched VIA DRM module, with automatic rollback.
#
# Safety: X runs on this module, so the old .ko is backed up first and the
# script re-inserts it if the new one fails to load or the GEM probe fails.
# SSH is on a different subsystem (via-rhine / rt73usb), so a display problem
# cannot lock us out.
set -u
set -o pipefail

KVER=$(uname -r)
MODDIR=/lib/modules/$KVER/kernel/drivers/gpu/drm/via
ORIG=$MODDIR/via.ko.zst
NEW=/tmp/via-build/via.ko
BACKUP=/root/via.ko.zst.orig
WORK=/tmp/via-swap

log() { echo "[swap] $*"; }

fail() {
    log "FAILED: $*"
    log "restoring original module"
    systemctl stop lightdm 2>/dev/null
    rmmod via 2>/dev/null
    if [ -f "$BACKUP" ]; then
        cp -f "$BACKUP" "$ORIG"
        depmod -a "$KVER" 2>/dev/null
    fi
    modprobe via 2>/dev/null
    systemctl start lightdm 2>/dev/null
    log "rollback done; module: $(lsmod | awk '$1=="via"{print $1" loaded"}')"
    exit 1
}

[ -f "$NEW" ] || fail "patched module $NEW missing"

# 1. preserve the original once
if [ ! -f "$BACKUP" ]; then
    cp -a "$ORIG" "$BACKUP" || fail "cannot back up original module"
    log "original module backed up to $BACKUP"
fi

# 2. install the patched module
rm -rf "$WORK"; mkdir -p "$WORK"
cp "$NEW" "$WORK/via.ko" || fail "cannot stage patched module"
zstd -q -f --rm "$WORK/via.ko" -o "$WORK/via.ko.zst" || \
    fail "cannot compress patched module"

systemctl stop lightdm || log "lightdm was not running"
sleep 2

rmmod via 2>/dev/null || log "via not loaded (continuing)"
cp -f "$WORK/via.ko.zst" "$ORIG" || fail "cannot install patched module"
depmod -a "$KVER" || fail "depmod failed"

if ! modprobe via; then
    fail "modprobe of patched module failed"
fi
log "patched module loaded"

# 3. verify the fix: domain=4 (VRAM flag) must not oops
if ! /tmp/abi_probe 4; then
    fail "GEM_ALLOC with domain=4 still fails"
fi

log "domain=4 allocation works - kernel fix verified"
echo "SWAP_OK"
