// The Android session's life (SDD-81 Lifecycle, ReadyProbe, CrashWatch):
// stopped → starting → booting → ready → stopping, failed(reason) and
// degraded; one transition at a time; ready only once Android has booted
// and SystemUI is up; one automatic restart for a SystemUI crash per boot.
// No processes here: the service feeds it what it observes.

#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace esca::android {

class Lifecycle {
public:
    using Clock = std::chrono::steady_clock;
    enum class State { Stopped, Starting, Booting, Ready, Stopping, Failed, Degraded };
    struct Change {
        State state;
        std::string reason;
    };
    enum class Action { None, StartSession, StopSession, RestartSession };

    Lifecycle(std::chrono::seconds bootTimeout = std::chrono::seconds(120), unsigned restartsPerBoot = 1)
        : bootTimeout_(bootTimeout), restartsPerBoot_(restartsPerBoot) {}

    State state() const { return state_; }
    const std::string &reason() const { return reason_; }
    bool usable() const { return state_ == State::Ready || state_ == State::Degraded; }

    /// Start(): refused (false) while a transition runs; `why` says why.
    bool start(Clock::time_point now, std::string &why);
    bool stop(const std::string &reason);
    /// What the session process reports.
    std::optional<Change> sessionRunning(Clock::time_point now); ///< "Session: RUNNING"
    std::optional<Change> sessionEnded(const std::string &reason);
    /// One probe: sys.boot_completed and SystemUI.
    std::optional<Change> probe(bool bootCompleted, bool systemUiUp, Clock::time_point now);
    /// A SystemUI fatal exception or ANR in the log. Tells what to do.
    Action systemUiCrashed(std::optional<Change> &change);
    /// After a requested restart the session ended; start again.
    bool restartPending() const { return restartPending_; }

private:
    std::optional<Change> go(State s, const std::string &why);
    std::chrono::seconds bootTimeout_;
    unsigned restartsPerBoot_, restarts_ = 0;
    State state_ = State::Stopped;
    std::string reason_;
    Clock::time_point since_ {};
    bool restartPending_ = false;
};
const char *to_string(Lifecycle::State s);

/// "Name: Maps\npackageName: com.google…\n…" from `waydroid app list`.
struct Package {
    std::string name, label;
};
std::vector<Package> parseAppList(const std::string &text);
/// True when a logcat line is a SystemUI fatal exception or ANR.
bool isSystemUiCrash(const std::string &line);

} // namespace esca::android
