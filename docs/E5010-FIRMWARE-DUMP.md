# e5010 firmware — the first real dump, and what it actually contains

Measured on e5010 (192.168.178.85), 2026-11-29. Every number here came from the
machine; nothing is inferred.

## Why there was no dump until now

`flashrom` had been unable to start at all (missing `libcrypto.so=4`). After the
full upgrade it starts, but two further obstacles had to be removed:

**1. flashrom disabled its own buses.**

```
Found chipset "VIA VT8237A" with PCI ID 1106:3337.
Skipping chipset enable: No supported buses enabled.
```

Cause, from the same log:

```
DMI string chassis-type: "Other"
DMI chassis-type is not specific enough.
```

flashrom could not tell laptop from desktop, assumed laptop, and switched off
the internal buses for safety. The override
`-p internal:laptop=this_is_not_a_laptop` re-enables them. That warning is about
EC interaction during erase/write — it does not apply to a read.

**2. `CONFIG_STRICT_DEVMEM=y` blocked the firmware window.**

```
/dev/mem mmap failed: Operation not permitted
```

Lifted with `iomem=relaxed`, which is why the dev entry carries it (see below).

## The chip

```
Found PMC flash chip "Pm49FL004" (512 kB, LPC, FWH)
  mapped at physical address 0x00000000fff80000
```

Note the address: **0xFFF80000**, not the legacy `0xF0000` window. This is a
512 KiB part at the top of the 4 GiB space.

## The dump, and why it is trustworthy

```
size    524288 bytes
sha256  3625e18c99c99cba58dbce06e0f038d6264c981fb6814b830ebede3b12fa960f
```

Three independent confirmations, not one:

| check | result |
|---|---|
| two separate `flashrom -r` reads | identical hash |
| third read, compared later | identical hash |
| direct `mmap` of `/dev/mem` at `0xFFF80000`, compared byte for byte | **512 KiB identical** |

The last one matters most: flashrom reads through its own LPC/FWH path, the
`mmap` goes through the chipset's memory window. Two different access paths
agreeing exactly is much stronger than flashrom agreeing with itself.

Content is plausibly programmed firmware: 8.2 % `0xFF`, 3.6 % `0x00`, all 256
byte values present, and the string `Phoenix TrustedCore(tm) NB` at `0x73939` —
which matches what DMI reports (`M1.12`, `07/24/2008`,
`Phoenix Technologies LTD`).

The image is kept off the machine at
`images/e5010/e5010_bios_pm49fl004.bin` in this repo, plus on the host.

## Map of the image

```
0x00000-0x03fff  entropy 4.96  structured   <- boot block / reset code
0x04000-0x5ffff  entropy 7.97-7.99           <- compressed payload (~352 KiB)
0x60000-0x6bfff  entropy 4.7-6.9 structured
0x6c000-0x6ffff  entropy 0.00                <- 16 KiB all zeros
0x70000-0x7bfff  entropy 5.2-6.9 structured  <- carries the BCP/DMI area
0x7c000-0x7ffff  entropy 6.97
```

BCP containers, as located by `hw/fw_cartograph.c`:

```
07741d  BCPSEGME
07758e  BCPQKB
077660  BCPMPT
```

Reset vector at `-16`: `e9 68 b6 00 …` — a near jump to `0x8b65b`.

**Correction to an earlier note in this repo:** the image was described as
"LZHUF-compressed throughout, hence no readable strings". That is only true for
`0x04000-0x5ffff`. The top 128 KiB is largely plain 16-bit code and contains 407
readable strings, including `Legacy Add-in ` and `Legacy Lan ID B`. The
description has been fixed rather than repeated.

## The `0xF0000` window is shadow RAM, not the chip

Reading `0xF0000..0xFFFFF` gives different bytes than the chip block at the same
offsets — 96.6 % differ. That is not an error, and it is worth recording why.

The window contains strings that cannot live in flash:

```
'DREVO X1 SSD-(S1)'        <- the POST enumerated this disk
'Serial ATA Port 1'
'Serial ATA Port 3'
```

