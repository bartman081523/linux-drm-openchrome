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

Where the two devices sit in the PCI tree matters, and `lspci -tv` says:

```
+-00.0  CN896/VN896/P4M900 Host Bridge
+-01.0-[01]----00.0  CN896/VN896/P4M900 [Chrome 9 HC]    <- GPU, behind the NB bridge
...
+-12.0  VT6102/VT6103 [Rhine-II]                          <- NIC, on the Southbridge
```

The NIC is an on-chip VT8237A Southbridge device (`00:12.0`); the GPU is a
separate function behind the `00:01.0` Northbridge-to-PCI bridge. They are not
on the same link, so a fault confined to the graphics function does not
necessarily take the NIC's config space with it. That is the structural reason
this channel is worth having here at all.

It is **not** a guarantee. What actually killed the machine in four prior
incidents was not the GPU alone but the CPU spinning inside a `readl()` on a bus
transaction that never completed — at that point no `printk` runs and netconsole
stays silent too, because there is nothing to print. See the caution at the end.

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
| **Full panic captured** | 33 lines, complete traceback (below) |

### The proof: a real panic, over the wire

Triggered with `echo c > /proc/sysrq-trigger`. Everything below arrived as UDP
datagrams while the kernel was dying — no scheduler, no journal, no SSH:

```
[17:38:53] 192.168.178.85: [   84.041114] PANIC-TEST-START
[17:38:54] 192.168.178.85: [   85.054417] sysrq: Trigger a crash
[17:38:54] 192.168.178.85: [   85.054755] Kernel panic - not syncing: sysrq triggered crash
[17:38:54] 192.168.178.85: [   85.055197] CPU: 1 PID: 1437 Comm: bash Tainted: G  OE  6.8.0-rc6-1-drm-openchrome-gac5e7e1ca4d4-dirty #17
[17:38:54] 192.168.178.85: [   85.056259] Hardware name: Notebook  E5010 /E5010 , BIOS M1.12 07/24/2008
[17:38:54] 192.168.178.85: [   85.056910] Call Trace:
[17:38:54] 192.168.178.85: [   85.057299]  dump_stack_lvl+0x4d/0x70
[17:38:54] 192.168.178.85: [   85.057597]  panic+0x337/0x360
[17:38:54] 192.168.178.85: [   85.058111]  sysrq_handle_crash+0x1a/0x20
[17:38:54] 192.168.178.85: [   85.058429]  __handle_sysrq+0xd1/0x1d0
[17:38:54] 192.168.178.85: [   85.068069] Rebooting in 1 seconds..
```

That is 33 lines including registers, `Kernel Offset` and the reboot line. The
channel does what it was built for.

> [!IMPORTANT]
> This proves the path works for panics that reach `printk`. It does **not**
> prove it works for the failure actually being chased — a `readl()` on a dead
> PCI bus that never returns. That fault stops the CPU inside the access, before
> any `printk` runs. Against that, netconsole's value is the **last line before
> the access**, which the stage markers in `hw/via3d_stage_test.c` now provide
> (each stage name is written and `fsync`ed *before* the risky write).
