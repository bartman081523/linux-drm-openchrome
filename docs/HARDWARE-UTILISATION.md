# Hardware-Auslastung auf e5010 — was gemessen wurde

Stand 2026-11-29. Alle Zahlen vom Gerät, nicht geschätzt.

## CPU: der einzige echte Hebel war SIMD

Die CPU war bereits gesättigt, bevor optimiert wurde:

```
total  busy  99.5%     cpu0  99.8%     cpu1  99.2%
mb_soft  172% von 200%     Xorg 5.7%     Rest < 2%
```

Ein dritter Thread bringt nichts (gemessen, nicht reproduzierbar: +23 % aus
einem 6-Frame-Sample, 3.14/3.07 vs 3.13/2.61 fps über 16-Frame-Läufe). Bei
zwei Kernen und 99,5 % Auslastung gibt es keinen freien Kern — der einzige
Hebel ist **weniger Arbeit pro Pixel**.

Der Renderer rechnete skalar, obwohl der Core2 T7500 **vier SSE-Lanes** pro
Instruktion hat. Drei davon lagen brach.

### Der Distanz-Estimator, isoliert gemessen

| Variante | ns/Punkt | Speedup |
|---|---|---|
| skalar (vorher) | 112,29 | 1,00× |
| SSE 4-wide | 52,23 | **2,15×** |

Gleichheit gegen eine Skalar-Referenz, die **ohne** fast-math übersetzt wurde
(sonst vergleicht man gegen eine Baseline, die sich selbst mitbewegt — genau
dieser Fehler steckte in meinem ersten Versuch):

```
<= 1e-7 : 58,31%     <= 1e-6 : 99,03%     <= 1e-4 : 99,99%
ein einzelner Punkt von 64000 erreichte 4e-2
```

Der Ausreißer ist eine Lane, die an der `r2 > 16`-Schwelle eine Iteration mehr
oder weniger macht — kein anderes Feld. Die March-Schwelle ist
`max(1,2e-4, pxCone·t·0,45)`, also ~3e-3; ein relativer Fehler von 1e-5 auf
einer Distanz von 0,05 ist absolut 5e-7, rund **600× unter der Schwelle**, an
der der Marcher etwas merken könnte.

### Im Renderer, auf dem Gerät

| Auflösung | skalar | SSE 4-wide | Speedup |
|---|---|---|---|
| 384×240 | 3,28 / 3,24 fps | 6,69 / 6,68 fps | **2,04×** |
| 900×560 | 0,48 fps | 1,07 fps | **2,23×** |

### Was das für das Bild bedeutet

Live-Pfad, gleiche Kamera, gleiche Einstellungen:

```
Pixel            163840
unterschiedlich     164  (0,100%)
mean |delta|     0,00118 / 255
max  |delta|          25
```

99,9 % identisch. Die 164 Pixel sind die Grenzfälle aus der Verteilung oben.

Die interne Auflösung steigt bei gleicher Framezeit von **346×216 auf 598×372**
(dynScale 0,386 → 0,666) — 73 % mehr Kantenlänge, also sichtbar schärfer.

### Wo SIMD absichtlich NICHT greift

- **`refine=true`** (HQ-/Still-Pfad): der skalare Marcher halbiert den
  Trefferpunkt dreimal nach. Der vektorisierte Pfad tut das nicht. Mit SIMD
  dort ergab der Vergleich **42,8 % abweichende Pixel** (mean 3,4/255) — kein
  Rundungsfehler, ein anderer Oberflächenpunkt. Statt die Bisektion zu
  duplizieren, wird SIMD auf verfeinerten Pässen einfach nicht benutzt.
- **`sampleIdx > 0`** (Supersampling): dort ist das Sub-Pixel-Jitter der ganze
  Sinn des Passes. Der vektorielle Pfad marschiert Pixelmitten und würde den
  Jitter-Fix stillschweigend aushebeln.
- **exp 2/3**: die gehen durch den Double-Spiegel (`deExp2`/`deExp3`).
  Vektorisieren hieße, diese Referenz neu zu verifizieren.

## CPU: was NICHT hilft (alles gemessen)

| Hebel | Ergebnis |
|---|---|
| 3 Threads statt 2 | nicht reproduzierbar, siehe oben |
| March-Schritte 32/64/128 | 1,41/1,37/1,37 fps — Strahlen terminieren früh |
| DE-Iterationen 5 vs 10 | 2,973 vs 2,960 fps **und bit-identische Bilder** (0 von 163840 Pixeln) |
| `schedutil` → `performance` | 2,85 vs 2,96 fps, innerhalb der ±5 % Streuung |
| `present()` optimieren | 41–49 ms von 300–500 ms (10 %), Tonemap läuft schon über LUT |

## GPU: ehrlich — kein Rechenhebel

Die GPU (VIA Chrome9 HC, CN896) kann **nicht** rechnen:

- **3D-Block**: dokumentiertes Negativergebnis, 30 Versuche, alle IDLE,
  0 Dwords geschrieben. Siehe `docs/3D-NEGATIVE-RESULT.md`.
- **2D-Block**: kann füllen/kopieren, 14,83× schneller als CPU bei großen
  Operationen. Aber: kein Skalieren, keine Rotation, kein Alpha-Blend,
  kein Diagonallinien-Zug. Für einen Raymarcher unbrauchbar.
- **GL**: GLEW fehlt, GL löst auf llvmpipe auf, der Shader-Compiler des
  Treibers existiert nicht (`openchrome_create_shader_state()` kopiert nur die
  Struktur, `openchrome_draw_vbo()` ist leer, `PIPE_CAP_GLSL_FEATURE_LEVEL` 120).

Die GPU macht auf diesem Gerät genau das, was sie soll: die fertigen Pixel
über XShm auf den Bildschirm bringen. Das sind 10 % der Framezeit und läuft
bereits über die Hardware.

## Reproduzieren

```sh
make                        # mb_soft, SIMD ist Standard
./mb_soft --bench 20 --no-audio             # SIMD
./mb_soft --bench 20 --no-audio --no-simd   # skalar, zum Vergleich
./mb_soft --bench 8 --bench-still out.ppm   # Live-Pfad als Bild
```

`--bench-still` ist getrennt von `--render-still`, weil letzteres den
HQ-Pfad mit `refine=true` rendert — und dort greift SIMD bewusst nicht.
