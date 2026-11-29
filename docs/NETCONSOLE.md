# Netconsole — kernel console over UDP

Status: **working and persistent** (verified across a reboot).

```
[17:38:03] 192.168.178.85: [   34.044232] POSTREBOOT-VERIFY-9001
```

## Why this exists

Four power cycles were burned debugging a wedged PCI bus on the VIA Chrome9
with no evidence except "the machine stopped answering". That is the worst
possible failure mode: no log, no traceback, no last words.

Every other console channel on this machine dies with the same fault:

| Channel | Needs | Survives a PCI-bus hang |
|---|---|---|
| SSH / journal | scheduler, interrupts | no |
| `softdog` / systemd watchdog | timer subsystem | no |
| Serial `ttyS0` | UART driver, IRQ | depends on the UART path |
| **netconsole** | NIC + netpoll only | **yes** |

netconsole is a *console*, not a logger. It sends from inside `printk` through
netpoll, which drives the NIC directly — no interrupt, no workqueue, no
scheduler. It is the only channel that can still speak while everything else is
gone, which is precisely the state this hardware fails into.

## Topology

```
e5010 (target)                      gb-arch (collector)
192.168.178.85 enp0s18              192.168.178.21 eno1
00:40:d0:e5:89:08                   74:56:3c:ed:62:21
        |                                   ^
        +---- UDP, local 6665 -> 6666 ------+
```

## The three mistakes that cost the most time

### 1. `local_mac` cannot be written

```
/sys/kernel/config/netconsole/target1/local_mac: Permission denied
```

`local_mac` is created `-r--r--r--` and **stays read-only once `dev_name` is
set**. The kernel derives it from the device; the EACCES is not a permissions
problem, it is the kernel saying the value is already known. Set `dev_name` and
leave `local_mac` alone — it fills itself in at enable time with the real
address (`00:40:d0:e5:89:08`).

### 2. `remote_mac` is *not* ARP-resolved

The opposite trap. `remote_mac` is writable and **must be supplied**. Left
unset it stays `ff:ff:ff:ff:ff:ff`, and then:

```
enabled            = 1
remote_mac         = ff:ff:ff:ff:ff:ff     <- datagrams go to broadcast
enp0s18 tx_packets = rises                  <- looks like it works
collector          = receives nothing       <- because it does not
```

Four enable/disable cycles all left it at broadcast. Measured, not assumed. The
script now resolves it from the neighbour table and refuses to enable without it.

`ip neigh show <ip> dev <if>` omits the `dev` column that the unfiltered
listing prints, so the MAC lands in field **3**, not field 5. Parsing by column
index silently produced an empty string. Match `lladdr <mac>` instead.

### 3. netconsole is gated by `console_loglevel`

With the stock `printk = 4 4 1 4`, a `KERN_WARNING` (level 4) message never
reaches netconsole even though `dmesg` shows it and the TX counter rises — the
console filter drops it before netpoll is called. `netcon0` was registered in
`/proc/consoles`, `enabled=1`, and still nothing arrived.

Raised to `kernel.printk = 7 4 1 7`. Oops and panic are level 0–2 and pass at
any sane setting, so this is belt-and-braces; the 4-vs-7 gate is what blocked
the *test*.

### Side note: the collector's own firewall

The first successful enable produced zero packets because the collector host
drops inbound UDP by default (`table inet filter`, `policy drop`). Opened:

```sh
nft add rule inet filter input ip saddr 192.168.178.85 udp dport 6666 \
    accept comment "netconsole e5010"
```

`/etc/nftables.conf` is written by hand on that host and **does not contain this
rule** — it will vanish on the next `nftables` service reload. Add it there.

## Deployment

### On the target

```sh
sudo ./install-netconsole.sh 192.168.178.21 6666 6665
```

Installs:

| Path | Purpose |
|---|---|
| `/usr/local/sbin/setup-netconsole.sh` | configfs writer, verifies every field |
| `/etc/netconsole.conf` | collector address (`REMOTE_IP`, ports) |
| `/etc/systemd/system/netconsole-udp.service` | oneshot, after `network-online.target` |
| `/etc/sysctl.d/60-netconsole-loglevel.conf` | `kernel.printk = 7 4 1 7` |

Useful:

```sh
sudo /usr/local/sbin/setup-netconsole.sh --status
sudo /usr/local/sbin/setup-netconsole.sh --off
```

### On the collector

```sh
sudo ./install-collector.sh 6666 /var/log/netconsole-e5010.log
```

A systemd unit with `Restart=always`, appending — never truncating — so one
incident does not overwrite the previous one. Tailing it:

```sh
tail -f /var/log/netconsole-e5010.log
```

## Why a systemd unit and not the kernel command line

The classic form is `netconsole=6666@<ip>/<iface>,6666@<ip>/<mac>` on the
cmdline. It fails quietly here:

- `via-rhine` (the 192.168.178.x NIC) is built as a **module**. The cmdline form
  is parsed when the netconsole module initialises; if that happens before
  `via-rhine` has probed, the target stays unconfigured and the only trace is one
  line in `dmesg`.
- A wrong MAC in the parameter list is accepted and **silently ignored** — which
  is exactly how the first attempt failed.

## Known limitation — honest

The unit starts after `network-online.target`, so **nothing before ~20 s of boot
is captured**. A panic during early boot is still invisible over this channel.
Both `via_rhine.ko.zst` and `netconsole.ko.zst` are already inside
`initramfs-linux-drm-openchrome.img` (`MODULES=(via_rhine netconsole)`), so the
missing piece is only the configuration step, not the drivers.

If early-boot coverage is ever needed, the cheap fix is the module-parameter
route as a *second* target, with the MAC from `sysfs`, accepting the boot-time
race. Not done, because the failure being chased is a runtime PCI hang, not an
early-boot panic.

## Verified

| Check | Result |
|---|---|
| Marker reaches collector | `NC-LIVE-MARKER-A/B`, `DUPCHECK-UNIQUE-777`, `POSTREBOOT-VERIFY-9001` |
| Exactly one copy per line | `grep -c` = 1 after removing the duplicate target |
| Survives reboot unattended | unit `enabled` + `active` at `uptime 34 s`, target `enabled=1` |
| Duplicate suppression | a second, manually created target caused every line to arrive twice; `rmmod netconsole` + unit restart fixed it |
