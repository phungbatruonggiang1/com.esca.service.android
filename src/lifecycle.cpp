#include "lifecycle.hpp"

#include <sstream>
#include <vector>

namespace esca::android {

const char *to_string(Lifecycle::State s)
{
    switch (s) {
    case Lifecycle::State::Stopped: return "stopped";
    case Lifecycle::State::Starting: return "starting";
    case Lifecycle::State::Booting: return "booting";
    case Lifecycle::State::Ready: return "ready";
    case Lifecycle::State::Stopping: return "stopping";
    case Lifecycle::State::Failed: return "failed";
    case Lifecycle::State::Degraded: return "degraded";
    }
    return "?";
}

std::optional<Lifecycle::Change> Lifecycle::go(State s, const std::string &why)
{
    if (s == state_ && why == reason_)
        return std::nullopt;
    state_ = s;
    reason_ = why;
    return Change { s, why };
}

bool Lifecycle::start(Clock::time_point now, std::string &why)
{
    if (state_ == State::Starting || state_ == State::Booting || state_ == State::Stopping) {
        why = std::string("Android is ") + to_string(state_);
        return false;
    }
    if (usable()) {
        why = "already running";
        return false;
    }
    restarts_ = 0;
    restartPending_ = false;
    since_ = now;
    go(State::Starting, "");
    return true;
}

bool Lifecycle::stop(const std::string &reason)
{
    if (state_ == State::Stopped || state_ == State::Stopping)
        return false;
    restartPending_ = false;
    go(State::Stopping, reason);
    return true;
}

std::optional<Lifecycle::Change> Lifecycle::sessionRunning(Clock::time_point now)
{
    if (state_ != State::Starting)
        return std::nullopt;
    since_ = now;
    return go(State::Booting, "");
}

std::optional<Lifecycle::Change> Lifecycle::sessionEnded(const std::string &reason)
{
    if (restartPending_) {
        restartPending_ = false;
        state_ = State::Stopped; // the caller starts it again
        return go(State::Starting, "restarting after a SystemUI crash");
    }
    if (state_ == State::Stopping || state_ == State::Stopped)
        return go(State::Stopped, reason_);
    if (state_ == State::Failed)
        return std::nullopt;
    return go(State::Failed, reason.empty() ? "the session ended" : reason);
}

std::optional<Lifecycle::Change> Lifecycle::probe(bool bootCompleted, bool systemUiUp, Clock::time_point now)
{
    if (state_ == State::Booting || state_ == State::Starting) {
        if (bootCompleted && systemUiUp)
            return go(restarts_ > 0 ? State::Degraded : State::Ready, restarts_ > 0 ? "SystemUI was restarted" : "");
        if (now - since_ > bootTimeout_)
            return go(State::Failed, "boot timeout");
    }
    return std::nullopt;
}

Lifecycle::Action Lifecycle::systemUiCrashed(std::optional<Change> &change)
{
    change.reset();
    if (state_ != State::Ready && state_ != State::Booting && state_ != State::Degraded)
        return Action::None;
    if (restarts_ < restartsPerBoot_) {
        ++restarts_;
        restartPending_ = true;
        change = go(State::Stopping, "SystemUI crashed; restarting the session");
        return Action::RestartSession;
    }
    // No loops (QA03): after the allowed restarts it stays up, degraded.
    change = go(State::Degraded, "SystemUI keeps crashing");
    return Action::None;
}

std::vector<Package> parseAppList(const std::string &text)
{
    std::vector<Package> out;
    std::istringstream in(text);
    std::string line, label;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("Name:", 0) == 0) {
            label = line.substr(5);
            label.erase(0, label.find_first_not_of(" \t"));
        } else if (line.rfind("packageName:", 0) == 0) {
            std::string pkg = line.substr(12);
            pkg.erase(0, pkg.find_first_not_of(" \t"));
            out.push_back({ pkg, label });
            label.clear();
        }
    }
    return out;
}

bool isSystemUiCrash(const std::string &line)
{
    return (line.find("FATAL EXCEPTION") != std::string::npos || line.find("ANR in") != std::string::npos ||
            line.find("Process: com.android.systemui") != std::string::npos) &&
           line.find("com.android.systemui") != std::string::npos;
}

} // namespace esca::android
