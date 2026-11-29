#!/bin/bash
# check_download_remaining.sh - exact accounting of what is still missing.
#
# WHY THE CACHE LOOKS BIGGER THAN THE ESTIMATE
# ============================================
# The 2167 MiB figure came from a sync database that was minutes old. This is a
# rolling release: the mirror set gets refreshed and package contents change
# between syncs. So the number to trust is not the old estimate but a direct
# comparison of "what the transaction wants" against "what is already on disk".
#
# Doing that comparison needs care because package filenames are not uniform:
#   name-version-x86_64.pkg.tar.zst
#   name-version-any.pkg.tar.zst
#   name-epoch:version-arch.pkg.tar.zst      (the colon is legal in a filename)
# so a naive "does the file exist" test reports hundreds of false misses.
# This resolves each entry by globbing both architectures instead.
set -u

echo "=== transaction accounting ==="
python3 - <<'PY'
import subprocess, os, glob, re

cache = "/var/cache/pacman/pkg"

# name version size(bytes) for everything the upgrade wants
out = subprocess.run(["pacman", "-Su", "--print-format", "%n|%v|%s", "--noconfirm"],
                     capture_output=True, text=True).stdout

total = 0
have = 0
missing = []
parts = 0
for line in out.splitlines():
    if line.count("|") != 2:
        continue
    name, ver, sz = line.split("|")
    try:
        size = int(sz)
    except ValueError:
        continue
    total += size
    base = f"{name}-{ver}"
    done = glob.glob(os.path.join(cache, base + "-*.pkg.tar.zst"))
    partf = glob.glob(os.path.join(cache, base + "-*.pkg.tar.zst.part"))
    psz = 0
    for p in partf:
        try:
            psz += os.path.getsize(p)
        except OSError:
            pass
    if done:
        have += size
    else:
        have += psz
        parts += psz
        missing.append((size - psz, name))

missing.sort(reverse=True)
print(f"packages in transaction : {len(out.splitlines())}")
print(f"total download size     : {total/1048576:8.0f} MiB")
print(f"already on disk         : {have/1048576:8.0f} MiB   (of which .part: {parts/1048576:.0f} MiB)")
print(f"still to fetch          : {(total-have)/1048576:8.0f} MiB")
print()
print("largest outstanding:")
for need, name in missing[:12]:
    print(f"  {need/1048576:7.1f} MiB  {name}")
PY

echo
echo "=== disk ==="
df -B1 / | tail -1 | awk '{printf "free %.0f MiB of %.0f MiB\n", $4/1048576, $2/1048576}'
echo "cache on disk: $(du -sh /var/cache/pacman/pkg | cut -f1)"

echo
echo "=== the arithmetic that decides whether this is safe ==="
FREE=$(df -B1 / | tail -1 | awk '{print $4}')
echo "free                      : $((FREE/1048576)) MiB"
echo "net upgrade size          : +327 MiB (from pacman's own estimate)"
echo "  -> unpacking needs roughly the net growth plus per-package slack."
echo "  -> if free stays above ~900 MiB throughout, this is comfortable."
