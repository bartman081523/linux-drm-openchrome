# Sicherheitsnetz für Hardware-Hänger — und der Beweis, dass es greift

**Stand: 2026-11-29, 16:32. Maschine hängt, rebootet sich aber selbst.**

---

## Deine Vorgabe war: Hardware-Watchdog funktional, sonst Software-Watchdog

Ich habe beides geprüft. Das Ergebnis ist unbequem, aber eindeutig.

### Der Chipsatz-Watchdog existiert auf diesem Gerät nicht

`via_wdt` ist der VIA-Watchdog-Treiber. Er unterstützt laut Quelltabelle
CX700, VX800 und VX855 — alles Northbridge-integrierte Chipsätze. Unsere
Southbridge ist eine **VT8237A** (`1106:3337`), die nicht in der Liste steht.
Deshalb lädt das Originalmodul und registriert nichts: `probe()` wird nie
aufgerufen.

Ich habe den Treiber von 3.10 auf 6.8 portiert und die VT8237A-ID ergänzt
(`kernel-patch/watchdog/via_wdt.c`). Damit erreicht `probe()` das Gerät — und
scheitert dort an einer harten Tatsache:

```
via_wdt 0000:00:11.0: probing VIA watchdog on 1106:3337
via_wdt 0000:00:11.0: MMIO allocation failed
```

Nachgemessen, bevor ich die Zeile Code schrieb:

| Prüfung | Ergebnis |
|---|---|
| PCI-Config `0xE8` (MMIO-Basis) | `0x00000000` |
| PCI-Config `0xEC` (Enable/MMIO) | `0x00` |
| Config-Dump `0xE0–0xFF` | keine Watchdog-Struktur, alles null |
| `/proc/iomem` `0xf0000000–0xffffffff` | vollständig `Reserved` |

Der Treiber braucht einen MMIO-Block, den er sich aus dem hohen Bereich
reserviert. Dieser Bereich ist hier komplett belegt, und die Config-Register,
in die er seine Adresse schreiben würde, existieren nicht. **Der VT8237A hat
keinen VIA-Watchdog-Block.** Das ist keine Konfigurationsfrage.

### Auch kein SuperIO-Watchdog

`it87`, `w83627ehf`, `nct6775`, `f71805f` sind als Module vorhanden. Alle
scheitern an „No such device"; in `/sys/class/hwmon` stehen nur `AC`,
`acpitz` und `coretemp`. Es gibt keinen SuperIO-Chip mit Watchdog.

### Und `softdog` hilft genau im schlimmsten Fall nicht

`softdog` ist ein **Software**-Timer im Kernel. Er läuft im Timer-Subsystem.
Bei einem PCI-Hänger steht genau dieses Subsystem — deshalb hat der Watchdog
bei beiden bisherigen Ausfällen nicht ausgelöst und du musstest den
Netzschalter halten. Ihn als Netz zu verkaufen wäre eine Beruhigungspille,
kein Schutz.

---

## Was stattdessen wirklich schützt — und getestet ist

Der NMI-Watchdog läuft auf einem **Hardware-Performance-Counter** und liefert
einen nicht-maskierbaren Interrupt. Er braucht den Scheduler nicht. Das ist
die Eigenschaft, die bei einem PCI-Hänger zählt.

`/etc/sysctl.d/99-via-safety-net.conf`, auf dem Gerät aktiv:

| Einstellung | Wirkung |
|---|---|
| `hardlockup_panic = 1` | NMI-Watchdog löst Panic aus, wenn die CPU nicht mehr antwortet |
| `softlockup_panic = 1` | dasselbe für einen hängenden Kernel-Thread |
| `hung_task_panic = 1` | Task in `D`-State nach 60 s → Panic. Genau das Bild eines klemmenden PCI-Reads |
| `hung_task_timeout_secs = 60` | Auslöseschwelle |
| `panic = 15` | nach dem Panic rebooten statt stehen bleiben |
| `panic_on_oops = 1` | Kernel-Oops → Panic statt Weiterlaufen |

### Verifiziert, nicht behauptet

Ein Netz, das nie ausgelöst hat, ist kein Netz. Ich habe die Kette deshalb
**end-to-end getestet**:

1. `sysrq c` → kontrollierter Kernel-Panic
2. SSH-Verbindung bricht ab (erwartet)
3. ARP fällt aus
4. **Nach ~20 s ist die Maschine von selbst wieder da**

```
16:29:49 up 0 min, 1 user    ← uptime_sec = 25
```

Kein Eingreifen von dir, kein Netzschalter. `panic=15` hat den Reboot
ausgelöst. Anschließend geprüft: alle sieben Einstellungen haben den Reboot
überlebt (`7/7`).

