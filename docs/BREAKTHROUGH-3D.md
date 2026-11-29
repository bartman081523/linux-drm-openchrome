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
| Draw-Format ist falsch | Vertrag: Bit 5 BUSY nach dem Fire |
| BUSY-Engine macht Folgeschritte tödlich | 2D-Test danach → Absturz |

---

## Was der nächste Schritt verlangt

Der Draw-Fehler ist nicht durch weiteres Raten zu finden. Zwei Wege:

**A. Serielle Konsole (`/dev/ttyS0` liegt bereit).** Damit sehe ich den
Kernel-Zustand im Moment des Klemmens, statt danach zu rätseln, und kann den
Vertex-Block systematisch halbieren — halbe Wortzahl, ein Vertex, kein `fire`.

**B. Den DDX selbst benutzen.** `viaUMSAccelInit()` enthält VIA's getesteten
3D-Pfad. Wenn ich den DDX im UMS-Modus starte, führt er seine eigene
Draw-Sequenz aus. Läuft sie durch, ist die Hardware in Ordnung und nur mein
Emitter falsch; hängt sie, ist die Sequenz selbst ungeeignet. Das ist ein
einziger Versuch mit klarer Aussage — aber er braucht wieder einen Reboot im
Fehlerfall.

Ohne A ist jeder weitere Versuch ein Blindflug, der dich einen Netzschalter
kostet. Mit A kostet ein Fehlversuch nur eine Zeile im Log.
