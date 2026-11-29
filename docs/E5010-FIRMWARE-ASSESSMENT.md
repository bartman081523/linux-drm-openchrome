# e5010 Firmware: what is possible, what is not, and why nothing has been flashed

Status: **no firmware write has been performed and none should be, yet.**
This document records the measurements that lead to that conclusion, the
recovery mechanisms that exist, and exactly what would have to change first.

---

## 1. The machine

| | |
|---|---|
| Firmware | Phoenix TrustedCore NB, **legacy 16-bit real mode** — not UEFI |
| Version | M1.12, release 2008-07-24 (DMI type 0) |
| Flash chip | PMC `PM49FL004`, **512 KiB**, LPC/FWH |
| Southbridge | VIA VT8237A, PCI `1106:3337` at `00:11.0` |
| Image | `images/e5010/e5010_bios_pm49fl004.bin`, md5 `4c7bde8ebdf7ea034d1e0ef5d4f3ca1e` |
| Structure | LZHUF-compressed Phoenix BCP modules — hence no readable strings in the raw image |

The ASRock 870 precedent in this repo (`asrock_870_headless_v2.bin`) is a
**DXE/PE32 patch**: it replaces a UEFI driver so the console is satisfied by a
null VESA buffer. **That technique does not transfer.** There are no DXE
drivers, no PE32 images and no console abstraction to patch in a 16-bit
real-mode BIOS. Any e5010 equivalent has to be a different kind of change.

---

## 2. The VGA bypass that already exists

The requirement was: keep booting when the GPU dies. On this machine that is
already satisfied — one layer up from the firmware:

```
GRUB_TERMINAL="console serial"
GRUB_SERIAL_COMMAND="serial --unit=0 --speed=115200 --word=8 --parity=no --stop=1"

cmdline: console=tty0 console=ttyS0,115200n8
         earlycon=uart8250,io,0x3f8,115200n8
         earlyprintk=serial,ttyS0,115200,keep
         nomodeset
```

Verified on the target:

- `printk: legacy console [ttyS0] enabled`
- `serial-getty@ttyS0.service` — **loaded, active, running**
- `nomodeset` is already set, so the kernel never needs the GPU to show output

So a dead Chrome9 costs the picture, not the machine: every kernel message and a
login shell go out over `ttyS0`.

> [!IMPORTANT]
> What this does **not** cover is the firmware's own POST screen. Between
> power-on and GRUB the display comes from the Phoenix BIOS, and there is no
> measurement showing it mirrors to serial. GRUB's `serial` terminal starts
> after the BIOS hands over. **Nobody has verified that a failed flash would be
> visible or recoverable**, and that is the decisive gap.

---

## 3. Why flashrom could not run, and what was fixed

### 3.1 The package was broken

```
installed: flashrom 1.8.0-2     -> Depends On: libcrypto.so=4-64
installed: openssl 3.6.2-2      -> provides OPENSSL_3.x / soname 3 only
"fix" in place: /usr/lib/libcrypto.so.4 -> libcrypto.so.3   (2026-11-25 10:20)
```

The symlink cannot work. Symbol **version nodes** live in the library's own
`.gnu.version_d`; `ld.so` rejects a renamed library that does not define
`OPENSSL_4.0.0`, before `main()` runs. Consequence: **there has been no working
flash tool on this machine at all** since the openssl upgrade. Every claim about
"safe rollback with flashrom" was resting on a binary that could not start.

The machine was left in a **partial-upgrade state**, and the hand-made symlink
then became the blocker for repairing it. First attempt at the full upgrade:

```
error: failed to commit transaction (conflicting files)
openssl: /usr/lib/libcrypto.so.4 exists in filesystem
Errors occurred, no packages were upgraded.
```

All 2167 MiB had downloaded successfully; only the commit failed. `pacman -Qo`
confirmed no package owned that file, it was moved aside to
`/root/libcrypto.so.4.bogus-symlink-20261129-215243`, and the transaction then
resolved cleanly. Note `--overwrite` would also have worked but would have
taught pacman to tolerate exactly the class of unowned file that caused this.

### 3.2 Fix: flashrom 1.2 built from source

`deploy/fix_flashrom.sh`. flashrom 1.2 predates the libcrypto dependency, uses a
plain Makefile (no meson/ninja — neither is installed), and installs to
`/usr/local/bin` so no package-owned file is touched. Built with
`WARNERROR=no` because v1.2 trips `-Werror` on dead variables under GCC 16.

Result:

```
$ flashrom --version
flashrom v1.2 on Linux 6.8.0-rc6-1-drm-openchrome-gac5e7e1ca4d4-dirty (x86_64)
```

### 3.3 But it crashes at the chip

From the netconsole collector — the crash was captured over the wire, not read
from a log after the fact:

```
[20:51:20] flashrom[55487]: segfault at 0 ip 000055ef1a5dd1fa
           sp 00007ffefd19ebe0 error 4 in flashrom[55ef1a5ca000+25000]
           likely on CPU 0 (core 0, socket 0)
```

and before that:

```
Error accessing DMI Table, 0x1000 bytes at 0x00000000afee6000
/dev/mem mmap failed: Operation not permitted
```

So there are **two independent blockers**, and neither is a permission bit:

1. **`CONFIG_STRICT_DEVMEM=y` and `CONFIG_IO_STRICT_DEVMEM=y`** in this kernel
   (read from `/proc/config.gz` — note `/boot/config-$(uname -r)` does not exist
   here, which is why an earlier note claiming `CONFIG_DEVMEM` was unset was
   wrong and is retracted). Strict devmem allows only known-safe ranges and
   never the LPC firmware window. A `dd if=/dev/mem` at `0xF0000` succeeds
   because that path goes through a different check than `mmap`, but
   `mmap(0xf0000)` returns `EPERM`.
