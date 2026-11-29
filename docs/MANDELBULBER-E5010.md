# Mandelbulber on e5010 — what the hardware actually costs

## Total gain, one A/B against the pre-SIMD source

Both sources compiled on the target with identical flags, alternating rounds:

| | baseline (pre-SIMD) | current | gain |
|---|---|---|---|
| 384×240, 16 frames | 1.28 fps (all: 1.31, 1.29, 1.30, 1.28) | 2.79 fps (all: 3.25, 3.32, 2.79, 3.07) | **2.18×** |
| 900×560, 2 frames | 0.18 fps (all: 0.18, 0.18, 0.20) | 0.51 fps (all: 0.52, 0.51, 0.55) | **2.83×** |

Two independent causes, each measured separately before being combined:

| change | measured alone | why it is not a quality trade |
|---|---|---|
| 4-wide SSE march | 2.15× (kernel ns/point) | 99.03 % of samples agree to ≤1e-6 with a no-fast-math scalar baseline; full-frame delta 164/163840 px, mean 0.001/255 |
| 6 → 4 normal samples | +12 % (384×240), +43 % (900×560) | byte-identical images: the two duplicated calls were the same deterministic function at the same point |

The renderer also stopped wasting resolution: internal render size at the 900×560
window went from 346×216 to 598×372 at the same frame budget.


Measured on the target machine, not estimated. Every number below came from a
run on the device; the ones that turned out wrong are kept and corrected rather
than deleted, because a number that was wrong once is the cheapest warning
available.

Target: Intel Core2 Duo T7500 @ 2.20 GHz, **2 cores**, 2641 MiB RAM, no AVX,
no FMA — `-march=native` resolves to `core2` there and to `znver3` on the build
host, so **the binary must be built on the device**. A host build dies on its
first AVX instruction.

## Rendering

| resolution | fps (2 threads) |
|---|---|
| 384×240 | 3.1 |
| 512×320 | 1.3 |
| 640×400 | 0.9 |
| 768×480 | 0.5 |
| 900×560 | 0.4 |
| 1280×800 | 0.17 |

The live pass renders at a reduced internal resolution and upscales; the window
is the full size. `dynScale` converges in about 5 s and then holds — it does not
oscillate (2 direction changes in 84 s of telemetry).

## The machine's real clock is 1696 MHz, not 2194

This is the single largest performance fact on this device, and it took three
wrong explanations to find it.

Under sustained full load (185 % CPU, 2 cores), the frequency does this:

```
    t     MHz    temp C
   0.0    2194     90
   0.8    1197     92   <- drops
   2.9    2194     70   <- returns
   5.0    1197     91   <- drops again
   7.1    2194     70
   9.1    1197     92
```

Measured with `/sys` sampled at 200 ms, 48 samples:

| | |
|---|---|
| drops to 1197 MHz at | **91 °C** (3 of 3) |
| returns to 2194 MHz at | **71 °C** (2 of 2) |
| cycle period | **4.2 s** |
| share of time throttled | **50 %** |
| **effective clock** | **1696 MHz** |

1197 MHz is 6 × 200 MHz = exactly `scaling_min_freq`. `cooling_device*/cur_state`
stays 0 throughout, so this is **not** the kernel thermal framework and no
`thermal_zone` policy controls it. `governor=performance`, written and read back,
does not prevent it either. The trip points live below the kernel — EC/BIOS.

### Three explanations I had to discard

1. **"Thermal throttling."** First reading, and wrong in the way that matters:
   the throttle samples I looked at showed the *cooling* half of the cycle
   (71 °C at 1197 MHz), so it appeared to throttle while cool and run free at
   89 °C. The cycle has a direction; a single sample cannot see it.
2. **"The temperature readings are trustworthy."** They were not. The shell probe
   used `grep -oE '\+[0-9.]+'` on `Core 0: +87.0 C (crit = +100.0 C)`, which
   returns **two** matches — the reading and the critical limit. Half of the
   printed temperatures were the alarm threshold.
3. **"`schedutil` drops to the floor between frames."** Plausible: 1197 MHz is
   the floor, and the render threads do block. Refuted by writing
   `performance` to every core, reading it back, and watching the swing continue
   unchanged.

### Why this matters for every number above

A/B comparisons taken under the same conditions are still valid — that is how
the SIMD and normal figures were obtained, alternating arms within seconds.
Absolute framerates are only reproducible to roughly ±40 % because the machine
spends half its time at 54 % clock and the phase is arbitrary. Any single
measurement on this box should be treated as one draw from that distribution,
not as the machine's capability.

The only honest summary of the hardware: **two cores at 2194 MHz peak, ~1696 MHz
sustained.** Anything above that is a burst.



## What does NOT help (all measured, all negative)

