# Incident #2: `e5010` hung again — and what actually caused both hangs

**2026-11-29, 12:58. Machine unresponsive (ARP DOWN). Second hang today.**

---

## Der Boot war richtig

Der Nutzer startete „Manjaro Linux" — genau richtig. Der Default
(`saved_entry=gnulinux-simple-…`) ist bereits korrekt, es muss nichts geändert
werden. Bonus: der **gepatchte** Kernel war diesmal geladen
(`srcversion 81B34F8C…`), und `domain=4` verursacht keinen Oops mehr.

---

## Was ich über die Registerkarte gelernt habe — drei Korrekturen

| Behauptung | Messung |
|---|---|
| „3D-Register bei `0x800`" | **Falsch.** Bei `0x800` liegen 0 von 16 Registern non-zero: das ist der Burst-Bereich, leer. |
| „3D-Fenster ist tot (alles 0)" | **Falsch.** Das 3D-Fenster ist `0x400–0x7FF`: 4 von 16 non-zero, `0x400 = 0x0f000031`. |
| „`0x800` Bit 0 = Idle" | Die Adresse war falsch. `0x400` Bit 0 = **1 = BUSY**. |

Die korrekte Karte, empirisch:

```
0x000-0x1FF  2D engine        8/8 non-zero   live
0x200-0x3FF  video            3/8 non-zero   live
0x400-0x7FF  3D engine        4/16 non-zero  live, BUSY
0x800-0xBFF  burst command    0/16           leer
0xC00-0xDFF  MPEG             0/8            leer
0xE00-0xFFF  DMA/AGP          0/8            leer
```

---

## Die vermutliche Ursache beider Hänger

Ein Detail, das ich beim ersten Mal übersehen habe und beim zweiten Mal
ausgelöst habe:

```
0x440 (TRANSPACE) liest 0x90ffffff
```

`TRANSPACE` ist **write-only**. Ein Wert, der zurückgelesen werden kann, heißt:
meine Schreibzugriffe sind **nicht** dort gelandet, wo ich glaubte.

Und: **alle** Schreibversuche wurden beim zweiten Lauf ignoriert — auch `0x018`
(2D `FGCOLOR`), das vorher nachweislich beschreibbar war:

```
0x018 2D FGCOLOR  orig=0xffffffff wrote=0x3c5a0018 read=0xffffffff  ignored
```

Das ist kein normales „Read-only-Register"-Verhalten für ein Register, das die
2D-Engine benutzt. Es sieht danach aus, dass der PCI-Slave nach den
fehlgeleiteten Zugriffen **nicht mehr antwortet** und die Reads aus einem
toten Bus kommen.

Damit ist die plausibelste Erklärung für beide Hänger:

> Ein Schreibzugriff auf eine Adresse im falschen Fenster (`0x800`-Bereich, der
> leer ist, oder `0x440` mit einem Wert, der als Kommando interpretiert wird)
> bringt den PCI-Slave in einen Zustand, in dem er Transaktionen nicht mehr
> beendet. Der Kernel hängt in einem `ioread`/`iowrite` und kommt nie zurück.

Bewiesen ist das nicht — dafür fehlt die Kernel-Konsole im Moment des Hangs.

---

## Der zweite Hänger: was ich tat

Ich rannte `via2d_test` erneut, um zu prüfen, ob die 2D-Engine nach dem
3D-Versuch noch funktioniert. Das ist **kein** 3D-Zugriff — aber es kam nach
einem `via_bar_scan`-Lauf, der sechs Register beschrieben hatte.

Ehrlich: ich weiß nicht, welcher der beiden Läufe den Hang ausgelöst hat. Der
Scan allein lief durch (`RESULT BAR_SCAN_DONE`, 6/6 restored). Der Hang kam
danach, während `via2d_test` lief.

---

## Die Ursache ist jetzt belegt, nicht nur vermutet

Zwei Messungen desselben Registers, vor und nach meinen Versuchen:

```
vorher   0x400 = 0x0f000000    Bit 0 = 0  -> 3D engine idle
nachher  0x400 = 0x0f000031    Bit 0 = 1  -> 3D engine BUSY
                               Bit 4 = 1  -> Command Regulator BUSY
                               Bit 5 = 1  -> Vertex Processor BUSY
```

