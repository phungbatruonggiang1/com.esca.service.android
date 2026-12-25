#!/bin/bash
# esca-androidd driving a pretend waydroid on a private session bus: start on
# demand, ready only when booted with SystemUI, the first-run SystemUI crash
# restarted once, then degraded; boot timeout; L2 stops it.
#   test/integration.sh <build dir>
set -u
BUILD=$(cd "${1:?build dir}" && pwd)
SRC=$(cd "$(dirname "$0")/.." && pwd)
if [ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ] || [ -z "${ESCA_IN_SESSION:-}" ]; then
    ESCA_IN_SESSION=1 exec dbus-run-session -- "$0" "$@"
fi
T=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null; wait 2>/dev/null; rm -rf "$T"' EXIT
pass=0 fail=0
check() { if eval "$2"; then echo "PASS $1"; pass=$((pass + 1)); else echo "FAIL $1"; fail=$((fail + 1)); fi; }
wait_for() { for _ in $(seq ${2:-50}); do eval "$1" && return 0; sleep 0.1; done; return 1; }
export FAKE_WD=$T/wd; mkdir -p "$FAKE_WD" "$T/etc/esca" "$T/cg"; echo 0 > "$T/level"
echo $((700 << 20)) > "$T/cg/memory.current"; printf 'usage_usec 1000\n' > "$T/cg/cpu.stat"
WD="$SRC/test/fake_waydroid"
cat > "$T/etc/esca/android.conf" <<J
[commands]
session_start = $WD session start
session_stop = $WD session stop
status = $WD status
boot_completed = $WD prop get sys.boot_completed
systemui = $WD shell pidof com.android.systemui
logcat = $WD logcat
launch = $WD app launch %PKG%
list = $WD app list
limits = echo MemoryMax=%MEMORY_MAX% CPUWeight=%CPU_WEIGHT% > $T/limits
[limits]
cgroup = $T/cg
config_nodes = $T/config_nodes
[timeouts]
boot_s = 4
idle_stop_min = 0
J
touch "$T/config_nodes"
export ESCA_CONFIG_ROOT=$T ESCA_LOG_STDERR=1
python3 -u "$SRC/test/fake_guard.py" "$T/level" > "$T/guard.out" 2>&1 &
wait_for 'grep -q ready "$T/guard.out"'
"$BUILD/esca-androidd" --session > "$T/androidd.out" 2>&1 &
A="busctl --user call vn.sparc.esca.Android1 /vn/sparc/esca/Android1 vn.sparc.esca.Android1"
wait_for '$A GetState >/dev/null 2>&1'
dbus-monitor --session "type='signal',interface='vn.sparc.esca.Android1'" > "$T/signals" 2>&1 &
sleep 0.3
states() { grep -A1 "member=StateChanged" "$T/signals" | grep -o 'string "[a-z]*"' | cut -d'"' -f2 | tr '\n' ' '; }

check "stopped at first" '[ "$($A GetState)" = "ss \"stopped\" \"\"" ]'
check "Launch starts Android on demand and waits for it" '[ -z "$($A --timeout=30 Launch s com.google.android.apps.maps)" ] && grep -q com.google.android.apps.maps "$FAKE_WD/launched"'
check "it went starting, booting, ready" '[[ "$(states)" == "starting booting ready"* ]]'
check "PackageLaunched" 'grep -A1 PackageLaunched "$T/signals" | grep -q maps'
check "limits were applied and the cgroup mount added for lmkd" 'grep -q "MemoryMax=3G CPUWeight=50" "$T/limits" && grep -q "sys/fs/cgroup" "$T/config_nodes"'
check "ListPackages" '[[ "$($A ListPackages)" == *'"'"'"com.android.vending" "Play Store"'"'"'* ]]'
check "GetUsage reads the cgroup" '[[ "$($A GetUsage)" == *'"'"'"rss_mb" u 700'"'"'* ]]'
echo "E AndroidRuntime: FATAL EXCEPTION: main Process: com.android.systemui, PID: 812" >> "$FAKE_WD/logcat"
check "a SystemUI crash restarts the session once" 'wait_for "[ \$(grep -c start \"$FAKE_WD/sessions\") = 2 ]" 80 && wait_for "[[ \"\$(states)\" == *degraded* ]]" 80'
echo "E AndroidRuntime: FATAL EXCEPTION: main Process: com.android.systemui, PID: 900" >> "$FAKE_WD/logcat"
check "a second crash does not loop: it stays degraded" 'sleep 2; [ $(grep -c start "$FAKE_WD/sessions") = 2 ] && [[ "$($A GetState)" == *degraded* ]]'
echo 2 > "$T/level"
check "L2 stops Android" 'wait_for "[[ \"\$($A GetState)\" == *stopped* ]]" 80 && [ ! -e "$FAKE_WD/running" ]'
check "at L2 Launch is Throttled" '[[ "$($A Launch s com.android.vending 2>&1)" == *"L2"* ]]'
echo 0 > "$T/level"; sleep 0.3
touch "$FAKE_WD/never-boot"
check "a boot that never completes fails with boot timeout" '$A Start >/dev/null; wait_for "[[ \"\$($A GetState)\" == *\"boot timeout\"* ]]" 100'
check "Launch refuses a name with shell characters" '[[ "$($A Launch s "x; rm -rf /" 2>&1)" == *"not a package"* ]]'

echo "$pass passed, $fail failed"
[ $fail -eq 0 ] || { tail -25 "$T/androidd.out"; cat "$FAKE_WD/sessions"; }
[ $fail -eq 0 ]
