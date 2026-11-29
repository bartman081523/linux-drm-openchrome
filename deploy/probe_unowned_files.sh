#!/bin/bash
# Find files present in system directories that NO package owns.
# These are the only possible sources of "exists in filesystem" at commit time.
# Read-only.

set -u

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

pacman -Qlq > "$tmp/owned.raw" 2>/dev/null
grep -v '/$' "$tmp/owned.raw" | sort -u > "$tmp/owned.txt"

# Only the trees packages actually write into.
find /usr/lib /usr/lib32 /usr/bin /usr/sbin /usr/share /etc -maxdepth 4 \
     \( -type f -o -type l \) 2>/dev/null | sort > "$tmp/present.txt"

comm -13 "$tmp/owned.txt" "$tmp/present.txt" > "$tmp/orphan.txt"

echo "owned_files=$(wc -l < "$tmp/owned.txt")"
echo "present_files=$(wc -l < "$tmp/present.txt")"
echo "unowned_files=$(wc -l < "$tmp/orphan.txt")"
echo
echo "--- unowned, grouped by directory, most suspicious first ---"
awk -F/ '{ if ($2=="usr") print "/"$2"/"$3"/"$4; else print "/"$2 }' "$tmp/orphan.txt" \
  | sort | uniq -c | sort -rn | head -30
echo
echo "--- unowned in /usr/lib (maxdepth 1) ---"
grep -E '^/usr/lib(32)?/[^/]+$' "$tmp/orphan.txt" | head -60
echo
echo "--- unowned ELF or shared objects anywhere ---"
while IFS= read -r f; do
  case "$(basename "$f")" in
    *.so|*.so.*) printf 'SONAME %s -> %s\n' "$f" "$(readlink -f "$f" 2>/dev/null)" ;;
  esac
done < "$tmp/orphan.txt" | head -40
echo
echo "--- unowned regular files in /usr/lib, not symlinks (real leftovers) ---"
grep -vE '/$' "$tmp/orphan.txt" | grep -E '^/usr/lib(32)?/[^/]+$' | while IFS= read -r f; do
  [ -L "$f" ] && continue
  printf '%s\n' "$f"
done | head -40

echo
echo "RESULT unowned-count=$(wc -l < "$tmp/orphan.txt")"
