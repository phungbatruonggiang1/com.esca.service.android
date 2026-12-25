#include "check.hpp"
#include "lifecycle.hpp"

using namespace esca::android;
using S = Lifecycle::State;
using namespace std::chrono;

TEST("start, boot, ready only when booted and SystemUI is up")
{
    Lifecycle l;
    const auto t0 = Lifecycle::Clock::now();
    std::string why;
    CHECK(l.start(t0, why) && l.state() == S::Starting);
    CHECK(!l.start(t0, why) && why == "Android is starting"); // one transition at a time
    CHECK(l.sessionRunning(t0 + seconds(2))->state == S::Booting);
    CHECK(!l.probe(false, false, t0 + seconds(30)));
    CHECK(!l.probe(true, false, t0 + seconds(40)));   // booted, SystemUI not yet
    CHECK(l.probe(true, true, t0 + seconds(41))->state == S::Ready && l.usable());
    CHECK(!l.start(t0, why) && why == "already running");
    CHECK(l.stop("level L2") && l.state() == S::Stopping);
    CHECK(l.sessionEnded("")->state == S::Stopped && l.reason() == "level L2");
}

TEST("boot timeout fails with the reason")
{
    Lifecycle l(seconds(120));
    const auto t0 = Lifecycle::Clock::now();
    std::string why;
    l.start(t0, why);
    l.sessionRunning(t0);
    CHECK(!l.probe(false, false, t0 + seconds(119)));
    const auto c = l.probe(false, false, t0 + seconds(121));
    CHECK(c && c->state == S::Failed && c->reason == "boot timeout");
    CHECK(l.start(t0 + seconds(130), why)); // can be tried again
}

TEST("SystemUI crash: one restart per boot, then degraded")
{
    Lifecycle l;
    const auto t0 = Lifecycle::Clock::now();
    std::string why;
    l.start(t0, why);
    l.sessionRunning(t0);
    l.probe(true, true, t0 + seconds(30));
    std::optional<Lifecycle::Change> c;
    CHECK(l.systemUiCrashed(c) == Lifecycle::Action::RestartSession && c->state == S::Stopping);
    CHECK(l.restartPending());
    c = l.sessionEnded("");
    CHECK(c && c->state == S::Starting);
    l.sessionRunning(t0 + seconds(40));
    CHECK(l.probe(true, true, t0 + seconds(60))->state == S::Degraded); // came back, but restarted once
    CHECK(l.systemUiCrashed(c) == Lifecycle::Action::None && l.state() == S::Degraded);
}

TEST("an unexpected end is a failure")
{
    Lifecycle l;
    std::string why;
    l.start(Lifecycle::Clock::now(), why);
    CHECK(l.sessionEnded("waydroid exited 1")->state == S::Failed);
}

TEST("app list and crash lines")
{
    const auto p = parseAppList("Name: Maps\npackageName: com.google.android.apps.maps\ncategories:\n\tandroid.intent.category.LAUNCHER\n"
                                "Name: Play Store\r\npackageName: com.android.vending\r\n");
    CHECK(p.size() == 2 && p[0].name == "com.google.android.apps.maps" && p[0].label == "Maps" && p[1].label == "Play Store");
    CHECK(isSystemUiCrash("E AndroidRuntime: FATAL EXCEPTION: main Process: com.android.systemui, PID: 812"));
    CHECK(isSystemUiCrash("E ActivityManager: ANR in com.android.systemui"));
    CHECK(!isSystemUiCrash("E AndroidRuntime: FATAL EXCEPTION: main Process: com.example"));
}

int main() { return check::run_all(); }
