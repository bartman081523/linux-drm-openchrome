# e5010 — repairing the package state so `flashrom` works again

Everything here was measured on `e5010` (192.168.178.85), Core2 Duo T7500,
2641 MiB, VIA Chrome9 HC, PMC `PM49FL004` 512 KiB on LPC.

## The actual failure

`flashrom 1.8.0-2` is built against `openssl 4`:

```
Depends On: libcrypto.so=4-64 libftdi libusb pciutils
```

The installed `openssl 3.6.2-2` provides only `OPENSSL_3.x` / soname 3. The
system was in a partial-upgrade state. Someone had papered over it with

```
/usr/lib/libcrypto.so.4 -> libcrypto.so.3      (2026-11-25 10:20)
```

which cannot work: symbol version nodes live inside the library's own
`.gnu.version_d`, and `ld.so` rejects a library that does not define
`OPENSSL_4.0.0` before `main()` runs.

## Why the first upgrade attempt failed

```
error: failed to commit transaction (conflicting files)
openssl: /usr/lib/libcrypto.so.4 exists in filesystem
Errors occurred, no packages were upgraded.
```

All 2167 MiB had downloaded fine; only the commit failed. `pacman -Qo` showed
no package owned the file, so it was **moved aside**, not deleted:

```
/root/libcrypto.so.4.bogus-symlink-20261129-215243
```

`--overwrite=/usr/lib/libcrypto.so.4` would also have worked, and would also
have taught pacman to ignore the exact class of unowned file that caused this.
Moving it keeps the conflict check honest.

## The boot kernel had to be pinned first

`/etc/default/grub` says:

```
GRUB_DEFAULT="saved"
GRUB_SAVEDEFAULT="true"
```

and `/boot/grub/grubenv` holds `saved_entry=gnulinux-simple-710170c2-...`.
At the time of measurement that id resolved to `/boot/vmlinuz-linux-drm-openchrome`
— the hand-built kernel carrying the openchrome DRM driver (`via.ko`, loaded,
`via 204800 1`).

But the transaction contains newer `linux618` and `linux70` images, and
`grub-mkconfig`'s `10_linux` sorts kernels by version. After the next run the
same id can resolve to a kernel **without** that driver. The machine would still
boot, on `nomodeset` only, and the 3D engine would be gone.

Fix, applied before anything was installed — `deploy/pin_boot_kernel.sh`:

```
GRUB_TOP_LEVEL="/boot/vmlinuz-linux-drm-openchrome"
```

`/etc/grub.d/10_linux` supports it at line 234 (`grub_move_to_front`). Verified
after regeneration:

```
RESULT boot-kernel-pinned
simple_entry_kernel=/boot/vmlinuz-linux-drm-openchrome
menuentries=25
boot_success=1
```

Backups: `/root/grub-pin-backup-20261129-215710/`.

## What the transaction is

```
targets        769 (772 with linux-meta replacement)
Total Installed Size   6864.11 MiB
Net Upgrade Size        327.36 MiB
free before             3599 MiB
archives                all present in /var/cache/pacman/pkg, 0 .part files
```

Key packages: `glibc 2.44`, `systemd 262.2`, `openssl 4.1.0` **plus**
`openssl-3 3.5.9-2` (the compat package that keeps `libcrypto.so=3-64`
available for everything not yet rebuilt), `pacman 7.1.0.r9.g54d9411-4`,
`sudo 1.9.17.p2-7`, `xorg-server 21.1.26`, `mesa 26.2.7`, `libdrm 2.4.134`.

## What was checked to be harmless

**GRUB will not touch the MBR.** Extracted the scriptlets from the cached
archives:

| package | scriptlet |
|---|---|
| `install-grub 2:2.16-4` | empty — no `grub-install` |
| `grub 2:2.16-4` | only prints "run install-grub / update-grub", restores `.pacsave`, returns early |
| `update-grub 2:2.16-4` | none |

`/etc/default/grub` is registered as `[modified]` in the package's backup list,
so pacman leaves it alone and writes `grub.pacnew` beside it. The serial console
lines and `GRUB_TOP_LEVEL` survive.

**The hand-built kernel is a package after all.** An earlier note in this repo
claimed it was not managed by pacman. That was wrong:

```
/usr/lib/modules/6.8.0-rc6-1-drm-openchrome-gac5e7e1ca4d4-dirty/
  is owned by linux-drm-openchrome-git 6.8.r1253665.ac5e7e1ca4d4-1
  is owned by linux-drm-openchrome-headers-git 6.8.r1253665.ac5e7e1ca4d4-1
```

It is not in the transaction (`NO_OVERLAP` against `linux618`, `linux70`,
`linux-meta`), so its module tree is not touched.

**The AUR X driver cannot break.** `xf86-video-openchrome-git` is foreign and
will not be rebuilt by this upgrade. It also does not matter: Xorg does not load
it. From `/var/log/Xorg.0.log`:

```
(II) LoadModule: "modesetting"
(II) Loading /usr/lib/xorg/modules/drivers/modesetting_drv.so
(**) modeset(0): Option "AccelMethod" "glamor"
(II) modeset(0): glamor: Using OpenGL 4.6 context.
(II) modeset(0): Refusing to try glamor on llvmpipe
(II) modeset(0): glamor initialization failed
```

So the desktop runs on `modesetting` + software rasterisation, not on the VIA
DDX. `/dev/dri` contains `card0` and no render node, which is consistent.

**`linux70` disappears.** It is a foreign package (`pacman -Qm`) and the
transaction replaces it with the repo package `linux-meta`. The 7.0 fallback
entry goes away; `linux618` stays as a fallback, and the pinned default is the
openchrome kernel.

## Verification after the upgrade

`deploy/verify_upgrade_v2.sh` — every line is a `RESULT` that can only be `OK`
if the thing really worked:

- `pacman -Dk` produces **no output** (empty stdout = no unsatisfied dependency)
- `/usr/bin/flashrom --version` by **absolute path** — `command -v` would be
  enough to find the `/usr/local` shadow and prove nothing
- `ldd /usr/bin/flashrom` has no `not found`
- `libcrypto.so.4` **and** `libcrypto.so.3` both present
- `pacman`, `sudo`, `systemctl`, `ssh`, `bash`, `su`, `login` all callable
- `/usr/lib/modules/$(uname -r)` still exists
- saved GRUB entry still points at `/boot/vmlinuz-linux-drm-openchrome`

Then `deploy/post_upgrade_flashrom_v2.sh` retires the self-built v1.2 shadow at
`/usr/local/bin/flashrom` — but only after the packaged binary has proven it
runs.

## What this does not fix

`CONFIG_STRICT_DEVMEM=y` and `CONFIG_IO_STRICT_DEVMEM=y` still refuse
`mmap` of `0xF0000`. A working `flashrom` binary is necessary but not
sufficient; chip access needs `iomem=relaxed` as a separate, reversible boot
entry. No byte has been written to the firmware and none will be without an
external programmer and two matching read-back dumps.
