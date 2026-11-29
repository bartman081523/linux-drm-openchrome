#!/bin/bash
# Exact-ish space accounting for the pending upgrade, read-only.
# "%s" in --print-format is empty on this pacman build, so take the sizes from
# the sync DB (pacman -Si) for the new versions and from the local DB for the
# installed ones.

set -u

to_mib() { awk -v b="$1" 'BEGIN { printf "%.0f", b/1048576 }'; }
to_bytes() {
    awk -v v="$1" 'BEGIN {
        val = v; gsub(/[^0-9.]/, "", val)
        unit = v; gsub(/[0-9. ]/, "", unit)
        mul = 1
        if (unit == "KiB") mul = 1024
        else if (unit == "MiB") mul = 1024 * 1024
        else if (unit == "GiB") mul = 1024 * 1024 * 1024
        printf "%.0f", val * mul
    }'
}

tmpd=$(mktemp -d)
trap 'rm -rf "$tmpd"' EXIT

pacman -Su --noconfirm --print > "$tmpd/urls.txt" 2>"$tmpd/e.txt" || {
    echo "RESULT transaction-invalid"; cat "$tmpd/e.txt"; exit 1
}
# /var/cache/pacman/pkg/glibc-2.44+r50+g1848099f063e-1-x86_64.pkg.tar.zst -> glibc
sed -E 's#.*/##; s#\.pkg\.tar\.[a-z]+$##' "$tmpd/urls.txt" > "$tmpd/names_raw.txt"

# Strip version-release-arch from the end by asking pacman for the real name list.
pacman -Su --noconfirm --print --print-format "%n" > "$tmpd/names.txt" 2>/dev/null
if [ ! -s "$tmpd/names.txt" ]; then
    echo "RESULT no-name-list"
    exit 1
fi
echo "targets=$(wc -l < "$tmpd/names.txt")"

# New versions, one batch call.
xargs -r pacman -Si < "$tmpd/names.txt" 2>/dev/null > "$tmpd/si.txt"

awk '
  /^Installed Size/ { v = $NF; u = $(NF-1); s = v * (u == "KiB" ? 1024 : (u == "MiB" ? 1048576 : (u == "GiB" ? 1073741824 : 1)));
                      v2 = v; gsub(/[^0-9.]/, "", v2); uu = u; gsub(/[0-9. ]/, "", uu);
                      m = (uu == "KiB") ? 1024 : (uu == "MiB") ? 1048576 : (uu == "GiB") ? 1073741824 : 1;
                      new += v2 * m; n++ }
  END { printf "new_pkgs=%d\nnew_installed_bytes=%.0f\n", n, new }
' "$tmpd/si.txt"

awk '
  /^%NAME%$/ { want = "name"; next }
  /^%SIZE%$/ { want = "size"; next }
  /^%/       { want = ""; next }
  want == "name" && $0 != "" { name = $0; want = "" }
  want == "size" && $0 != "" { print name "|" $0; want = "" }
' /var/lib/pacman/local/*/desc > "$tmpd/inst.txt"

awk -F'|' 'NR==FNR { inst[$1]=$2; next } ($1 in inst) { old += inst[$1]; r++ } END { printf "replaced=%d\nold_installed_bytes=%.0f\n", r, old }' \
    "$tmpd/inst.txt" "$tmpd/names.txt"

free=$(df -B1 / | tail -1 | awk '{ print $4 }')
echo "free_bytes=$free"
echo "free_MiB=$(to_mib "$free")"

newb=$(awk '/^new_installed_bytes/ { printf "%.0f", $2 }' /dev/null 2>/dev/null; awk '/^Installed Size/ { v=$NF; gsub(/[^0-9.]/,"",v); u=$(NF-1); gsub(/[0-9. ]/,"",u); m=(u=="KiB")?1024:(u=="MiB")?1048576:(u=="GiB")?1073741824:1; s+=v*m } END{printf "%.0f", s}' "$tmpd/si.txt")
oldb=$(awk -F'|' 'NR==FNR{inst[$1]=$2;next} ($1 in inst){old+=inst[$1]} END{printf "%.0f", old}' "$tmpd/inst.txt" "$tmpd/names.txt")

echo "delta_MiB=$(to_mib $((newb - oldb)))"
echo "free_after_MiB=$(to_mib $((free - (newb - oldb))))"
