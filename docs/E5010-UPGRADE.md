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
if the thing really worked. Measured result: **pass=13 fail=0**.

`RESULT verify-all OK`

| check | measured |
|---|---|
| `pacman -Dk` | `No database errors have been found!` |
| `/usr/bin/flashrom --version` | `flashrom v1.8.0 (git:v1.8.0)` on the running kernel |
| `ldd /usr/bin/flashrom` | no `not found`; binds `libcrypto.so.4` |
| sonames | `libcrypto.so.4` **and** `libcrypto.so.3` both present |
| binaries | `pacman`, `sudo`, `systemctl`, `ssh`, `bash`, `su`, `login` all resolve |
| module tree | `/usr/lib/modules/6.8.0-rc6-…` present, 18 entries |
| boot pin | saved entry → `/boot/vmlinuz-linux-drm-openchrome` |
| disk | 2766 MiB free after unpacking 6864 MiB |

Version delta:

```
glibc    2.43+r22  ->  2.44+r50
systemd  260.1     ->  262.2
openssl  3.6.2     ->  4.1.0   (+ openssl-3 3.5.9 as compat)
pacman   7.1.0.r9.g54d9411-2 -> 7.1.0.r9.g54d9411-4
sudo     1.9.17.p2-2 -> 1.9.17.p2-7
```

### flashrom proves itself on the chipset

```
Found chipset "VIA VT8237A" with PCI ID 1106:3337.
```

That is the real proof: the binary runs, resolves libcrypto 4, and reaches the
southbridge. It still finds no flash device, for the reason in the last section.

The self-built v1.2 at `/usr/local/bin/flashrom` was retired **after** the
packaged one was proven, by reversible rename:

```
renamed '/usr/local/bin/flashrom' -> '/usr/local/bin/flashrom.v1.2-unused'
which -a flashrom  ->  /usr/bin/flashrom
```

### Boot path proven, not assumed

`deploy/verify_boot_path.sh` resolves the saved id the way GRUB does — first
match in file order:

```
gnulinux-simple-710170c2-…  ->  /boot/vmlinuz-linux-drm-openchrome
entries with that id: 2  (both now the openchrome kernel)
initramfs: /boot/initramfs-linux-drm-openchrome.img
  kernel: 6.8.0-rc6-1-drm-openchrome-gac5e7e1ca4d4-dirty
  via-rhine [explicit]   via   netconsole [explicit]
RESULT boot-path OK
```

All three initramfs images were rebuilt by the upgrade and are sound
(`6.8.0-rc6`, `6.18.63`, `7.3.4`).

> [!WARNING]
> "Carries the serial console" is **not** the same as "the serial console works".
> The kernel opens a console on `ttyS0`, but there is no UART at `0x3F8` — all
> register reads return `0xFF`, the scratch register does not hold a written
> value, `type` is `PORT_UNKNOWN`, and writes fail with `EIO`. So these boot
> entries are configured for a console that goes nowhere. See
> [E5010-FIRMWARE-ASSESSMENT.md](file:///run/media/julian/ML6/openchrome/docs/E5010-FIRMWARE-ASSESSMENT.md)
> §2 for the full measurement.

An earlier probe of mine reported `entries=0` and "initramfs broken". That was
wrong and is retracted: the image starts with an **uncompressed early cpio**
(the microcode block, magic `070701`), so piping the whole file through `zstd`
fails. `lsinitcpio -a` is the correct tool and shows a healthy image.

### What the upgrade did not disturb

- `/etc/default/grub` kept `GRUB_TERMINAL="console serial"`, the full serial
  console cmdline, and `GRUB_TOP_LEVEL`; pacman wrote `.pacnew` beside it.
- 12 `.pacnew` files appeared, none needs merging. Two would be a regression:
  `pacman.conf.pacnew` lowers `SigLevel` from `PackageRequired` to nothing and
  `mkinitcpio.conf.pacnew` swaps plymouth hooks for systemd hooks.
- `via.ko` still loaded (`via 204800 1`), Xorg alive, `card0` present.

### Measured effect on the renderer

The renderer binary is byte-identical to before (`md5 cc5e605…`); only the
runtime libraries changed. Benchmark at 384×240, 2 threads, `--no-audio`,
16 frames, three runs:

```
9.29  9.30  9.30 fps      (before the upgrade: 6.69 fps)
900x560, 4 frames:  1.39  1.40 fps      (before: 1.07 fps)
live internal resolution: 598x372  ->  628x390
```

**The environment did not simply get faster.** Running the *pre-SIMD* backup
binary now gives 3.09 / 3.13 fps against 3.28 fps historically — i.e. slightly
slower, not faster. So the machine is not in a better mood; the gain is
specific to the SIMD path, which now runs 3.01× the scalar path instead of
2.04×. The likely cause is the newer glibc/libm, but I have not isolated that,
so it stays a hypothesis rather than a finding.

## An open hardware problem, unrelated to the upgrade

`enp0s18` lost its link at **22:14:59**, during the systemd reload phase:

```
NetworkManager: device (enp0s18): state change: activated -> unavailable
                (reason 'carrier-changed')
```

The physical layer reports no link, and this is not a driver or config issue:

- `carrier=0`, `operstate=down`, `NO-CARRIER` — unchanged after `ip link`
  down/up cycles and after unloading and reloading `via_rhine`
- the driver's own MII status word went from `0x786d` at boot (bit 2 set =
  link up) to `0x7869` (bit 2 clear = link down)
- it persisted with `netconsole` fully unloaded, so netpoll is not the cause

So: cable, switch port, or the PHY itself. The machine stayed reachable the
whole time over WLAN at `192.168.178.129`, which is how everything above was
measured.

Consequence: **netconsole is gone** until that link returns, because it was bound
to `enp0s18`:

```
netconsole: network logging stopped on interface enp0s18 as it unregistered
```

That it worked before is not assumed — the collector at `192.168.178.21:6666`
received the boot-time self-test marker:

```
$ grep -c netconsole-selftest /var/log/netconsole-e5010.log
11
$ grep 1795974511 /var/log/netconsole-e5010.log
1
```

So the UDP path itself is sound; only its carrier is missing. netpoll cannot be
moved to `wlp0s16f4u5` — it needs a plain Ethernet ndo, not the 802.11 stack.
The settings survive in `/etc/netconsole.conf`, `/etc/modprobe.d/netconsole.conf`
and `/root/netconsole-params-20261129-222221.txt`, so it comes back on the next
boot once the cable is fixed.

> [!WARNING]
> `systemctl status netconsole-udp` reports `active (exited)` / `Result=success`
> even when nothing is being sent. The unit sets `SuccessExitStatus=0 1 2 3 4`,
> which turns every failure of `setup-netconsole.sh` into a success, and configfs
> currently shows `enabled 0` for target1. **Do not trust that unit's state as
> evidence that the channel is live** — the only proof is a marker arriving at
> the collector.

## What this does not fix

`CONFIG_STRICT_DEVMEM=y` and `CONFIG_IO_STRICT_DEVMEM=y` still refuse
`mmap` of `0xF0000`:

```
Error accessing DMI Table, 0x1000 bytes at 0x00000000afee6000
/dev/mem mmap failed: Operation not permitted
```

A working `flashrom` binary is necessary but not sufficient. Chip access needs
`iomem=relaxed` as a separate, reversible boot entry. No byte has been written
to the firmware and none will be without an external programmer and two
matching read-back dumps.