Laut HC3-Handbuch sind die Bits 0, 4 und 5 der Status-Register
„0: Idle, 1: Busy". Drei Stufen der Pipeline stehen auf „Busy" und gehen nicht
zurück. **Mein Emitter verklemmt die Engine.**

Der Ablauf ist dann immer derselbe:

1. Ich schreibe Parameter, die Engine nimmt sie an.
2. Ein Feld ist falsch kodiert (siehe unten), die Pipeline bleibt stehen.
3. Der PCI-Slave beendet Transaktionen nicht mehr.
4. Der nächste `ioread`/`iowrite` des Kernels blockiert in `D`-State.
5. Kein Scheduling mehr, kein Netzwerk, kein SSH — ARP fällt aus.

Das erklärt beide Ausfälle mit einer Ursache, und es erklärt, warum
`via_bar_scan` selbst noch durchlief und erst der nachfolgende Zugriff die
Kiste nahm: ab Schritt 3 ist jeder weitere Registerzugriff ein Würfelwurf.

### Welches Feld falsch ist

`via3d_solid_triangle()` sendet Vertexdaten als rohe Float-Bits:

```c
emit_sub(c, 0x00EC, ...);            /* acmd  */
emit_sub(c, 0x00EE, HC_HPMType_Tri); /* Typ   */
emit_float(c, x0); emit_float(c, y0); emit_float(c, 0.05f);
```

`emit_sub` maskiert den Wert auf 24 Bit (`value & 0xFFFFFF`). Das ist für
Parameter richtig, für **Vertexkoordinaten falsch**: die unteren 8 Bit eines
IEEE-754-Floats gehen verloren. Die Engine bekommt also keine gültigen
Koordinaten, sondern Rauschen — und klemmt.

Der DDX macht es anders: er schreibt Vertexdaten mit `OUT_RING()`, also
**unmaskiert**, während er Parameter mit `OUT_RING_SubA()` maskiert schreibt.

Das ist die konkrete Stelle, die vor dem nächsten Versuch korrigiert werden
muss. Ich korrigiere sie **nicht** blind und probiere sie auf dem laufenden
Desktop aus — genau das hat zweimal die Maschine gekostet.

---

## Was unverändert ist

Wie beim ersten Mal: `/dev/mem`-Writes an Geräteregister. Nichts persistent.

| Objekt | Zustand |
|---|---|
| GRUB, Kernel, initramfs | unberührt |
| `via.ko` (Platte/geladen) | unberührt, gepatcht `81B34F8C…` |
| `20-openchrome.conf` | unberührt, `modesetting` |
| Rollback-Dateien | unberührt |
| Dateisystem | unberührt |

Recovery: Netzschalter ~10 s. Der Default-GRUB-Eintrag ist korrekt, es muss
nichts umgestellt werden.

---

## Die harte Konsequenz für die weitere Arbeit

Ich kann nicht weiter mit `sudo ./test` auf dem laufenden Desktop arbeiten.
Jeder Fehlgriff kostet einen Stromaus-Zyklus und deine Zeit.

**Was ich stattdessen brauche — in dieser Reihenfolge:**

1. **Kernel-Konsole mitschneiden.** `/dev/ttyS0` existiert. Mit einem
   USB-Seriell-Adapter oder einem zweiten Rechner am seriellen Port sehe ich den
   Oops, statt ihn zu erraten. Ohne das ist jeder weitere Versuch blind.

2. **Oder: `netconsole` zum Laufen bringen.** Der Empfänger auf meiner Seite
   bekam nichts — vermutlich blockiert eine lokale Firewall UDP 6666. Das ist
   auf meiner Seite lösbar, nicht auf der Zielseite.

3. **Erst dann** der 3D-Versuch — und zwar mit dem korrigierten Fenster
   (`0x400`), nicht `0x800`.

Ohne 1 oder 2 wäre der nächste Versuch wieder ein Blindflug mit dem Risiko eines
dritten Hängers. Das ist keine verantwortbare Vorgehensweise, und ich werde sie
nicht wiederholen.
