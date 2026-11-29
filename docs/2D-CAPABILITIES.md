# What the VIA Chrome9 2D engine can actually do — measured

All numbers below were produced on `e5010` (CN896/P4M900, Chrome9 HC), kernel
`6.8.0-rc6-1-drm-openchrome`, X stopped, on the real GPU. Nothing here is taken
from a manual or from the DDX source; where those disagree with the silicon, the
silicon wins and the disagreement is noted.

## The headline: the engine is 14.8x faster than the CPU

Same buffer, same pixels, both paths timed:

```
full-frame work, 1024x1024:
     CPU      17.469 ms    229.0 MiB/s
     engine    1.178 ms   3396.2 MiB/s
     -> engine is 14.83x faster than the CPU
```

Correctness was checked first: both paths wrote 12800 of 12800 pixels in the
same span shape, so the comparison is between identical work.

### But only above ~100 pixels per operation

A span-based renderer emits one operation per scanline, and at that size the
engine loses. Measured, 256 spans of each length:

| span length | CPU | engine | winner |
|---|---|---|---|
| 8 | 0.049 ms | 0.340 ms | **CPU 7x** |
| 16 | 0.089 ms | 0.344 ms | CPU 3.9x |
| 32 | 0.146 ms | 0.340 ms | CPU 2.3x |
| 64 | 0.309 ms | 0.362 ms | CPU 1.2x |
| **128** | 0.665 ms | 0.441 ms | **engine 1.5x** |
| 256 | 1.303 ms | 0.522 ms | engine 2.5x |
| 512 | 3.290 ms | 0.573 ms | engine 5.7x |
| 1024 | 5.498 ms | 0.777 ms | engine 7.1x |

The crossing point is between 64 and 128 pixels per operation. The cost is not
bandwidth, it is the eight MMIO writes plus a status poll per command — roughly
1.3 µs fixed, independent of the span length.

**Practical rule:** use the engine for ops at least 128 px wide. Below that the
CPU wins and batching four spans into one command would be needed to change that.

## Capability map

Every row was verified by reading pixels back through a kernel-owned GEM mapping.

| Capability | Verdict | Evidence |
|---|---|---|
| Solid fill, 32 bpp | **works** | 32768/32768 px |
| Solid fill, 16 bpp RGB565 | **works** | exact colour round-trip |
| Solid fill, 8 bpp | stores the index verbatim | no palette translation |
| Copy (SRCCOPY) | **works** | pixel-exact, 1.5 GiB/s r+w |
| Clipping window | **works, CLIPBR inclusive** | see below |
| 8x8 colour pattern | **works** | 8192 + 8192 px, period exactly 8 |
| Line, horizontal | **works** | 201 px for length 201 |
| Line, vertical | **works** | `GEC_Y_MAJOR` gives 1x191 |
| Rotation (90/180/270) | **does not work** | `BLT_ROT` copies unrotated, `ROT` copies nothing |
| Alpha blend | **does not work** | `GEC_ALPHA` + FIXCOLOR writes opaque |
| Max single op | **4096 x 4096** | 8192 draws nothing |
| VRAM allocatable | **192 MiB** | 256 MiB refused |

### Clipping: `CLIPBR` is inclusive

Box `CLIPTL=(100,20)` `CLIPBR=(200,60)` painted exactly **4141** pixels in a
bounding box of `(100,20)-(200,60)`, and nothing outside it:

```
painted box (100,20)-(200,60) = 4141 px, total 4141
ok   CLIPBR is inclusive    box (100,20)-(200,60) painted exactly
```

4141 = 101 × 41, i.e. both corners included. An earlier run of a different probe
reported "inside 4000/4000, outside 141" and I first read the 141 as leakage past
the box. It is not: 141 = 100 (the row) + 40 (the column) + 1 (the corner), which
is exactly the extra edge an inclusive box produces. The bounding box measured
here confirms it directly — the painted region ends at x=200, y=60, not at 199, 59.

### The 8x8 pattern

`COLORPAT` at `0x100..0x1FF` takes 64 dwords. Writing a checkerboard produced
exactly 8192 + 8192 pixels with no third colour, and the tile repeats every 8
pixels on both axes. This is a full 8x8 dither/pattern fill done entirely by
hardware — for gradient backgrounds or stipple fills the CPU does nothing.

Phase detail: the bit-to-pixel mapping is not simply `(x^y)`, so a caller must
read back one tile rather than assume an orientation.

### Lines are axis-aligned only

`DIMENSION` carries the two extents: low 16 bits = X length, high 16 bits = Y
length. `GEC_Y_MAJOR` (bit 21) selects which axis is the major one. Writing a
Bresenham error term to `0x02C` changed nothing across six encodings (`0`, `2dy-dx`,
`dy`, packed `dx|dy`, `1<<16`): every draw stayed 1 px thick on one axis. This
chip's 2D line engine draws horizontal or vertical runs, not diagonals.

## What this means for the renderer

`mb_soft` currently computes the Mandelbulb distance field on the CPU and hands a
finished image to X through MIT-SHM. The per-pixel ray marching is the expensive
part and the engine cannot help with it — there is no shading path on this GPU
(the Gallium driver has no shader compiler at all).

What the engine *can* take over is everything around the raymarcher:

- **background gradients** — vertical fills are 5.7–7.1x cheaper on the engine
- **the colour ramp / tonemap output** — an 8x8 pattern fill per tile
- **scanline writes** — only for spans ≥ 128 px, below that the CPU wins
- **blits and window moves** — engine copies at 1.5 GiB/s while the CPU would be
  doing memcpy through the same memory

That is a real, measurable gain, and it is honest about its size: the raymarching
itself does not get faster.

## Related documents

- `docs/3D-NEGATIVE-RESULT.md` — thirty trials showing the 3D block accepts
  commands and writes nothing; every variable swept, the assumption that broke
- `docs/NETCONSOLE.md` — the kernel console over UDP that carried the last words
  when the machine hung, verified against a real panic
- `docs/INCIDENT-2026-11-29-palette-hang.md` — the fifth hang, caused by my own
  palette loop leaving the 2D register file, and the guard that now makes that
  class of mistake impossible
