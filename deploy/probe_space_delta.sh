#!/bin/bash
# Fast, read-only estimate of the disk delta of the pending upgrade.
# Reads installed sizes straight out of the local pacman DB (%SIZE% in
# /var/lib/pacman/local/*/desc) instead of spawning one pacman per package.

set -u

to_mib() { awk -v b="$1" 'BEGIN { printf "%.0f", b/1048576 }'; }

tmpd=$(mktemp -d)
trap 'rm -rf "$tmpd"' EXIT

if ! pacman -Su --noconfirm --print --print-format "%n|%s" > "$tmpd/t.txt" 2>"$tmpd/e.txt"; then
    echo "RESULT transaction-invalid"
    cat "$tmpd/e.txt"
    exit 1
fi

# name|size from the local DB, one record per installed package
awk '
  /^%NAME%$/ { want = "name"; got = ""; next }
  /^%SIZE%$/ { want = "size"; got = ""; next }
  /^%/       { want = ""; next }
  want == "name" && $0 != "" { name = $0; want = "" }
  want == "size" && $0 != "" { print name "|" $0; want = "" }
' /var/lib/pacman/local/*/desc > "$tmpd/inst.txt"

awk -F'|' '
  NR == FNR { inst[$1] = $2; next }
  {
    n++; new += $2
    if ($1 in inst) { old += inst[$1]; repl++ }
  }
  END {
    printf "packages=%d\nreplacing=%d\n", n, repl
    printf "new_bytes=%.0f\nold_bytes=%.0f\ndelta_bytes=%.0f\n", new, old, new - old
    printf "new_MiB=%.0f\nold_MiB=%.0f\ndelta_MiB=%.0f\n", new/1048576, old/1048576, (new-old)/1048576
  }
' "$tmpd/inst.txt" "$tmpd/t.txt"

free=$(df -B1 / | tail -1 | awk '{ print $4 }')
echo "free_bytes=$free"
echo "free_MiB=$(to_mib "$free")"
