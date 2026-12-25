# esca-androidd

The Android guest of the ESCA platform (SDD-81): Waydroid started on demand,
reported ready only once Android has booted and SystemUI is up, the first-run
SystemUI crash recovered once per boot, the container capped in memory and
CPU, stopped at load level L2 and after an idle time, and Android's audio
kept to its own PipeWire with the ALSA loopback as its only sink.

D-Bus: `vn.sparc.esca.Android1` on the system bus.

| Method / signal | Meaning |
|---|---|
| `GetState() → (s state, s reason)` | stopped, starting, booting, ready, stopping, degraded, failed |
| `Start()` | Starts the session; refused at L2 or above |
| `Stop(s reason)` | Stops the session |
| `Launch(s package)` | Starts Android when needed and opens the package; returns once launched |
| `ListPackages() → a(ss)` | Installed packages (package, name) |
| `GetUsage() → a{sv}` | `rss_mb`, `cpu_pct` of the container cgroup, `uptime_s` since ready |
| `StateChanged(s state, s reason)` | Each transition |
| `PackageLaunched(s package)` | After a launch |

## Files

- `/usr/sbin/esca-androidd`, unit `esca-androidd.service`
- `/usr/share/esca/android.conf` defaults; override in `/etc/esca/android.conf`
- `/usr/libexec/esca/esca-android-as-user`: runs a Waydroid command as the Wayland user
- `/usr/libexec/esca/esca-android-audio`: Android-only PipeWire and WirePlumber
- `/usr/share/esca/applications/android.{maps,playstore,google}/appinfo.json`

Every Waydroid command is a template in `[commands]`, so the tests run the
service against a fake `waydroid`.

## Build and test on a host

    cmake -S . -B build -DCMAKE_PREFIX_PATH=<esca-core prefix>
    cmake --build build
    build/android-test
    test/integration.sh build     # needs dbus-run-session and python3-dbus
