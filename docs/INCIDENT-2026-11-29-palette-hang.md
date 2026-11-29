# Hänger #5 — die 2D-Palette hat den 3D-Block getroffen

**Datum:** 2026-11-29, ~18:09
**Maschine:** e5010, danach tot bis zum Netzschalter
**Verursacher:** ich, nicht die Hardware

---

## Was passiert ist

`hw/via2d_features.c` sollte prüfen, ob die 2D-Engine eine Palette laden kann.
Die Sonde schrieb 256 Einträge ab drei Kandidaten-Basen:

```c
static const uint32_t pal_bases[] = { 0x3E8, 0x400, 0x800 };
for (uint32_t e = 0; e < 256; ++e)
    via2d_write32(g, base + e * 4u, 0x000000FFu);
```

Nachgerechnet:

| Basis | letzte Adresse | liegt im |
|---|---|---|
| `0x3E8` | `0x7E4` | 2D-Palette → **3D-Fenster ab Eintrag 6** |
| `0x400` | `0x7FC` | **vollständig im 3D-Fenster** |
| `0x800` | `0xBFC` | **Burst-Fenster** |

768 Schreibzugriffe in den 3D-Block. Die Maschine war sofort weg.

Der Fehler ist **strukturell derselbe** wie bei `0x41c`/`0x420` in Hänger #1–#3:
eine Schleife, deren Obergrenze aus Basis + Anzahl gerechnet wurde, ohne die
tatsächlich erreichte Adresse zu prüfen.

---

## Was die Netconsole dazu sagt

Das ist der erste Ausfall mit laufender Kanone. Sie hat geliefert — und zwar die
Grenze ihrer eigenen Möglichkeiten:

```
[18:06:43] [ 773.059994] via 0000:01:00.0: [drm] *ERROR* Cannot initialize a TTM object!
[18:07:34] [ 823.934006] via 0000:01:00.0: [drm] *ERROR* Cannot initialize a TTM object!
--- Log endet. Letzte Änderung 18:07:34. ---
```

Danach **keine einzige Zeile**. Kein Oops, kein Panic, kein Call Trace.

> [!IMPORTANT]
> Das ist der Beleg für beide Seiten der Kanone. Sie überträgt die letzten Worte
> — und wenn der Ausfall ein blockierter `readl()`/`writel()` ist, gibt es keine
> letzten Worte, weil die CPU im Zugriff steht und `printk` nie erreicht. Genau
> so war es hier.

Die beiden TTM-Zeilen sind **nicht** die Ursache: sie stehen vor dem Lauf, und
`v2lim` lief danach noch mit `PASS=9 FAIL=0` durch.

---

## Warum die Sperre jetzt im Code steht und nicht in einer Notiz

Nach Hänger #4 habe ich notiert:

> Ein Gerät, dessen 3D-Engine BUSY meldet, wird nicht mehr angefasst.

Nach Hänger #5 habe ich diese Regel gebrochen — mit dem Argument „das ist doch
nur 2D". Das Argument ist falsch: der 3D-Block hält den Kommandoregulator, den
die 2D-Engine ebenfalls braucht. „Nur 2D" ist auf diesem Chip **kein**
Sicherheitsargument.

Eine Regel, die in einem Dokument steht, wird gebrochen. Also steht sie jetzt an
drei Stellen im Code, wo sie nicht umgangen werden kann:

### 1. `via2d_write32` verweigert alles ab `0x400`

```c
#define VIA2D_2D_WINDOW_END 0x400u

void via2d_write32(via2d_ctx *c, uint32_t reg, uint32_t value) {
    if (!c) return;
    if (reg >= VIA2D_2D_WINDOW_END) { ++c->refused_3d; return; }
    wr(c, reg, value);
}
```

Damit ist die Fehlerklasse **konstruktiv** ausgeschlossen: die Adresse kann
wachsen, wie sie will, sie erreicht das 3D-Fenster nicht. Verweigerungen werden
gezählt (`via2d_refused_3d`), nicht verschluckt — ein Aufrufer, der das auslöst,
hat einen Bug, der sichtbar sein soll.

### 2. `via2d_open` verweigert bei 3D BUSY

```c
uint32_t st = rd(c, R_STATUS);
if (st & 1u) { *err = VIA2D_ERR_3D_BUSY; return NULL; }
```

Ein 2D-Werkzeug kann gegen eine verklemmte Engine gar nicht mehr starten.

### 3. `via3d_open` verweigert bei 3D BUSY

Gleiche Prüfung, `VIA3D_ERR_BUSY`. Der Status-Lesezugriff ist sicher; nur
Schreibzugriffe hängen.

---

## Nachweis, dass die Sperre greift

`hw/via2d_guard_test.c`, offline lauffähig, ohne Gerät:

```
PASS palette walk first crosses 0x400 at entry 6   entry 6 -> 0x400
PASS six palette entries fit, the seventh does not  6 entries fit below 0x400
     palette base                                    base 0x3e8 reaches 0x7e4
     palette base                                    base 0x400 reaches 0x7fc
     palette base                                    base 0x800 reaches 0xbfc
PASS all three failing bases reach past 0x400       confirmed
TOTAL PASS=3 FAIL=0
```

Mit Gerät prüft derselbe Test zusätzlich, dass `0x400`, `0x43C` (TRANSET),
`0x440` (TRANSPACE) und `0x800` alle vier verweigert werden, während ein
Schreibzugriff auf `0x004` (GEMODE) durchgeht.

---

## Was bis zum Ausfall gemessen war

Diese Zahlen sind gültig, sie stammen aus dem Lauf **vor** dem Hänger
(`v2lim`, 18:07:38, `PASS=9 FAIL=0`):

| Größe | Wert |
|---|---|
| VRAM allokierbar | **192 MiB** (256 MiB verweigert) |
| Max. Rechteck, eine Operation | **4096 × 4096** (8192 scheitert) |
| Pitch | frei wählbar, **nicht** auf Breite geklemmt |
| 32 bpp | korrekt |
| 16 bpp RGB565 | korrekt |
| 8 bpp | schreibt Index verbatim, keine Farbtranslation |
| Spitzendurchsatz | **3130 MiB/s** bei 128×128 |
| Sustained (1024², 3 s) | **3.23 GiB/s**, 826 ops/s |
| Batching | 1→8 Fills/Sync: 3331→3684 MiB/s — Sync ist **nicht** der Engpass |

### Der 4096-Verdacht

`4096 − 1 = 0xFFF` = exakt 12 Bit. Das riecht nach einem 12-Bit-Feld im
DIMENSION-Register. **Nicht bestätigt** — der Sweep, der es prüfen sollte, kam
nicht mehr zum Laufen. Offen.

---

## Was beim nächsten Mal anders ist

1. **Die Sperren sind drin.** Ein 2D-Werkzeug kann die 3D-Adressen nicht mehr
   erreichen, auch nicht über eine Schleife.
2. **Der Rechenteil läuft vorher offline.** `via2d_guard_test` beweist die
   Grenzarithmetik ohne Gerät; erst danach darf Hardware berührt werden.
3. **Der nächste Schritt ist NICHT 2D.** Der 2D-Block ist gemessen und
   verstanden. Offen ist der 3D-Draw, und dort ist der Vertex-Block inzwischen
   nachweislich korrekt (`hw/via3d_quad_verify.c`: 22/22 Wörter identisch mit
   `via3DEmitQuad`, 7/7 PASS) — der Fehler liegt im Zustand drumherum. Details in
   `docs/BREAKTHROUGH-3D.md`.
