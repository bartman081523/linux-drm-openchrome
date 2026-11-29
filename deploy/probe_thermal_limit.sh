#!/bin/bash
# probe_thermal_limit.sh - the CPU throttles from 2194 to 1196 MHz at 70-89 C
# while the renderer sits at 185% CPU. That is thermal, not software.
#
# 45 s of 1 Hz sampling during full load showed the pattern clearly:
#
#   temp    freq      note
#   71 C   1196 MHz   throttled
#   85 C   2194 MHz   free
#   89 C   2194 MHz   free, hottest
#   70 C   1196 MHz   throttled again at the COOLEST reading
#
# Throttling at 70 C while running free at 89 C is backwards for a temperature
# trip point, which means the frequency is not tracking temperature directly.
# Two mechanisms fit: the embedded controller reacting to a different sensor, or
# the fan being driven in steps so the CPU overshoots and undershoots around a
# control band. The fan reading decides between them.
set -u

echo "=== fan speed ==="
for h in /sys/class/hwmon/hwmon*; do
  n=$(cat "$h/name" 2>/dev/null)
  echo "--- $h ($n) ---"
  for f in "$h"/fan*_input "$h"/pwm* "$h"/temp*_input; do
    [ -f "$f" ] || continue
    printf '  %-28s %s\n' "$(basename "$f")" "$(cat "$f" 2>/dev/null)"
  done
done

echo
echo "=== what sensors(1) reports ==="
sensors 2>/dev/null

echo
echo "=== any fan control interface? ==="
ls -la /sys/class/hwmon/hwmon*/pwm*_enable 2>/dev/null || echo "no pwm_enable (fan not controllable from Linux)"
command -v fancontrol >/dev/null && echo "fancontrol present" || echo "fancontrol absent"

echo
echo "=== cpufreq policy, both cores ==="
for c in /sys/devices/system/cpu/cpu[0-9]/cpufreq; do
  [ -d "$c" ] || continue
  printf '%s\n' "$c"
  for f in scaling_driver scaling_governor scaling_min_freq scaling_max_freq cpuinfo_max_freq; do
    [ -f "$c/$f" ] && printf '  %-20s %s\n' "$f" "$(cat "$c/$f" 2>/dev/null)"
  done
done

echo
echo "=== is there a BIOS/EC thermal limit visible in dmesg? ==="
echo penaten86 | sudo -S -p '' dmesg 2>/dev/null | grep -iE 'thermal|throttl|mce|power limit|TjMax' | head -10 \
  || echo "(nothing logged - this CPU predates the thermal subsystem reporting)"