and the same firmware strings appear at *shifted* offsets:

```
Phoenix      window 0x04839   chip 0x73939
TrustedCore  window 0x04841   chip 0x73941
```

Both shifted by exactly `0x6F100`. So the window is the decompressed/relocated
copy that the BIOS builds in shadow RAM during POST, not a linear view of the
chip. **A dump/window comparison can therefore never match, and expecting it to
is the mistake.** The chip dump is the authoritative artifact.

## What this changes for the flashing question

Before: "no working flash tool, no image, cannot even look at the chip."
Now: the tool works, the image exists, it is verified twice over, and the chip
identity is confirmed by two access paths.

What is still missing before any write:

1. **A working recovery console.** There is no UART on this machine — measured:
   all registers at `0x3F8` read `0xFF`, the scratch register does not hold a
   written value, `type` is `PORT_UNKNOWN`, writes return `EIO`. netconsole is
   the only channel, and it depends on the NIC and its driver.
2. **Proof that the serial/net channel shows the firmware POST screen**, not
   just the kernel. Unverified.
3. **A reason to write at all.** Nothing measured so far would be improved by a
   modified image. The VGA bypass the user asked about already exists at the OS
   level; the ASRock DXE patch has no counterpart in a 16-bit Phoenix BIOS.

Until 1 and 2 are settled, a bad write means an unrecoverable machine that
needs an external programmer (CH341A + SOIC-8 clip) and the dump above to
restore from. The dump is therefore the most valuable artifact produced here.

## The dev boot entry

`GRUB_DEFAULT="e5010-dev"`, fixed id, 26 entries total, every old one untouched,
`GRUB_SAVEDEFAULT=false` so a one-off manual pick does not become permanent:

```
menuentry "e5010 DEV (openchrome, netconsole, iomem=relaxed)" --id e5010-dev

linux /boot/vmlinuz-linux-drm-openchrome root=UUID=710170c2-...
      rw console=tty0 loglevel=7 ignore_loglevel log_buf_len=16M
      printk.devkmsg=on nomodeset iomem=relaxed
      netconsole=6665@192.168.178.85/eth0,6666@192.168.178.21/74:56:3c:ed:62:21
initrd /boot/intel-ucode.img /boot/amd-ucode.img /boot/acpi_override.img
       /boot/initramfs-linux-drm-openchrome.img
```

`console=ttyS0` is gone: there is no UART, so it only produced an agetty
restart loop every 10 s. `serial-getty@ttyS0` is now masked for the same reason.

### What the netconsole path actually delivers, measured

Three attempts, each measured against the collector rather than assumed:

| attempt | first packet reached the collector |
|---|---|
| `After=network-online.target` (original) | ~22 s |
| `netconsole=` alone on the cmdline | **nothing** |
| route-free configfs script from sysinit | **20.7 s** |

Two findings worth keeping:

**A second `netconsole=` parameter does nothing.** The kernel logs
`Unknown kernel command line parameters "... netconsole=..."` and passes it to
userspace. The module parameter takes one value. The earlier idea of naming both
`eth0` and `enp0s18` to win a rename race was therefore pointless.

**`ip route get` was the entire delay.** The old helper resolved its interface
with `ip route get <remote>`, which needs a route, which needs NetworkManager.
At sysinit there is none, so the channel could not come up before ~22 s. The
replacement writes configfs fields directly with a known interface name, needs
no route, and binds within 122 ms of being started.

**But sysinit itself is late on this machine.** The waiter logs
`netconsole-early: enabled at 4s on enp0s18`, and that 4 s is counted from its
own start - the earliest kernel message that actually reached the collector was
`[20.69]`. `systemd-udevd` alone finishes around 16 s here, so no userspace
helper can report earlier than that. The honest statement is: **netconsole is
reliable from ~21 s, which covers a userspace hang but not a hang in the first
15 seconds.** For those, only the cmdline parameter could help, and it does not
deliver on this machine because the switch port is not trained that early.

This is documented rather than papered over, because a recovery channel that is
believed to be earlier than it is, is worse than one whose limits are known.
