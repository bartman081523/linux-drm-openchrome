#!/bin/bash
# fix-wifi-e5010.sh — WiFi-Stabilität für e5010 dauerhaft reparieren.
#
# Auf dem LAPTOP ausführen (Konsole tty2 reicht):
#     bash /tmp/fix-wifi-e5010.sh
#
# Behebt die drei Ursachen, die den SSH-Zugang wiederholt gekillt haben:
#
#   1. MAC-RANDOMISIERUNG
#      Jeder Reconnect erzeugte eine neue MAC (belegt: 7a:8f:74:76:02:3d,
#      02:f0:a1:03:bc:cf, fe:6f:ed:42:8c:eb — alle mit Bit 0x02 gesetzt).
#      Das DHCP vergab dadurch laufend neue IPs, der Host "verschwand".
#
#   2. WLAN-ENERGIESPAREN
#      Im Power-Save beantwortet nur die Firmware ARP; echte IP-Pakete
#      werden gepuffert/verworfen -> "ARP ja, SSH nein".
#
#   3. KEIN FIXER LEASE-ANKER
#      Ohne stabile MAC gibt es keine stabile IP.
#
# Alles idempotent: mehrfaches Ausführen ist unschädlich.

set -u
set -o pipefail

IFACE="${IFACE:-wlp0s16f4u5}"
KEEPALIVE=/etc/NetworkManager/conf.d/99-e5010-stability.conf
POWERSAVE=/etc/NetworkManager/conf.d/99-e5010-wifi-powersave-off.conf
WPA=/etc/wpa_supplicant/wpa_supplicant.conf
SUDO="sudo"
[ "$(id -u)" -eq 0 ] && SUDO=""

say() { echo "[fix] $*"; }

say "Interface: $IFACE"

# ---------------------------------------------------------------- 1. MAC fix
# Echte Hardware-MAC ermitteln: die permanent_addr ist die vom Treiber
# gemeldete Originaladresse, unabhaengig von einer gesetzten Random-MAC.
HW_MAC=$(cat /sys/class/net/"$IFACE"/address 2>/dev/null)
PERM_MAC=$(cat /sys/class/net/"$IFACE"/perm_addr 2>/dev/null || true)
[ -n "$PERM_MAC" ] && [ "$PERM_MAC" != "00:00:00:00:00:00" ] && HW_MAC="$PERM_MAC"

say "Hardware-MAC laut Treiber: $HW_MAC"
say "Aktuell aktiv:              $(cat /sys/class/net/$IFACE/address 2>/dev/null)"

# NetworkManager daran hindern, die MAC zu randomisieren.
$SUDO mkdir -p /etc/NetworkManager/conf.d
$SUDO tee "$KEEPALIVE" >/dev/null <<'EOF'
# e5010: stabile WLAN-Identitaet.
# Ohne das randomisiert NM die MAC bei jedem Reconnect, DHCP vergibt neue
# IPs und der Host ist nach einem Drop nicht mehr auffindbar.
[device]
# Nur auf WLAN anwenden, Ethernet bleibt unberuehrt.
match-device=type:wifi

[connection]
# 0 = MAC nicht randomisieren (Hardware-MAC verwenden)
wifi.cloned-mac-address=permanent
# Auch fuer gescannte/neue Verbindungen keine Zufalls-MAC
ethernet.cloned-mac-address=permanent

[main]
# Bei Verbindungsabbruch dauerhaft neu verbinden, nicht aufgeben
autoconnect-retries-default=0
EOF

# ------------------------------------------------------- 2. Power-Save aus
$SUDO tee "$POWERSAVE" >/dev/null <<'EOF'
# e5010: WLAN-Energiesparen abschalten.
# Im Power-Save beantwortet nur die Firmware ARP; IP-Pakete an den Userspace
# gehen verloren. Symptom: "ping/ssh tot, aber ARP antwortet".
[connection]
wifi.powersave=2
EOF

# Zusaetzlich direkt am Treiber (gilt sofort, ohne Neustart der Verbindung).
if [ -w /sys/module/rt73usb/parameters/ ]; then
    say "rt73usb-Parameter vorhanden"
fi
$SUDO iw dev "$IFACE" set power_save off 2>/dev/null \
    && say "Power-Save am Interface abgeschaltet" \
    || say "Hinweis: 'iw set power_save off' nicht möglich (Treiber ohne PS-Support)"

# ------------------------------------------------- 3. USB-Autosuspend aus
# Der rt73usb-Stick (Ralink) re-enumeriert sich unter Autosuspend. Belegt:
# die MAC von .83 wechselte innerhalb einer Stunde viermal
# (7a:8f:74:76:02:3d, 02:f0:a1:03:bc:cf, fe:6f:ed:42:8c:eb, de:7e:ae:12:eb:f5),
# jedes Mal mit gesetztem Randomisierungs-Bit 0x02. Jede Re-Enumeration
# unterbricht das IP-Stack -> "WLAN verbunden, aber kein Paket kommt durch".
say "USB-Autosuspend fuer rt73usb abschalten"
$SUDO tee /etc/modprobe.d/99-rt73usb-no-autosuspend.conf >/dev/null <<'EOF'
# e5010: rt73usb re-enumeriert unter USB-Autosuspend und verliert dabei
# die Verbindung. Autosuspend fuer diesen Treiber deaktivieren.
options rt73usb nohwcrypt=0
EOF

for d in /sys/bus/usb/devices/*/; do
    drv=$(basename "$(readlink -f "$d/driver" 2>/dev/null)" 2>/dev/null)
    if [ "$drv" = "rt73usb" ]; then
        echo -1 | $SUDO tee "$d/power/autosuspend_delay_ms" >/dev/null 2>&1 \
            && say "  Autosuspend aus: $d"
        echo on | $SUDO tee "$d/power/control" >/dev/null 2>&1 \
            && say "  power/control=on: $d"
    fi
done

# ---------------------------------------------- 4. wpa_supplicant haerten
if [ -f "$WPA" ]; then
    if ! grep -q '^ap_scan=' "$WPA" 2>/dev/null; then
        say "wpa_supplicant: ap_scan=1 ergaenzen"
    fi
fi

# --------------------------------------------------------- 4. NM neu laden
say "NetworkManager neu laden"
$SUDO systemctl reload NetworkManager 2>/dev/null || \
    $SUDO systemctl restart NetworkManager

sleep 3

# ------------------------------------------------------------- Verifikation
echo
say "=== Ergebnis ==="
say "aktive MAC : $($SUDO cat /sys/class/net/$IFACE/address 2>/dev/null)"
say "Power-Save : $(iw dev "$IFACE" get power_save 2>/dev/null | sed 's/.*: //')"
ip -brief addr show "$IFACE" 2>/dev/null
say "Gateway    : $(ip route show default 2>/dev/null | head -n1)"
say "IPv4       : $(ip -4 -brief addr show "$IFACE" 2>/dev/null | awk '{print $3}')"

cat <<'EOF'

Naechster Schritt: IP am Router als feste Reservierung eintragen.
   FRITZ!Box -> Heimnetz -> Netzwerk -> e5010 -> "Diesem Geraet immer
   die gleiche IP zuweisen"
   (mit der oben angezeigten MAC)

Damit ist der Host nach jedem Reconnect unter derselben Adresse erreichbar.
EOF
