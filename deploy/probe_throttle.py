#!/usr/bin/env python3
"""probe_throttle.py - runs on the TARGET. Why does the CPU fall to 1196 MHz?

WHAT IS ALREADY ESTABLISHED
===========================
- The renderer holds 185% CPU on a 2-core box. It cannot get more.
- Frequency swings between 2194 and 1196 MHz *during* full load.
- 1196 MHz is 6 x 200 MHz = exactly scaling_min_freq (1200000).
- governor=performance, written and READ BACK, does NOT stop the swing.
  So this is not schedutil and not a governor tuning problem.

MY PREVIOUS READING WAS WRONG, TWICE
====================================
1. I called it thermal throttling, then noticed it throttled at the COOLEST
   sample (70 C) and ran free at the hottest (89 C). Backwards for a trip point.
2. The temperature numbers themselves were corrupted: the shell probe used
   `grep -oE '\\+[0-9.]+'` on `Core 0: +87.0 C (crit = +100.0 C)`, which returns
   TWO matches - 87.0 and 100.0. So half the "temperatures" printed were the
   critical limit, not the reading. A test that reports the alarm threshold as
   the measurement cannot measure anything.

WHAT THIS DOES INSTEAD
======================
Reads sysfs directly, in one process, with no shell and no `sensors` exec:
    /sys/class/thermal/thermal_zone0/temp        (millidegrees)
    /sys/devices/system/cpu/cpuN/cpufreq/scaling_cur_freq  (kHz)
    /sys/class/thermal/cooling_deviceN/cur_state (throttle stage)
    /proc/stat                                    (real per-core busy)

200 ms sampling, because a 1 Hz sample of a switch that happens faster than
that is a coin toss. Each sample is one instant, read in a fixed order, and the
order is reported so the skew is known rather than assumed.

The decisive column is c0/c1 (cooling state). If the frequency drop coincides
with cur_state > 0, the kernel is throttling. If cur_state stays 0 while the
frequency drops, the throttle happens BELOW the kernel - PROCHOT# from the
embedded controller - and no software setting will change it.
"""
import os
import time

TZ = "/sys/class/thermal/thermal_zone0/temp"
CD = ["/sys/class/thermal/cooling_device0/cur_state",
      "/sys/class/thermal/cooling_device1/cur_state"]
CPU = [f"/sys/devices/system/cpu/cpu{i}" for i in range(2)]


def rd(path, default="?"):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return default


def cpu_times():
    out = {}
    with open("/proc/stat") as f:
        for line in f:
            if line.startswith("cpu") and line[3].isdigit():
                p = line.split()
                v = [int(x) for x in p[1:]]
                out[p[0]] = (sum(v), v[3] + v[4])   # total, idle+iowait
    return out


def main():
    print("t_s    cpu0_MHz cpu1_MHz  pkg_C  c0 c1   busy0%  busy1%   gov")
    prev = cpu_times()
    t0 = time.time()
    for n in range(120):                      # 24 s at 200 ms
        temp = rd(TZ)
        pkgc = f"{int(temp)/1000:.1f}" if temp.isdigit() else "?"

        f0 = rd(f"{CPU[0]}/cpufreq/scaling_cur_freq")
        f1 = rd(f"{CPU[1]}/cpufreq/scaling_cur_freq")
        m0 = f"{int(f0)/1000:.0f}" if f0.isdigit() else "?"
        m1 = f"{int(f1)/1000:.0f}" if f1.isdigit() else "?"

        c0 = rd(CD[0])
        c1 = rd(CD[1])
        gov = rd(f"{CPU[0]}/cpufreq/scaling_governor")

        now = cpu_times()
        b = []
        for k in ("cpu0", "cpu1"):
            if k in prev and k in now:
                dt = now[k][0] - prev[k][0]
                di = now[k][1] - prev[k][1]
                b.append(100.0 * (dt - di) / dt if dt else 0.0)
            else:
                b.append(0.0)
        prev = now

        print(f"{time.time()-t0:5.1f}  {m0:>8} {m1:>8}  {pkgc:>5}  {c0:>2} {c1:>2}"
              f"   {b[0]:5.1f}   {b[1]:5.1f}   {gov}")
        time.sleep(0.2)


if __name__ == "__main__":
    main()
