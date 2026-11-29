# 3D rasteriser: what is measured, what is ruled out, what remains

Status: **the 3D block accepts commands and writes nothing.** This document is the
complete negative result, so the next attempt does not repeat thirty trials.

Everything below was measured on `e5010` (CN896/P4M900, Chrome9 HC), kernel
`6.8.0-rc6-1-drm-openchrome`, X stopped, 2D engine untouched.

## The one control that makes the rest meaningful

Every trial ends by scanning for written dwords. That scan is worthless without
proof that the buffer being scanned is reachable at all. So each run starts with
the **2D engine** filling the same VRAM offset, same pitch, same allocation:

```
control: 2D red = 262144 / 262144 -> harness valid
```

The 2D engine writes 100 % of the pixels. Therefore the offset, the pitch, the
allocation and the read-back are all correct, and a 3D result of "nothing
written" is a statement about the 3D pipeline, not about the harness.

A second reader exists for offsets outside a mapping: the 2D engine copies from
any VRAM address into a mapped buffer, so it works as a VRAM scope. It touches
no 3D register.

## Two facts about the engine's contract, both earned

**1. `HVTXNum` is read and counted.** HParaType `04h`, sub-address `24h`.

```
HVTXNum = 3, three vertices sent   -> 0x0f000000  IDLE
HVTXNum = 1, three vertices sent   -> 0x0f000021  BUSY forever
HVTXNum = 6, three vertices sent   -> 0x0f000000  IDLE   (engine waits for 3 more)
```

If the register were ignored, the second line could not happen. It does. So the
sub-address map of HParaType `04h` is live on this silicon — which is the best
available evidence about where the primitive controls go.

**2. Declaring the vertex layout changes behaviour.** HParaType `04h`,
sub-address `00h` (`HFVFLEN`, words per vertex):

```
vertices WITHOUT FVF declaration  -> 0x0f000021  BUSY forever
vertices WITH FVF, HVTXNum match  -> 0x0f000000  IDLE, spins=0
```

**3. The block header alone is harmless.** Opening ParaType `00h` and writing
nothing leaves the engine idle. The state change comes from what goes inside.

## What was tried and ruled out

| Variable | Values tried | Result |
|---|---|---|
| Vertex block content | 22-word DDX-identical block | `via3d_quad_verify` 22/22 identical, no pixels |
| Fire word position | inside block (1×, 2×), own NotTex block, after re-open | all idle, no pixels |
| Block termination | left open, closed with new TRANSET, HVTXNum→0 | all idle, no pixels |
| Coordinate space | `[0,1]`, `[-1,1]`, `[0,16]`, pixel, negative, full-screen, W=0.05/1/64 | 8 variants, all idle, nothing written |
| Base address encoding | raw bytes, `>>3`, destination 0 | 5 variants, all idle, nothing written |
| Destination format | `0x00000`, `0x90000` ARGB8888, `0xB0000` ABGR8888 | all idle, nothing written |
| Pitch field | 2048 (bytes), 256 (`>>3`) | both idle, nothing written |
| Clip window | full target, tight box, not written at all | all idle, nothing written |
| Primitive type | point, line, triangle, rectangle at `04h/20h` | all idle, nothing written |
| Enable mask | `HenCW|HenAW`, all 21 bits set | both idle, nothing written |
| Vertex count | 1, 2, 3, 4, 6 | only mismatches go BUSY, none write |
| VRAM scope | low 1 MiB and low 8 MiB read back through 2D | clean before and after every draw |

The last row is the important one. Even asking the engine to draw to **VRAM
offset 0** — where the raw and `>>3` encodings coincide — changed not one dword.
So the write does not land at a wrong address that was missed. There is no write.

## The inference this forces, and the assumption it breaks

Thirty trials produce the same signature: `spins=0`, status idle, nothing
written. The engine is not busy, not wedged, not slow. It processes the stream
and produces no fragments.

The assumption I had been carrying is that the DDX sequence is a working
reference for this chip. It is not, and the repo already contains the reason:

- `viaInitialize3DEngine()` is only reachable from the DDX UMS path
  (`via_ums.c:673`). Under KMS it never runs.
- The DDX 3D code was written for the UniChrome line. This machine is
  CN896/P4M900 (2007). The only manual in `docs/` is for VX800/HC3 (2008).
- The manual says HParaType `00h` has *no sub-address*, and the DDX writes
  sub-addresses `0xEC`/`0xEE` into it. One of them is wrong for this silicon.

So "byte-identical to the DDX" is not evidence of correctness here — it is
evidence that I copied a sequence which has never been demonstrated to run on
this chip. That is the honest reading of thirty identical failures.

## What is genuinely established, and usable

The 2D engine, measured end to end (`hw/via2d_limits.c`, `PASS=9 FAIL=0`):

| Limit | Value |
|---|---|
| VRAM allocatable | **192 MiB** (256 MiB refused) |
| Largest single operation | **4096 × 4096** (8192 draws nothing) |
| Pitch | free choice, not clamped to width |
| 32 bpp / 16 bpp | correct pixels |
| 8 bpp | stores the index verbatim, no colour translation |
| Peak fill rate | 3130 MiB/s at 128×128 |
| Sustained | **3.23 GiB/s**, 826 ops/s of 1024×1024 |
| Batching 1 → 8 → 64 fills per sync | 3331 → 3684 → 2608 MiB/s |

The batching row settles an optimisation before it is written: sixty-four fills
per sync is *slower* than one, so the wait is not the cost and batching is not
worth building.

The 2D engine is also hard-guarded now: `via2d_write32` refuses every address
`>= 0x400` and counts the refusal, proven on the device (250 attempted writes
into the 3D window, all refused, machine alive).

## What the next attempt should do differently

Not another register sweep. The failures are too uniform for a value to be
wrong; the shape of the interaction is wrong. The productive next step is the
one that was never taken:

**Run the DDX's own 3D path once, under UMS.** `viaUMSAccelInit()` contains
VIA's tested sequence. If it draws, the hardware works and my emitter is wrong in
a way thirty trials cannot see. If it wedges, the sequence itself is unsuitable
for this chip and no amount of register editing will fix it.

That experiment needs a reboot in the failure case. It also needs netconsole
live — which it now is (`docs/NETCONSOLE.md`, verified against a real panic), so
a failure costs one reboot and produces the last line before the access.

Everything needed is in place: the guard prevents 2D code from reaching the 3D
window, both libraries refuse to open a busy engine, and every probe writes its
name with `fsync` before a risky write.
