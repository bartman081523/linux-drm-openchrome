#!/bin/bash
# Would a reboot still land on the openchrome kernel?
# Reads everything, changes nothing. The question that matters is not "is the
# saved_entry id present" but "which vmlinuz does GRUB actually pick for it".
set -u

CFG=/boot/grub/grub.cfg
ENV=/boot/grub/grubenv

echo "=== 1. GRUB behaviour settings ==="
grep -E '^(GRUB_DEFAULT|GRUB_SAVEDEFAULT|GRUB_TOP_LEVEL|GRUB_TIMEOUT)=' /etc/default/grub
echo
echo "grubenv:"
grep -E '^(saved_entry|boot_success|boot_indeterminate)=' "$ENV"

echo
echo "=== 2. every menuentry id and the vmlinuz it boots, in file order ==="
awk '
  /^menuentry / {
     id = ""
     if (match($0, /menuentry_id_option .[^ ]+/)) {
         id = substr($0, RSTART + 20, RLENGTH - 20)
         gsub(/'\''/, "", id)
     }
     title = $0; sub(/^menuentry /, "", title); sub(/ .*/, "", title)
     cur_id = id; cur_title = title; have = 0
  }
  /^[[:space:]]*linux[[:space:]]/ {
     if (cur_id != "" && !have) {
        k = $2
        printf "%-62s %s\n", cur_id, k
        have = 1
     }
  }
' "$CFG" | nl -ba | head -40

echo
echo "=== 3. what the saved id resolves to (first match wins in GRUB) ==="
SAVED=$(sed -n 's/^saved_entry=//p' "$ENV")
echo "saved_entry = $SAVED"
RESOLVED=$(awk -v want="$SAVED" '
  /^menuentry / {
     id = ""
     if (match($0, /menuentry_id_option .[^ ]+/)) {
         id = substr($0, RSTART + 20, RLENGTH - 20)
         gsub(/'\''/, "", id)
     }
     cur_id = id; have = 0
  }
  /^[[:space:]]*linux[[:space:]]/ {
     if (cur_id == want && !have) { print $2; have = 1 }
  }
' "$CFG" | head -1)
echo "first match  = $RESOLVED"

echo
echo "=== 4. is there more than one entry with that id? ==="
COUNT=$(awk -v want="$SAVED" '
  /^menuentry / {
     id = ""
     if (match($0, /menuentry_id_option .[^ ]+/)) {
         id = substr($0, RSTART + 20, RLENGTH - 20)
         gsub(/'\''/, "", id)
     }
     if (id == want) n++
  }
  END { print n+0 }
' "$CFG")
echo "entries with id $SAVED : $COUNT"

echo
echo "=== 5. is that kernel's initramfs the one built for it? ==="
case "$RESOLVED" in
  /boot/vmlinuz-linux-drm-openchrome) IMG=/boot/initramfs-linux-drm-openchrome.img ;;
  /boot/vmlinuz-6.18-x86_64)          IMG=/boot/initramfs-6.18-x86_64.img ;;
  /boot/vmlinuz-7.3-x86_64)           IMG=/boot/initramfs-7.3-x86_64.img ;;
  *)                                  IMG="" ;;
esac
echo "kernel=$RESOLVED"
echo "initramfs=${IMG:-<none found>}"
[ -n "$IMG" ] && lsinitcpio -a "$IMG" 2>/dev/null | grep -E 'Kernel:|via-rhine|via '

echo
echo "=== 6. does that kernel carry the via DRM driver? ==="
if [ -n "$IMG" ]; then
    lsinitcpio -a "$IMG" 2>/dev/null | grep -qE 'via-rhine \[explicit\]|via ' \
        && echo "RESULT boot-path OK   openchrome kernel + its initramfs with via driver" \
        || echo "RESULT boot-path WARN via driver not listed in initramfs (may load later from /usr/lib/modules)"
else
    echo "RESULT boot-path FAIL no matching initramfs for $RESOLVED"
fi
