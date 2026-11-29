# Durchbruch und Rückschlag: der 3D-Block ist jetzt erreichbar

**2026-11-29, 17:21. Vierte Abschaltung. Die entscheidende Ursache ist gefunden.**

---

## Der Durchbruch: der harte Hänger ist weg

Entfernt wurden zwei Schreibzugriffe auf `0x41c` und `0x420`. Danach lief die
**komplette** Init-Sequenz durch, und die Maschine blieb stehen:

```
[stage] stage 0: PROBE: single TRANSET write   -> ok
[stage] stage 1: clear NotTex param memory     -> ok
[stage] stage 2: clear texture param memory 0  -> ok
[stage] stage 3: clear texture param memory 1  -> ok
[stage] stage 4: automatic parameter space     -> ok
[stage] stage 5: clear 256-entry parameter RAM -> ok
[stage] stage 6: hazard table + queue block    -> ok
[stage] stage 7: opening-state defaults        -> ok
[stage] stage 8: wait for idle                 -> ok
RESULT stages-complete  RC=0
```

Das ist der Beweis, der drei Ausfälle lang fehlte. Die beiden Adressen sind
laut Handbuch:

| Adresse | 3D-Fenster-Offset | Bedeutung |
|---|---|---|
| `0x41c` | `+0x1c` | Command Head SW Flag from E3's BE — **read-only** |
| `0x420` | `+0x20` | 3D Global Register 0 (`E32CR_WBREG`) — CR↔E3 Mailbox |

Und der DDX nennt die Funktion, aus der ich sie kopiert hatte, selbst
„Leftover from VIA's code".

**Stufe 0 war der Schlüssel:** ein einziger Schreibzugriff auf `TRANSET` ohne
Datenwort. Er funktionierte — damit war bewiesen, dass der Kommandoport von
Userspace aus benutzbar ist und das Problem in der Sequenz lag, nicht im Port.
Diese eine Messung hat die Sackgasse aufgelöst.

---

## Der verbleibende Fehler: der Draw verklemmt den Vertex-Prozessor

`via3d_test --allow-engine-init` lief bis zum Zeichnen, dann:

```
--- engine state after ---
0x800 status = 0x0f000021 (3D engine BUSY)
```

`0x0f000021` = Bit 0 (3D Engine) + **Bit 5 (Vertex Processor)** auf „Busy".
Vorher war der Wert `0x0f000000` (alles idle). Mein Vertex-Block ist also
formal falsch: die Engine hat Daten angenommen und wartet auf mehr.

Der Init-Teil ist damit **bewiesen gut**, der Draw-Teil **bewiesen falsch**.

---

## Die vierte Abschaltung — und diesmal lag es an mir

Nach dem Draw war die Maschine noch **am Leben**:
`uptime 17:20:01 up 4 min`, SSH antwortete, `lightdm` ließ sich starten.

Dann tat ich zwei Dinge, die ich nicht hätte tun dürfen:

1. `systemctl start lightdm` — X übernahm wieder ein Gerät, dessen 3D-Engine in
   BUSY stand.
2. Den 2D-Test `t2d` laufen lassen — auf demselben Gerät.

Danach war die Maschine weg.

**Der Fehler:** Eine 3D-Engine im BUSY-Zustand ist kein harmloser Zustand. Sie
hält den Kommandoregulator; jeder weitere Zugriff auf das Gerät — auch ein
reiner 2D-Fill oder eine GEM-Allokation — kann an ihr hängen bleiben. Ich habe
das Gerät weiterbenutzt, statt es in Ruhe zu lassen.

Ab jetzt gilt, und das steht auch im Code:

> Ein Gerät, dessen 3D-Engine BUSY meldet, wird nicht mehr angefasst.
> Einzige saubere Wiederherstellung ist ein Neustart.

Das ist genau die Regel, die ich beim Modul-Tausch schon einmal gelernt und
dann auf Registerzugriffe nicht übertragen hatte.

---

## Was jetzt gesichert ist

| Erkenntnis | Beleg |
|---|---|
| `0x41c`/`0x420` waren die Ursache der harten Hänger | komplette Sequenz läuft, Maschine lebt |
| Kommandoport `TRANSET` ist von Userspace nutzbar | Stufe 0, ein Schreibzugriff, kein Hänger |
| Init-Sequenz ist vollständig und korrekt | Stufen 1–8 einzeln und zusammen, je RC=0 |
| 3D-Fenster liegt bei `0x400`, nicht `0x800` | BAR-Scan: `0x400` 4/16 non-zero, `0x800` 0/16 |
| ~~Draw-Format ist falsch~~ **widerlegt** | `via3d_quad_verify`: 22/22 Wörter identisch mit `via3DEmitQuad` |
| BUSY-Engine macht Folgeschritte tödlich | 2D-Test danach → Absturz |