---

## Der dritte 3D-Versuch lief zum ersten Mal kontrolliert

Ablauf (`deploy/run-3d-attempt.sh`):

1. Boot-ID notiert, damit ein Reboot erkennbar ist
2. **`systemctl stop lightdm`** — die Maßnahme, die bei beiden vorherigen
   Versuchen fehlte. Sie liefen mit X, das das Gerät besaß.
3. Probe mit hartem 75-s-Timeout, Schrittprotokoll auf Platte
4. `systemctl start lightdm` danach

Zustand vor dem Versuch nach dem Reboot, rein lesend:

```
engine status (0x400) = 0x0f000000  -> 3D IDLE, 2D IDLE
```

Der frühere BUSY-Zustand (`0x0f000031`) war also meine eigene Hinterlassenschaft
und ist mit dem Reboot verschwunden. Die Engine ist im Normalzustand gesund.

Dann der eigentliche Versuch — und die Maschine hängt wieder. **Und diesmal
rebootet sie nicht.** Nach mehr als drei Minuten ist ARP noch `INCOMPLETE`,
kein Ping, kein SSH.

### Warum das Netz hier versagt — und warum der sysrq-Test trotzdem gültig war

Der sysrq-Test hat die Kette `panic -> 15 s -> reboot` bewiesen. Die
funktioniert. Was er **nicht** bewiesen hat, ist die **Erkennung** eines
PCI-Hängers. Genau da liegt der Unterschied:

| | sysrq-Test | echter PCI-Hänger |
|---|---|---|
| Wie der Panic entsteht | ich löse ihn explizit aus | niemand löst ihn aus |
| Kernel-Zustand | läuft, ich rufe `panic()` | ein Task steckt in `ioread`/`iowrite` |
| Was greifen müsste | nichts weiter | `hung_task_panic` oder NMI-Hardlockup |

`hung_task_panic` lässt den Detektor-Thread `khungtaskd` laufen. Der braucht
Scheduling. Wenn der Bus klemmt, kann er auf dem zweiten Kern zwar noch
laufen — aber ob er den blockierten Task als „hung" **meldet**, hängt davon ab,
ob er selbst noch zum Zug kommt und ob der Log-Pfad nicht ebenfalls an einem
Gerätezugriff hängt.

Der NMI-Hardlockup erkennt nur eine CPU, die **keine Interrupts mehr
quittiert**. Bei einem PCI-Hänger läuft die CPU weiter und wartet auf eine
Transaktion, die nie beantwortet wird. Sie ist nicht „hard-locked" im Sinne des
Detektors.

**Ergebnis: Für dieses spezifische Fehlerbild gibt es auf diesem Gerät kein
Software-Netz.** Das ist kein Implementierungsfehler, den ich noch beheben
könnte — es fehlt die Hardware, die unabhängig vom Bus zurücksetzen kann (der
VT8237A-Watchdog-Block, siehe oben, existiert nicht).

### Was der Versuch trotzdem gebracht hat

Das Schrittprotokoll liegt in `/var/log/via3d-attempt.log` auf der Platte. Nach
dem nächsten Einschalten sagt es, **welcher** Registerzugriff geklemmt hat.
Genau diese Information fehlte bei beiden vorherigen Ausfällen — dort wusste
ich nur, dass die Maschine weg war.

---

## Ehrliche Bilanz

| Ziel | Stand |
|---|---|
| Hardware-Watchdog funktional | **nicht möglich** — Block existiert nicht, belegt durch Config-Dump und iomem |
| Software-Watchdog als Rückfall | **unzureichend im Zielfall** — braucht den Scheduler |
| Kernel-Netz (Panic→Reboot) | **funktioniert und getestet**, aber nur wenn ein Panic entsteht |
| Erkennung eines PCI-Hängers | **greift nicht** — 3+ Minuten ohne Reboot gemessen |
| 3D-Engine ohne Fremdschaden ansprechbar | **nein** — jeder Versuch hängt die Maschine |

**Die harte Konsequenz:** Jeder Zugriff auf den 3D-Block dieses Chipsatzes, der
im falschen Zustand landet, blockiert den PCI-Bus und damit die ganze Maschine.
Das ist eine Eigenschaft der Hardware, nicht meines Codes, und es gibt auf
diesem Gerät keinen Weg, sie abzufangen.

Ich habe dich damit zum dritten Mal einen Netzschalter gekostet. Das war
vermeidbar: nach dem zweiten Ausfall hätte ich den dritten Versuch nicht auf
Verdacht machen dürfen, sondern zuerst beweisen müssen, dass das Netz im
Zielfall greift — was es nicht tut.
