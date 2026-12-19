#!/bin/bash
# Read-only haotian boot diagnostics. Run before reboot or against a live build.
set -euo pipefail
umask 077
root=$(cd "$(dirname "$0")/.." && pwd)
release=$(sed -n 's/^#define UTS_RELEASE "\(.*\)"/\1/p' "$root/out-gki-bringup-618/include/generated/utsrelease.h")
expected=${1:-$release}
[[ $expected == 6.18.* && $expected != *-dirty* ]] || exit 2
device=(adb -s 4e40c6e3)
timeout 180 "${device[@]}" wait-for-device
actual=$("${device[@]}" shell uname -r | tr -d '\r')
slot=$("${device[@]}" shell getprop ro.boot.slot_suffix | tr -d '\r')
if [[ $actual != "$expected" || $slot != _a ]]; then
    echo "Unexpected device state: $actual $slot" >&2
    exit 1
fi
dir=$(mktemp -d "${TMPDIR:-/tmp}/haotian-boot.XXXXXXXX")
echo "$dir"
# Keep only relevant diagnostics. Preserve the first crash before ring buffer rollover.
timeout 125 "${device[@]}" logcat -b all -v threadtime -e 'Failed to create ashmem|FATAL EXCEPTION IN SYSTEM PROCESS|Exit zygote because|SensorEventConnection|fastrpc_wait_for_secure_device|CSLGetHwInfo|num_sensors=|>>> .*camera.provider|>>> .*sensors-service|wm_set_keyguard_shown|boot_progress_enable_screen' adbd:S "*:V" >"$dir/events.txt" &
capture=$!
trap 'kill "$capture" 2>/dev/null || true' EXIT
for sample in {1..12}; do
    timeout 8 "${device[@]}" shell '
        uname -r
        cat /proc/uptime
        for prop in sys.use_memfd init.svc.zygote sys.boot_completed; do
            echo "$prop=$(getprop "$prop")"
        done
        echo "system_server=$(pidof system_server)"
        ls /sys/class/udc
        ls -d /sys/module/frpc_adsprpc /sys/module/camera /sys/module/leds_qti_flash
        ls /dev/fastrpc* /dev/media* /sys/kernel/camera/subparts_info
        ps -A |grep -E "camera.provider|sscrpcd|sensors-service.multihal" || true
    ' >>"$dir/state.txt" 2>&1 || echo "Incomplete sample $sample" >&2
    sleep 10
done
wait "$capture" || [[ $? == 124 ]]
trap - EXIT
