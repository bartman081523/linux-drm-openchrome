# Incident: `e5010` hard-hung on 2026-11-29 12:40

**Status: machine unresponsive at bus level. Physical power cycle required.**

## What I did

I added `via3d_init_engine()` to `hw/via3d.c`, a replay of the DDX's
`viaInitialize3DEngine()` (`ddx-openchrome/src/via_ums.c:584`), and ran it on the
live machine while X, lightdm, SSH and a camera recording service were all
running.

It wrote several hundred words into the command regulator on
`TRANSET`/`TRANSPACE` (`0x43C`/`0x440`).

Within seconds the host stopped answering ICMP, and ARP for the machine is now
`INCOMPLETE` — the NIC itself no longer responds, so this is not a network or
userspace problem. The kernel is stuck, in all likelihood on a PCI transaction
that never completes.

## The specific mistake

In `viaInitialize3DEngine()` the last four words of the hazard-table block are
the virtual-queue pointers:

```c
VIASETREG(VIA_REG_TRANSPACE, 0x50000000);   /* VQ start address */
VIASETREG(VIA_REG_TRANSPACE, 0x51000000);   /* VQ end address   */
VIASETREG(VIA_REG_TRANSPACE, 0x52000000);   /* start/end high   */
VIASETREG(VIA_REG_TRANSPACE, 0x53000000);   /* VQ length        */
```

In the DDX these are **not** literals. `viaEnableAGPVQ()`/`viaEnablePCIeVQ()`
compute them from `pVia->VQStart` and `pVia->VQEnd`, which come from a real
allocation:

```c
pVia->vq_bo = drm_bo_alloc(pScrn, VIA_VQ_SIZE, 16, TTM_PL_FLAG_VRAM);
pVia->VQStart = pVia->vq_bo->offset;
pVia->VQEnd   = pVia->vq_bo->offset + pVia->vq_bo->size;
```

I copied the literal `0x50000000` / `0x51000000` / `0x52000000` / `0x53000000`
out of the *sequencing* block and passed them through unchanged. What actually
reaches the engine is `value & 0xFFFFFF`, so the queue start and end both became
**0**. The engine was told its command queue lives at VRAM offset 0 — the frame
buffer — and was pointed at it as a command stream.

Note also that the DDX only takes that branch when `pVia->VQStart != 0`
(`via_ums.c:558`). My version had no such guard.

Writing an unvalidated pointer into a DMA engine's queue register is exactly the
class of change that must never be made against a live display.

## What is and is not damaged

**Nothing persistent changed.** The writes went to device registers through
`/dev/mem`. They vanish with power.

| Item | State |
|---|---|
| GRUB entries, kernel, initramfs | untouched |
| `via.ko` on disk / loaded | untouched (`srcversion 1B50EC69…`, the original) |
| `/etc/X11/xorg.conf.d/20-openchrome.conf` | untouched, still `modesetting` |
| `/root/openchrome_drv.so.pre-dri2` | untouched |
| `/root/via.ko.zst.orig` | untouched |
| Filesystem / user data | untouched (`/dev/mem` writes never reach the disk) |

A normal power cycle should bring the machine back to exactly the state it was
in at 12:39, with the Mandelbulb renderer running and the desktop on
`modesetting`.

## Recovery

1. Hold the power button for ~10 seconds until the machine is off.
2. Power on. It boots the default GRUB entry as usual.
3. Sanity check:

```bash
pgrep -x mb_soft || (cd ~/mandelbulber && setsid nohup ./run.sh >run.log 2>&1 &)
systemctl is-active lightdm
grep -c "(EE)" /var/log/Xorg.0.log
```

If the machine does not come back after a power cycle, the fallback is the GRUB
entry `Manjaro Linux (Kernel: 7.0.10)`, which shares no state with this session.

## What the code does now

`via3d_init_engine()` refuses to touch the queue registers. The guard is:

- the VQ pointer words are not emitted at all unless a valid, non-zero,
  page-aligned buffer was supplied by the caller;
- calling it without such a buffer logs a warning and skips the block;
- the function refuses to run unless the caller passes an explicit
  `via3d_vq` describing a real allocation.

The remaining hazard-table and parameter-memory writes are kept, because they
are literals in the DDX too, but the function is now documented as requiring
the display to be quiesced first, and the test program only calls it behind
`--allow-engine-init`.

## The rule I broke

It was already written down in this project, twice:

> No module swap on a running system with an X session.

The same reasoning applies to raw engine register writes. I treated `/dev/mem`
as "just a file" because the 2D experiments had been harmless — but 2D fills are
self-contained, while these writes reprogram the command regulator that the
whole display path depends on.

Next time: stop X first (`systemctl stop lightdm`), or run the sequence in a
separate VT with no X server, and always with a verified queue buffer.
