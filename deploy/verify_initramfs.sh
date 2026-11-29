#!/bin/bash
# Verify the rebuilt initramfs for the pinned boot kernel is actually usable.
# A broken initramfs on the default entry means an unbootable machine, so this
# checks structure first, then content, and never concludes "missing" from an
# extraction that itself failed.
set -u

IMG=/boot/initramfs-linux-drm-openchrome.img
echo "image: $IMG"
ls -la "$IMG"

echo
echo "=== 1. is the image structurally sound? ==="
# mkinitcpio writes a zstd-compressed cpio archive. Count entries; a failed
# pipeline yields 0, which must NOT be read as "modules missing".
TOTAL=$(zstd -dc "$IMG" 2>/dev/null | cpio -t 2>/dev/null | wc -l)
echo "entries=$TOTAL"
if [ "$TOTAL" -lt 100 ]; then
    echo "RESULT initramfs-structure BROKEN  (extraction yielded only $TOTAL entries)"
    echo "-> the pipeline itself failed, content checks below are meaningless"
    exit 1
fi
echo "RESULT initramfs-structure OK"

echo
echo "=== 2. the modules that must be in there (correct file names) ==="
zstd -dc "$IMG" 2>/dev/null | cpio -t 2>/dev/null > /tmp/initramfs-list.txt
for pat in 'via-rhine' 'netconsole' 'libahci\|ahci' 'ext4' 'sd_mod'; do
    n=$(grep -cE "$pat" /tmp/initramfs-list.txt)
    printf '  %-22s hits=%s\n' "$pat" "$n"
done

echo
echo "=== 3. does it carry a kernel and the early hooks? ==="
grep -E '^kernel/x86/boot|^early|^usr/lib/initcpio' /tmp/initramfs-list.txt | head -5
echo "init entries: $(grep -cE '^init$|^early' /tmp/initramfs-list.txt)"

echo
echo "=== 4. the config the image was built from, right now ==="
grep -E '^(MODULES|HOOKS|COMPRESSION)=' /etc/mkinitcpio.conf

echo
echo "=== 5. is /etc/mkinitcpio.conf still the file pacman left alone? ==="
ls -la /etc/mkinitcpio.conf /etc/mkinitcpio.conf.pacnew
echo "note: the .pacnew proposes systemd-based hooks; the active config keeps"
echo "      plymouth + MODULES=(via_rhine netconsole), which is what boots today."

echo
echo "=== 6. all three images present and freshly built ==="
ls -la /boot/initramfs*.img 2>&1
echo
echo "RESULT initramfs-check done entries=$TOTAL"
