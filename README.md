# Chrome9 HC: 2D engine driver, DRI2 DDX, and a Mandelbulb renderer

Work on a VIA Chrome9 HC (P4M900, `1106:3371`) graphics stack in a ThinkPad-class
laptop (`e5010`), running Manjaro with a self-built 6.8 kernel that carries the
out-of-tree OpenChrome DRM driver.

Everything here was measured on that machine. Claims without a measurement are
marked as hypotheses. Where an earlier belief of mine turned out to be wrong,
the correction is written down rather than quietly dropped.

---

## The headline result

**The 2D engine was reachable all along — one register blocked it.**

```
PASS fill 200x96                        rc=0 19200/19200 px
PASS fill does not bleed                right=0x00000000 below=0x00000000
PASS second fill replaces first         new=19200 old=0
PASS copy 200x96 to 280,140             rc=0 19200/19200 px
PASS throughput 320x320 fills           64 fills 7.2 ms -> 3494 MiB/s
```

The blocker was `KEYCONTROL` (offset `0x02C`). Its bits 31:28 are the
destination byte mask. It held a non-zero mask, so the engine acknowledged every
command — `GECMD` read back exactly what was written, `STATUS` reported idle —
while silently suppressing every destination write. Clearing it makes the
engine work at **3.5 GiB/s**.

That explains why two earlier attempts of mine concluded "engine silent" and why
the DDX never needed to worry: it always calls
`viaAccelTransparentHelper_H2()` first, which builds `KEYCONTROL` from scratch.

---

## What is in here

| Path | What it is |
|---|---|
| `hw/` | **`via2d`**: a standalone userspace driver for the 2D engine. Header, implementation, test suite, scanout experiment. |
| `tools/` | Measurement programs, one question each. Every one prints a `RESULT ...` line. |
| `ddx-openchrome/` | The X driver, with a new DRI2 implementation (`src/via_dri2.c`). |
| `kernel-patch/` | Out-of-tree `via.ko` with the TTM domain fix, built against the running kernel. |
| `mandelbulber_cpp/` | The Mandelbulb renderer: original GLSL sources plus `mb_soft`, a CPU renderer with XShm presentation. |
| `docs/` | VIA programming manuals (2D and 3D/Video). These are the authority for every register used. |
| `deploy/` | Netconsole setup for both ends: the target's systemd unit and the collector service. See `docs/NETCONSOLE.md`. |

---

## What the hardware can and cannot do

Measured, in the order the questions came up.

### 1. There is no shader path

| Fact | Evidence |
|---|---|
| The Gallium driver declares GLSL **1.20** | `PIPE_CAP_GLSL_FEATURE_LEVEL: return 120;` in `openchrome_screen.c` |
| It has **no shader compiler** | `openchrome_create_shader_state()` copies the struct and nothing else; there is no `nir`/`tgsi` translation anywhere in the driver |
| It **draws nothing** | `openchrome_draw_vbo()` and `openchrome_clear()` are empty function bodies |
| The app needs GLSL **3.30** | `#version 330 core`, VAO, RGBA32F FBO in `exp1_shaders.h` |

So a GLSL 3.30 raymarcher cannot execute on this GPU today. Not a configuration
problem — there is no code in the driver that could turn GLSL into Chrome9
instructions. llvmpipe is the only thing that runs those shaders, and that is
software by definition.

### 2. DRI2 works as a transport, not as a renderer

Implemented in `ddx-openchrome/src/via_dri2.c` (~410 lines): GEM flink buffers,
blit-on-swap, GetMSC/WaitMSC, AuthMagic. With the openchrome DDX active:

```
(II) CHROME(0): [DRI2] Setup complete
(II) CHROME(0): DRI2 1.2 initialized (GEM flink transport, blit on swap)
(II) GLX: Initialized DRI2 GL provider for screen 0
```

The client then reports `Accelerated: yes` with the real VIA device ID — and
draws nothing, because it ends in the empty `clear`/`draw_vbo` above. That is
why the desktop stays on `modesetting`.

### 3. DRI3 is missing on the client side

The Mesa tree was configured `--disable-dri3` and contains no
`state_trackers/dri/dri3.c`; the GLX half (`src/glx/dri3_glx.c`) is present but
needs `__DRIimage` v7 plus `createImageFromFds`. Modern clients (Mesa 26) speak
only DRI3. So this is a backport, not a switch.

### 4. The 2D engine does work — see above

### 5. The 3D engine can be initialised from userspace — the draw is still open

Correction of what this section used to say. I had surveyed `BAR1+0x800`, found
zeros, and concluded "3D engine not initialised / dead". The register window is
at **`0x400`**, not `0x800` — `0x800` is the burst area. A read cannot tell
"idle" from "absent" anyway; only a write plus an observable reaction can.

Measured since then:

| Fact | Evidence |
|---|---|
| 3D window is `BAR1+0x400` | `via_bar_scan`: `0x400` 4/16 non-zero, `0x800` 0/16 |
| `0x400` bit 0 = 3D busy, bit 1 = 2D, bit 4 = command regulator, bit 5 = vertex processor | `0x0f000000` all idle; `0x0f000021` 3D + vertex BUSY |
| `TRANSET`/`TRANSPACE` are drivable from userspace | stage 0: a single `TRANSET` write, no hang, machine survives |
| The full init sequence runs | stages 1–8, individually and together, each `rc=0` |
| The hard hang was `0x41c`/`0x420` | removed; the complete sequence now runs without wedging the bus |
| The emitted vertex block matches the DDX **exactly** | `via3d_quad_verify`: 22/22 words identical to `via3DEmitQuad`, 7/7 PASS |
| The draw still times out | `rc=-4`, status `0x0f000021` |