2. **the segfault itself**, which happens after the failed mmap, so it is a
   robustness bug in how the "no access" case is handled — not a chip problem.

---

## 3b. The decompression attempt, and why it failed

`hw/fw_cartograph.c` locates the BCP containers, measures block entropy and tries
LZSS on the compressed regions. Results on the real image:

```
BCP containers found:  07741d BCPSEGME   07758e BCPQKB   077660 BCPMPT
entropy per 64 KiB:    0x010000-0x05FFFF = 8.00 bits/byte   (incompressible)
                       0x060000 = 4.96, 0x070000 = 6.59     (the uncompressed tail)
string probe, raw:     VGA absent, Display absent, Setup absent, LCD absent,
                       CRT absent, LVDS absent, Boot absent, Logo absent
                       only Phoenix (0x73939), VIA (0x73b3b), BIOS (0x797a8)
```

The LZSS sweeps report 25–37 % "printable" output. That number is not evidence of
decompression — it is exactly what random bytes produce:

```
random data, 1 MiB:  37.13 % printable
tool output, block 0x010000:  37 %
```

So the decoder produced noise, and any strings read out of it would have been
invented. **Recorded as a negative result: the modules are not accessible with a
plain LZSS pass.** Phoenix's own LZHUF variant needs the real container headers,
which is what the REA parser (`/run/media/julian/ML6/rea/src/firmware/PhoenixBios.ts`)
exists to read — and that parser has only been exercised on the ACPI/DSDT path,
never on this image's BCP directory.

Consequence for the question at hand: the display-initialisation code is not
reachable for inspection at this level, so a "patch the display init" plan has
nothing to patch yet. That is a statement about the tooling, not about the
firmware.

---

## 4. What a safe flash would require — none of it is in place
| requirement | state |
|---|---|
| A working flash tool | ✗ segfaults on this chip |
| Userspace access to the firmware window | ✗ blocked by strict devmem; needs `iomem=relaxed` |
| A verified read-back of the current chip | ✗ cannot be produced yet |
| A second BIOS chip (dual BIOS) | ✗ none; single `PM49FL004` |
| A recovery path that works with a dead flash | ✗ no evidence the POST screen reaches serial |
| A verified image to write | ✓ `e5010_bios_pm49fl004.bin` exists and is hashed |

Reading the list honestly: **five of six prerequisites are unmet.** Flashing now
would be a write to a single, non-redundant firmware chip on a machine whose
only recovery mechanism has never been demonstrated to work.

---

## 5. Is there anything worth flashing in the first place?

The honest answer from the existing analysis is: **probably not for performance.**

- CPU performance is set by `schedutil`, the T7500 clock and the fact that both
  cores are already at 99.8/99.2% during rendering. No firmware setting changes
  the instruction throughput.
- The GPU cannot be helped by firmware: the 3D block is a **documented negative
  result** (30 trials, engine stayed IDLE). The 2D block works and is 14.8x
  faster than CPU copies, but X never uses it — see section 6.
- The AGP aperture is already 128 MiB and the kernel reports 192 MiB of VRAM
  allocatable, which the renderer does not need: it puts the finished image in
  a shared-memory X image, not in VRAM.

The one thing firmware could plausibly improve is the **memory carveout** or the
aperture size, and neither is the bottleneck for a CPU raymarcher.

---

## 6. What is actually left unused (measured, not guessed)

**CPU.** Saturated. Two SIMD and arithmetic changes in this repo lifted the
frame rate 2.15x + ~10% at identical image output; there is nothing idle left.

**GPU.** X runs with `AccelMethod "glamor"`, but the log says:

```
(II) AIGLX: Screen 0 is not DRI2 capable
(II) GLX: Initialized DRISWRAST GL provider for screen 0
```

So every X drawing operation that *could* use the 2D engine falls back to
software rasterisation. The engine that measured 14.8x over CPU memory copies is
**not being used at all** by the desktop. That is a driver/DDX integration
project, not a firmware one, and it is the largest remaining GPU opportunity on
this machine.

---

## 7. Decision and next steps

**Do not flash.** The measured state does not support it.

The software prerequisite was repaired first: a full `pacman -Syu` (772 packages,
net +327 MiB) brings `openssl 4.1.0` alongside the compat package `openssl-3
3.5.9`, so the packaged `flashrom 1.8.0-2` gets the `libcrypto.so=4-64` it was
built against. Before starting it, the boot path was pinned with
`GRUB_TOP_LEVEL="/boot/vmlinuz-linux-drm-openchrome"` because the upgrade brings
newer `linux618`/`linux70` images and `GRUB_DEFAULT="saved"` would otherwise let
the `gnulinux-simple-<uuid>` id resolve to a kernel without the openchrome DRM
driver. Verified after `grub-mkconfig`: simple id still points at the openchrome
kernel, 25 menu entries, `boot_success=1`.

If firmware work is wanted later, this is the order that keeps it reversible:

1. Handle the no-access case in flashrom so `--flash-size` returns 512 KiB
   instead of crashing when `mmap` is refused.
2. Prove the serial console carries the **firmware POST screen**, not just the
   kernel. That is the only test standing between "recoverable" and "brick".
3. Add `iomem=relaxed` as a *separate, reversible* boot entry — a GRUB fallback
   entry, never the default — verify a read-back `flashrom -r` produces a file
   whose md5 matches `4c7bde8ebdf7ea034d1e0ef5d4f3ca1e`, and only then consider
   a write.
4. Keep the read-back image off the machine that could lose it.

Until steps 1–3 pass, the firmware stays as it is. Everything in this document
is a measurement or an explicit statement of what has not been measured.
