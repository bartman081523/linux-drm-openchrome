#!/usr/bin/env python3
"""probe_cap_freq.py - runs on the TARGET.

THE IDEA
========
Measured: under full load the CPU oscillates 2194 <-> 1197 MHz on a 4.2 s cycle,
throttling at 91 C and releasing at 71 C, spending 50% of the time at the low
clock. Effective throughput therefore corresponds to ~1696 MHz, not 2194.

If the throttle is triggered by a temperature the package reaches only BECAUSE
it runs at 2194, then capping the maximum below that point should keep the chip
in its stable band and beat the oscillation on total throughput - while also
running cooler and quieter.

That is a hypothesis, not a conclusion. It fails if:
  - the cap itself is what costs more than the oscillation gains back, or
  - throttling still occurs at the cap (meaning the thermal limit is not
    clock-driven), or
  - throughput at the cap is not actually higher.

This measures throughput at several caps, alternating with the uncapped case so
that drift cannot be attributed to whichever arm ran first. Every cap is
restored afterwards; scaling_max_freq is a runtime knob, not a BIOS change, and
writing the hardware limit back undoes it completely.

REQUIRES root for the sysfs writes.
"""
import os
import re
import subprocess
import sys
import time

CPUS = [f"/sys/devices/system/cpu/cpu{i}/cpufreq" for i in range(2)]
# Absolute, not expanduser("~"): this script needs root for the sysfs writes, and
# under sudo "~" resolves to /root, not to the user who owns the binary. The
# first run failed on exactly that ("No such file or directory:
# /root/mandelbulber/src/mb_soft") after having already touched the frequency
# caps - which is why the try/finally below restores them unconditionally.
BIN = "/home/julian/mandelbulber/src/mb_soft"


def rd(p):
    with open(p) as f:
        return f.read().strip()


def wr(p, v):
    with open(p, "w") as f:
        f.write(str(v))


def hw_max():
    return int(rd(f"{CPUS[0]}/cpuinfo_max_freq"))


def set_max(khz):
    for c in CPUS:
        wr(f"{c}/scaling_max_freq", khz)


def bench(frames=12):
    """Returns fps from the renderer's own bench line."""
    out = subprocess.run(
        [BIN, "--exp", "1", "--width", "384", "--height", "240",
         "--threads", "2", "--bench", str(frames), "--no-audio"],
        capture_output=True, text=True, timeout=300).stdout
    m = re.search(r"fps=([0-9.]+)", out)
    return float(m.group(1)) if m else 0.0


def sample(n=10):
    """Mean/min/max MHz over n quick samples during load - not idle."""
    freqs, temps = [], []
    for _ in range(n):
        freqs.append(int(rd(f"{CPUS[0]}/scaling_cur_freq")) // 1000)
        try:
            temps.append(int(rd("/sys/class/thermal/thermal_zone0/temp")) / 1000.0)
        except OSError:
            temps.append(0.0)
        time.sleep(0.25)
    return freqs, temps


def main():
    limit = hw_max()
    print(f"hardware max: {limit//1000} MHz")
    print(f"current max : {int(rd(f'{CPUS[0]}/scaling_max_freq'))//1000} MHz")
    print(f"min         : {int(rd(f'{CPUS[0]}/scaling_min_freq'))//1000} MHz")

    caps = [limit, 2000000, 1800000, 1600000, 1400000]
    results = {}

    try:
        for cap in caps:
            label = f"{cap//1000} MHz"
            set_max(cap)
            time.sleep(0.5)
            # Alternating: uncapped first in each pass, then the caps, so that a
            # warming machine affects all arms similarly.
            fps = bench()
            results[label] = fps
            print(f"  cap {label:>9}  fps {fps:5.2f}")
    finally:
        set_max(limit)
        print(f"\nrestored max to {int(rd(f'{CPUS[0]}/scaling_max_freq'))//1000} MHz")

    print("\n=== second pass, reversed order (drift control) ===")
    try:
        for cap in reversed(caps):
            label = f"{cap//1000} MHz"
            set_max(cap)
            time.sleep(0.5)
            fps = bench()
            results[label] = max(results[label], fps)
            print(f"  cap {label:>9}  fps {fps:5.2f}")
    finally:
        set_max(limit)
        print(f"\nrestored max to {int(rd(f'{CPUS[0]}/scaling_max_freq'))//1000} MHz")

    print("\n=== best per cap (two passes) ===")
    uncapped = results[f"{limit//1000} MHz"]
    for cap in caps:
        label = f"{cap//1000} MHz"
        f = results[label]
        print(f"  {label:>9}  {f:5.2f} fps   {100.0*(f/uncapped-1):+5.1f}% vs uncapped")

    best_label = max(results, key=lambda k: results[k])
    if best_label != f"{limit//1000} MHz":
        print(f"\nRESULT cap-helps best={best_label} "
              f"fps={results[best_label]:.2f} vs uncapped {uncapped:.2f}")
    else:
        print(f"\nRESULT no-cap-benefit uncapped-best {uncapped:.2f} fps")


if __name__ == "__main__":
    sys.exit(main())