---

## Korrektur: das Draw-Format ist NICHT die Ursache

Die Zeile „Draw-Format ist falsch" stand hier, weil nach dem Fire Bit 5 (Vertex
Prozessor) BUSY blieb. Der Schluss war voreilig — ich hatte den Vertex-Block nie
Wort für Wort mit dem DDX verglichen, sondern nur gezählt.

`hw/via3d_quad_verify.c` tut das jetzt, offline und ohne Gerätekontakt, gegen die
aus `via_3d.c:via3DEmitQuad()` transkribierte Sollfolge:

```
recorded 88 words for one rect, rc=0, overflow=0

PASS solid_rect returns OK                        rc=0, overflow=0
PASS CmdVdata header present                      present
PASS vertex block length                          22 words (DDX: 22)
PASS every word matches the DDX                   0 of 22 differ, identical to via3DEmitQuad
PASS vertex data reaches the port unmasked        0 vertex words lost their high byte
PASS two identical fire words                     w[20]=0xee120300 w[21]=0xee120300
PASS block is not over-fired                      0 extra fire words after the block

TOTAL PASS=7 FAIL=0
```

Der Block, den die Hardware empfängt:

```
[ 0] SubA 0xEC  value 0x006800   (acmd: 0x6800)
[ 1] SubA 0xEE  value 0x020000   (2 << 16)
[ 2] vertex 0: (64, 48) w=0.05  bits 0x42800000 0x42400000 0x3d4ccccd
[ 5] vertex 1: (264, 48)        bits 0x43840000 0x42400000 0x3d4ccccd
[ 8] vertex 2: (64, 144)        bits 0x42800000 0x43100000 0x3d4ccccd
[11] vertex 3: (64, 144)        bits 0x42800000 0x43100000 0x3d4ccccd
[14] vertex 4: (264, 48)        bits 0x43840000 0x42400000 0x3d4ccccd
[17] vertex 5: (264, 144)       bits 0x43840000 0x43100000 0x3d4ccccd
[20] SubA 0xEE  value 0x120300   (fire)
[21] SubA 0xEE  value 0x120300   (fire again)
```

Zwei Fehler, die dabei tatsächlich behoben wurden: der Block hatte vorher drei
Vertices und **ein** Fire-Wort — halbes Quad, halbes Feuer. Beides ist jetzt
richtig, und der Test hält es fest, damit es nicht zurückkommt.

Was daraus folgt: der verbleibende `rc=-4` kommt **nicht** aus dem Vertex-Block.
Er muss aus dem Zustand davor kommen. Und dafür gibt es keine Vorlage:

> Der DDX hat **keinen** untexturierten 3D-Pfad. `viaExaSolid_H2()` fährt die
> 2D-Engine, und jeder 3D-Aufruf im DDX (`via_exa.c:745`, `via_exa_h2.c:442/493`,
> `via_exa_h6.c:455`) setzt `numTextures >= 1`. Eine texturlose 3D-Sequenz ist
> auf diesem Chip also nicht belegt, nur erschlossen.

Der nächste sinnvolle Versuch ist deshalb nicht „Vertex-Block nochmal ändern",
sondern den DDX-eigenen Pfad fahren: eine **texturierte** 1×1-Blende durch
`via3DEmitQuad` — die Sequenz, die nachweislich schon einmal gelaufen ist.

---

## Was der nächste Schritt verlangt

**Der Kanal steht jetzt.** `docs/NETCONSOLE.md`: Kernel-Konsole über UDP,
verifiziert gegen einen echten Panic (33 Zeilen, kompletter Call Trace, über
Netz übertragen bei totem Scheduler). Damit kostet ein Fehlversuch kein
Rätselraten mehr.

> [!IMPORTANT]
> Netconsole liefert die Zeilen **vor** dem Zugriff. Es liefert nicht die Zeile
> im Zugriff: ein `readl()` auf einem toten Bus hält die CPU an, bevor `printk`
> überhaupt läuft. Deshalb schreibt `hw/via3d_stage_test.c` jeden Stufennamen
> mit `fsync` **vor** den riskanten Zugriff. Die letzte Zeile im Log ist dann
> die Antwort.

**B. Den DDX selbst benutzen.** `viaUMSAccelInit()` enthält VIA's getesteten
3D-Pfad. Läuft er durch, ist die Hardware in Ordnung und nur mein Emitter
falsch; hängt er, ist die Sequenz selbst ungeeignet. Das ist ein einziger
Versuch mit klarer Aussage — und mit stehender Netconsole kostet ein
Fehlversuch nur einen Reboot.