| knob | result |
|---|---|
| 3 threads instead of 2 | +23 % on a 6-frame sample, **did not reproduce**: 3.14/3.07 vs 3.13/2.61 fps over 16-frame runs. Sampling noise. |
| march steps 32 / 64 / 128 | 1.41 / 1.37 / 1.37 fps. Rays terminate early; the cap is not the cost. |
| DE iterations 5 vs 10 | 2.973 vs 2.960 fps (−0.4 %) **and bit-identical images** — 0 of 163840 pixels differ. The `r² > 144` escape fires long before the cap. The knob is inert. |
| `schedutil` → `performance` governor | 2.85 vs 2.96 fps, inside the ±5 % run-to-run spread. The 1196 MHz readings that suggested otherwise were idle samples taken *between* runs. |
| optimising `present()` | 41–49 ms of a 300–500 ms frame (10 %). The tonemap already runs through a 4096-entry LUT instead of a `pow()` per channel. Nothing to win. |

## What did help

`-funsafe-math-optimizations -fno-signed-zeros -fno-trapping-math`:

- **+5 %** live (3.25/3.31 vs 3.14/3.09 fps, alternating runs), **+7.5 %** on a
  512×320 spp-4 still (4.84 s vs 5.23 s).
- Image cost: 137 of 163840 pixels differ (0.08 %), mean |delta| 0.0026/255,
  max 19/255 on a single pixel.
- Sound cost: none. `synth_probe` output identical to four decimals on every
  band — peak 0.7211, rms 0.1399, kickMax 0.8200, bass 0.126..0.629.
- Safe *here* because neither `mb_soft.cpp` nor `math3d.hpp` contains a single
  `isnan`/`isfinite`/`isinf` test, so nothing depends on the NaN and signed-zero
  semantics the flag relaxes. Deliberately **not** applied to the shader build,
  which is unverified on this machine anyway.

## Audio

The Aztec synth (`synth.hpp`, pure C++/STL, no GL) runs in its own thread and
drives the tonemap:

```
exposure = 1 + 0.15·t(rms)  + 0.05·t(bass)
flash    = 0.10·kick        + 0.05·t(high)
```

with the windows calibrated against measured ranges, not assumed ones
(rms 0.030..0.125, bass 0.32..0.63, high 0.008..0.048).

Verified on the device, from the sink monitor — i.e. the samples the mixer
actually produced, not the stream state:

| | value |
|---|---|
| peak | 0.691 |
| rms | 0.138 |
| non-silent | 99.2 % |
| spectrum | 73 % below 500 Hz, 14.5 % above 2 kHz (percussive, not a drone) |

Telemetry, 138 rows over 80 s: `exposure` reproduces the documented curve to
**|err| ≤ 1.2e-4**, 0 of 138 rows mixed two instants, `kick` reaches **1.000**.

## Defects found and fixed

1. **Kick capped at 0.82.** `renderBlock()` already ran the FFT; the audio
   thread then pushed the same samples in again and called `updateFFT()` a
   second time, so the bass delta fed to `kick` was always zero and kick could
   only decay by its 0.82 factor. Measured: 1.0000 clean vs 0.8200 broken at the
   block rate; the live log showed 0.2181. Now held as a peak per telemetry row
   and reaches 1.000.
2. **Two bands were dead.** `bass` and `high` were read every frame into atomics
   and never used. Wired into the curve above.
3. **The scaler could only shrink.** Thresholds were >260 ms shrink / <150 ms
   grow around a target this machine cannot reach — at 900×560 a frame costs
   ~2000 ms, so the grow branch was dead code and the image sat at the 0.26
   floor. Now a ±band around a reachable 420 ms budget.
4. **Sink volume was 24 % / −37 dB** while Master and Speaker read 100 %. That
   was the real reason the sound was quiet, not the mixer settings everyone had
   been checking. Set to 100 % and persisted with `alsactl store`.

## Retracted claims

- "3 threads are faster" — did not reproduce, see the table above.
- "`kick`/`exposure` correlate at 0.67 because of material covariance" — it was
  read skew between two atomic loads. Corrected value 0.09.
- "`iters` is a quality/cost trade-off" — the images are bit-identical.
- "`schedutil` is costing frame time" — idle samples, not the governor.
- "`bass` and `kick` are independent bands" — `kick` is the derivative of
  `bass` by construction: `kick = max(kick·0.82, (bass − prevBass)·3.4)`.

## Build

```sh
make            # mb_soft only; needs libX11, libXext, libpulse-simple
make check-deps # says whether mb_exp1 (GLSL) can work here
```

`mb_exp1` needs GLEW, which is **not installed** on e5010, and GL resolves to
llvmpipe (LLVM 22.1.5). The shader path cannot run on this machine; `mb_soft` is
the only renderer that works here.

## Verification

```sh
python3 tools/analyse_audio_telemetry.py /tmp/audio.log   # RESULT audio-drives-picture
python3 tools/check_row_consistency.py   /tmp/audio.log   # RESULT all-rows-consistent
./mb_soft --exp 1 --width 512 --height 320 --spp 4 --render-still out.ppm
```