So the engine is reachable and programmable. What remains is the untextured
solid draw, and the vertex block is no longer a suspect: it is byte-identical to
the only sequence known to drive this chip. The open question is the state
around it, because the DDX has **no untextured 3D path** to copy — every 3D call
in the driver sets `numTextures >= 1`, and `viaExaSolid_H2()` uses the 2D engine.
A textureless 3D fill is inferred on this hardware, not demonstrated.

> [!WARNING]
> The 3D engine is a hazard on this machine. Four hard hangs came from it. A
> device reporting 3D BUSY is never touched again; the only clean recovery is a
> reboot. Each risky step writes its name to disk **before** the access, and
> netconsole (see `docs/NETCONSOLE.md`) carries the kernel's last words over UDP
> when the scheduler is already gone.


### 6. The engine cannot present

```
engine fill visible via X : 0 / 28800 (0.0%)
engine fill present in VRAM: 28800 / 28800 (100.0%)
```

The engine writes the scanout buffer perfectly, and the X server immediately
paints its own copy over it. A CPU write through BAR0 is equally invisible for
the same reason. Presentation stays with X.

---

## `mb_soft` — the Mandelbulb renderer

The original program needs a GLSL 3.30 GPU. This machine has none, so `mb_soft`
evaluates the distance field on the CPU and hands the finished image to X
through MIT-SHM. **No OpenGL, no llvmpipe, no GLX in the path.**

```bash
g++ -std=c++20 -O3 -march=native -fno-math-errno -ffp-contract=fast \
    -pthread mb_soft.cpp -o mb_soft -lX11 -lXext
./mb_soft --exp 1 --width 900 --height 560 --threads 1
```

Interactive: `[1-3]` experiment, `[SPACE]` pause/HQ, `[+/-]` resolution,
`[q]` quit. Offscreen: `--render-still out.ppm`, `--bench N`.

### Two optimisations that were measured, not guessed

**Single precision, and three divisions fewer.** The reference normalises twice
per iteration (`/r` and `/rho`). Writing `w = (z.y, rho)` and `v = (z.x, z.z)`
unnormalised, the `r^8` factor cancels algebraically:

```
z = r^8 * (th^8)  with th^8 = w^8/r^8
  → x = w8.y * v8.x / rho8
  → y = w8.x
  → z = w8.y * v8.y / rho8
```

One division per iteration instead of four, and no square roots for
normalisation. Together with `float` this took the frame rate from **0.16 to
1.96 fps** at 320x200 — a factor of 12.

**Tonemap lookup table.** Presentation ran a `pow()` per channel per pixel,
~4.5 million per frame at 900x560. A 4096-entry table over `[0,4)` replaces them.

### Thread count: one is faster than two here

```
1 thread  : 2.01 fps at 320x200
2 threads : 0.94 fps at 320x200
```

The machine has 2 cores and a permanent unrelated load of ~1.4 (a camera
recording service holds 60% of one CPU; load average 5.6). Under that pressure a
second render thread only adds contention. `--threads 1` is therefore the
default recommendation on this specific box, which is the opposite of the usual
advice — and it is a property of the machine's current load, not of the code.

---

## Building and running the 2D engine driver

```bash
cd hw
gcc -O2 -Wall -D_POSIX_C_SOURCE=200809L via2d.c via2d_test.c -o via2d_test
sudo ./via2d_test
```

The API needs root because it opens `/dev/mem`. A future version should move the
mapping into the kernel, where the device already owns it.

```c
int err;
via2d_ctx *ctx = via2d_open(&err);
via2d_fill(ctx, vram_offset, pitch, x, y, w, h, 0x0033CC99);
via2d_copy(ctx, src_off, src_pitch, sx, sy, dst_off, dst_pitch, dx, dy, w, h);
via2d_close(ctx);
```

`vram_offset` comes from `VIA_GEM_ALLOC`; offset and pitch must be 8-byte
aligned because the hardware stores them as `>>3` fields.

> [!WARNING]
> Requesting domain `4` from `VIA_GEM_ALLOC` on the currently loaded module
> oopses the kernel (`via_gem_alloc_ioctl+0x16f`, `CR2=0x14`). The on-disk
> module fixes it, but the running one is the original. Use domain `2`
> (VRAM mem_type).

---

## Correcting three of my own claims

1. **"GEM_OPEN is broken in the kernel."** Wrong. My probe used
   `struct drm_gem_open {handle, name, size}`; the correct layout is
   `{name, handle, size}`. After fixing it, flink/open/PRIME all work.
2. **"There is a repeater, it needs a restart."** Wrong. There is exactly one
   AVM BSSID. The WiFi fault is elsewhere and is documented separately.
3. **"The engine does not execute commands."** Wrong. The engine executed them
   and discarded the results because of a stale `KEYCONTROL` mask.

Each of these came from trusting an inference over a measurement. The
`RESULT ...` line in every tool exists so that the next conclusion rests on an
output rather than on plausibility.

---

## Status

| Item | State |
|---|---|
| 2D engine from userspace | **works**, 3494 MiB/s, 5/5 tests |
| Mandelbulb in the desktop | **runs**, image verified via `XGetImage` |
| DRI2 in the DDX | transport verified, no pixels (empty Gallium render paths) |
| DRI3 | not present in this Mesa build |
| GLSL 3.30 on this GPU | impossible today: no shader compiler exists |
| Desktop | stays on `modesetting`, 0 errors |
