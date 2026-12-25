// esca-androidd: the Android guest (Waydroid) on the ESCA desktop (SDD-81).
// D-Bus: vn.sparc.esca.Android1. Waydroid is driven through its commands,
// never patched (TC03); every command is a template in android.conf.
//
// Commands run on a worker thread (they take a second or more); the session
// and logcat are child processes; results come back to the loop.

#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include <esca/core/core.hpp>

#include "lifecycle.hpp"

using namespace esca;
using namespace esca::android;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

std::string replaceAll(std::string s, const std::string &from, const std::string &to)
{
    for (std::size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size())
        s.replace(at, from.size(), to);
    return s;
}

/// Runs `sh -c cmd`, returns (exit status, stdout); killed after `timeout`.
std::pair<int, std::string> run(const std::string &cmd, std::chrono::seconds timeout = std::chrono::seconds(20))
{
    int out[2];
    if (pipe2(out, O_CLOEXEC) < 0)
        return { -1, {} };
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(out[1], 1);
        const int devnull = ::open("/dev/null", O_RDWR);
        dup2(devnull, 0);
        setpgid(0, 0);
        execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
    ::close(out[1]);
    std::string text;
    const auto deadline = Clock::now() + timeout;
    for (;;) {
        pollfd p { out[0], POLLIN, 0 };
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) {
            ::kill(-pid, SIGKILL);
            break;
        }
        if (::poll(&p, 1, static_cast<int>(left)) <= 0)
            continue;
        char b[4096];
        const ssize_t n = ::read(out[0], b, sizeof b);
        if (n <= 0)
            break;
        text.append(b, static_cast<std::size_t>(n));
    }
    ::close(out[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return { WIFEXITED(st) ? WEXITSTATUS(st) : -1, text };
}

/// A long-running child (`sh -c cmd`) with its stdout on a pipe, or not.
struct Child {
    pid_t pid = -1;
    int out = -1;
    bool spawn(const std::string &cmd, bool capture)
    {
        int p[2] = { -1, -1 };
        if (capture && pipe2(p, O_CLOEXEC) < 0)
            return false;
        pid = fork();
        if (pid == 0) {
            if (capture)
                dup2(p[1], 1);
            const int devnull = ::open("/dev/null", O_RDWR);
            dup2(devnull, 0);
            if (!capture)
                dup2(devnull, 1);
            setpgid(0, 0);
            execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
            _exit(127);
        }
        if (capture) {
            ::close(p[1]);
            out = p[0];
            fcntl(out, F_SETFL, O_NONBLOCK);
        }
        return pid > 0;
    }
    /// Exit status once it ended, nothing while it runs.
    std::optional<int> reap()
    {
        if (pid <= 0)
            return std::nullopt;
        int st = 0;
        if (waitpid(pid, &st, WNOHANG) != pid)
            return std::nullopt;
        pid = -1;
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }
    void kill()
    {
        if (pid > 0) {
            ::kill(-pid, SIGTERM);
            waitpid(pid, nullptr, 0);
            pid = -1;
        }
        if (out >= 0)
            ::close(out);
        out = -1;
    }
};

class Worker {
public:
    Worker() : t_([this] { loop(); }) {}
    ~Worker()
    {
        {
            std::lock_guard<std::mutex> l(m_);
            quit_ = true;
        }
        cv_.notify_all();
        t_.join();
    }
    void post(std::function<void()> f)
    {
        {
            std::lock_guard<std::mutex> l(m_);
            q_.push_back(std::move(f));
        }
        cv_.notify_all();
    }

private:
    void loop()
    {
        for (;;) {
            std::function<void()> f;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [&] { return quit_ || !q_.empty(); });
                if (quit_)
                    return;
                f = std::move(q_.front());
                q_.pop_front();
            }
            f();
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> q_;
    bool quit_ = false;
    std::thread t_;
};

class LoopQueue {
public:
    LoopQueue() : fd_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}
    int fd() const { return fd_; }
    void post(std::function<void()> f)
    {
        {
            std::lock_guard<std::mutex> l(m_);
            q_.push_back(std::move(f));
        }
        const uint64_t one = 1;
        (void)!::write(fd_, &one, sizeof one);
    }
    void drain()
    {
        uint64_t v;
        (void)!::read(fd_, &v, sizeof v);
        std::deque<std::function<void()>> q;
        {
            std::lock_guard<std::mutex> l(m_);
            q.swap(q_);
        }
        for (auto &f : q)
            f();
    }

private:
    int fd_;
    std::mutex m_;
    std::deque<std::function<void()>> q_;
};

} // namespace

int main(int argc, char **argv)
try {
    Service svc({ "android", "vn.sparc.esca.Android1" }, argc, argv);
    const auto &cfg = svc.config();
    auto cmd = [&](const char *key, const char *fallback) { return cfg.get(std::string("commands.") + key, fallback); };
    const std::string cmdStart = cmd("session_start", "waydroid session start");
    const std::string cmdStop = cmd("session_stop", "waydroid session stop");
    const std::string cmdStatus = cmd("status", "waydroid status");
    const std::string cmdBooted = cmd("boot_completed", "waydroid prop get sys.boot_completed");
    const std::string cmdSystemUi = cmd("systemui", "waydroid shell pidof com.android.systemui");
    const std::string cmdLogcat = cmd("logcat", "waydroid logcat -b crash -b main");
    const std::string cmdLaunch = cmd("launch", "waydroid app launch %PKG%");
    const std::string cmdList = cmd("list", "waydroid app list");
    const std::string cmdLimits = cmd("limits", "systemctl set-property --runtime waydroid-container.service "
                                                "MemoryMax=%MEMORY_MAX% MemoryHigh=%MEMORY_HIGH% CPUWeight=%CPU_WEIGHT%");
    const std::string cmdAudio = cmd("audio", "");
    const std::string cgroup = cfg.get("limits.cgroup", "/sys/fs/cgroup/system.slice/waydroid-container.service");
    const std::string nodes = cfg.get("limits.config_nodes", "/var/lib/waydroid/lxc/waydroid/config_nodes");
    const std::string nodesLine = cfg.get("limits.cgroup_mount", "lxc.mount.entry = /sys/fs/cgroup sys/fs/cgroup none bind,create=dir,rw 0 0");
    const auto idleStop = std::chrono::minutes(cfg.getInt("timeouts.idle_stop_min", 30));

    Lifecycle life(std::chrono::seconds(cfg.getInt("timeouts.boot_s", 120)),
                   static_cast<unsigned>(cfg.getInt("recovery.systemui_restarts_per_boot", 1)));
    auto object = sdbus::createObject(svc.bus(), svc.objectPath());
    const auto iface = svc.interfaceName();
    LoopQueue loop;
    svc.watchFd(loop.fd(), EPOLLIN, [&](uint32_t) { loop.drain(); });
    Worker worker;
    Child session, logcat, audio;
    std::atomic<int> level { 0 };
    bool probing = false;
    Clock::time_point readySince {}, lastAndroid = Clock::now();
    bool androidInFront = false;
    uint64_t lastCpuUsec = 0;
    Clock::time_point lastCpuAt {};
    double cpuPct = 0;
    struct PendingLaunch {
        std::string pkg;
        std::shared_ptr<sdbus::Result<>> result;
    };
    std::vector<PendingLaunch> pending;

    auto emit = [&](const Lifecycle::Change &c) {
        ESCA_EVENT(log::Level::Info, "state", "%s%s%s", to_string(c.state), c.reason.empty() ? "" : ": ", c.reason.c_str());
        object->emitSignal("StateChanged").onInterface(iface).withArguments(std::string(to_string(c.state)), c.reason);
        svc.setState(c.state == Lifecycle::State::Failed ? ServiceState::Degraded : ServiceState::Ok,
                     c.state == Lifecycle::State::Failed ? "Android failed: " + c.reason : "");
    };
    auto changed = [&](const std::optional<Lifecycle::Change> &c) {
        if (c)
            emit(*c);
    };

    auto launchNow = [&](const PendingLaunch &p) {
        worker.post([&, p] {
            const auto [rc, out] = run(replaceAll(cmdLaunch, "%PKG%", p.pkg));
            loop.post([&, p, rc = rc, out = out] {
                if (rc != 0) {
                    p.result->returnError(sdbus::Error(sdbus::Error::Name { error::Unavailable }, "launch failed: " + out));
                    return;
                }
                lastAndroid = Clock::now();
                object->emitSignal("PackageLaunched").onInterface(iface).withArguments(p.pkg);
                p.result->returnResults();
            });
        });
    };
    auto failPending = [&](const std::string &why) {
        for (auto &p : pending)
            p.result->returnError(sdbus::Error(sdbus::Error::Name { error::Unavailable }, why));
        pending.clear();
    };

    std::thread logThread;
    auto stopLogcat = [&] {
        logcat.kill(); // EOF ends the reader
        if (logThread.joinable())
            logThread.join();
    };
    auto onCrashLine = [&] {
        std::optional<Lifecycle::Change> ch;
        const auto a = life.systemUiCrashed(ch);
        changed(ch);
        if (a == Lifecycle::Action::RestartSession) {
            logcat.kill();
            worker.post([&] { run(cmdStop); });
        }
    };
    std::function<void()> startLogcat = [&] {
        stopLogcat();
        if (!logcat.spawn(cmdLogcat, true))
            return;
        const int fd = dup(logcat.out);
        fcntl(fd, F_SETFL, 0);
        logThread = std::thread([&, fd] {
            std::string buf;
            char b[8192];
            ssize_t n;
            while ((n = ::read(fd, b, sizeof b)) > 0) {
                buf.append(b, static_cast<std::size_t>(n));
                std::size_t nl;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    if (isSystemUiCrash(buf.substr(0, nl)))
                        loop.post(onCrashLine);
                    buf.erase(0, nl + 1);
                }
            }
            ::close(fd);
        });
    };

    auto spawnSession = [&] {
        if (!session.spawn(cmdStart, false)) {
            changed(life.sessionEnded("cannot start the session"));
            return;
        }
        if (!cmdAudio.empty())
            audio.spawn(cmdAudio, false); // Android-only PipeWire into the loopback (FR06)
    };

    auto start = [&](std::string &why) -> bool {
        if (level >= 2) {
            why = "Android is stopped at protection level L2";
            return false;
        }
        if (!life.start(Clock::now(), why))
            return false;
        emit({ Lifecycle::State::Starting, "" });
        // Limits before the container starts (FR04): memory and CPU caps for
        // its cgroup, and a writable cgroup mount so lmkd can work.
        worker.post([&] {
            std::error_code ec;
            if (fs::exists(nodes, ec)) {
                std::ifstream in(nodes);
                const std::string text((std::istreambuf_iterator<char>(in)), {});
                if (text.find(nodesLine) == std::string::npos)
                    std::ofstream(nodes, std::ios::app) << nodesLine << "\n";
            }
            std::string l = replaceAll(cmdLimits, "%MEMORY_MAX%", cfg.get("limits.memory_max", "3G"));
            l = replaceAll(l, "%MEMORY_HIGH%", cfg.get("limits.memory_high", "2600M"));
            l = replaceAll(l, "%CPU_WEIGHT%", cfg.get("limits.cpu_weight", "50"));
            const auto [rc, out] = run(l);
            loop.post([&, rc = rc] {
                if (rc != 0)
                    ESCA_WARN("limits not applied (exit %d)", rc);
                spawnSession();
            });
        });
        return true;
    };
    auto stop = [&](const std::string &reason) {
        if (!life.stop(reason))
            return;
        emit({ Lifecycle::State::Stopping, reason });
        failPending("Android is stopping: " + reason);
        stopLogcat();
        worker.post([&] { run(cmdStop); });
    };

    // --- every second: session, boot probe, idle, usage ----------------------------
    svc.every(std::chrono::seconds(1), [&] {
        const auto now = Clock::now();
        if (const auto ended = session.reap()) {
            audio.kill();
            stopLogcat();
            const auto c = life.sessionEnded(*ended == 0 ? "" : "the session exited " + std::to_string(*ended));
            changed(c);
            if (c && c->state == Lifecycle::State::Starting) {
                spawnSession(); // the SystemUI restart (FR03)
            } else if (c && c->state == Lifecycle::State::Failed) {
                failPending(c->reason);
            }
        }
        const auto st = life.state();
        if ((st == Lifecycle::State::Starting || st == Lifecycle::State::Booting) && !probing) {
            probing = true;
            const bool booting = st == Lifecycle::State::Booting;
            worker.post([&, booting] {
                bool running = false, booted = false, ui = false;
                if (!booting)
                    running = run(cmdStatus).second.find("RUNNING") != std::string::npos;
                else {
                    const auto b = run(cmdBooted);
                    booted = b.first == 0 && b.second.find('1') != std::string::npos;
                    if (booted) {
                        const auto u = run(cmdSystemUi);
                        ui = u.first == 0 && u.second.find_first_of("0123456789") != std::string::npos;
                    }
                }
                loop.post([&, booting, running, booted, ui] {
                    probing = false;
                    const auto t = Clock::now();
                    if (!booting && running)
                        changed(life.sessionRunning(t));
                    const auto c = life.probe(booted, ui, t);
                    changed(c);
                    if (c && life.usable()) {
                        readySince = t;
                        lastAndroid = t;
                        // Crashes are watched from now on (FR03).
                        startLogcat();
                        for (const auto &p : pending)
                            launchNow(p);
                        pending.clear();
                    } else if (c && c->state == Lifecycle::State::Failed) {
                        failPending(c->reason);
                        stop("boot timeout");
                    }
                });
            });
        }
        // Stop when nothing Android is used for a while (FR07).
        if (life.usable() && idleStop.count() > 0 && !androidInFront && now - lastAndroid > idleStop)
            stop("idle for " + std::to_string(idleStop.count()) + " min");
        // CPU share of the container.
        std::ifstream cs(cgroup + "/cpu.stat");
        std::string k;
        uint64_t v = 0;
        while (cs >> k >> v)
            if (k == "usage_usec") {
                if (lastCpuUsec && now > lastCpuAt)
                    cpuPct = double(v - lastCpuUsec) / std::chrono::duration<double, std::micro>(now - lastCpuAt).count() * 100.0;
                lastCpuUsec = v;
                lastCpuAt = now;
                break;
            }
    });

    // Android first to go (BC01, FR05).
    LevelWatcher levels(svc.bus(), [&](int lv, int, const std::vector<std::string> &) {
        level = lv;
        if (lv >= 2)
            stop("level L" + std::to_string(lv));
    });
    auto appman = sdbus::createProxy(svc.bus(), sdbus::ServiceName { "vn.sparc.esca.AppManager1" }, sdbus::ObjectPath { "/vn/sparc/esca/AppManager1" });
    appman->uponSignal("ForegroundChanged").onInterface("vn.sparc.esca.AppManager1").call([&](const std::string &app) {
        androidInFront = app.rfind("android.", 0) == 0;
        if (androidInFront)
            lastAndroid = Clock::now();
    });

    object->addVTable(
        sdbus::registerMethod("GetState").implementedAs([&] { return std::make_tuple(std::string(to_string(life.state())), life.reason()); }),
        sdbus::registerMethod("Start").implementedAs([&] {
            std::string why;
            if (!start(why)) {
                if (why == "already running")
                    return;
                error::raise(level >= 2 ? error::Throttled : error::Busy, why);
            }
        }),
        sdbus::registerMethod("Stop").implementedAs([&](const std::string &reason) { stop(reason.empty() ? "requested" : reason); }),
        sdbus::registerMethod("Launch").implementedAs([&](sdbus::Result<> &&result, const std::string &pkg) {
            if (pkg.empty() || pkg.find_first_of(" ;&|$`'\"") != std::string::npos)
                error::raise(error::InvalidArgument, "not a package name");
            if (level >= 2)
                error::raise(error::Throttled, "Android is stopped at protection level L2");
            PendingLaunch p { pkg, std::make_shared<sdbus::Result<>>(std::move(result)) };
            if (life.usable()) {
                launchNow(p);
                return;
            }
            // Started on demand (FR01); launched once ready.
            std::string why;
            if (life.state() == Lifecycle::State::Stopped || life.state() == Lifecycle::State::Failed)
                if (!start(why))
                    error::raise(error::Unavailable, why);
            pending.push_back(p);
        }),
        sdbus::registerMethod("ListPackages").implementedAs([&](sdbus::Result<std::vector<sdbus::Struct<std::string, std::string>>> &&result) {
            if (!life.usable())
                error::raise(error::Unavailable, "Android is not running");
            auto r = std::make_shared<sdbus::Result<std::vector<sdbus::Struct<std::string, std::string>>>>(std::move(result));
            worker.post([&, r] {
                const auto [rc, out] = run(cmdList);
                loop.post([r, rc = rc, out = out] {
                    std::vector<sdbus::Struct<std::string, std::string>> list;
                    for (const auto &p : parseAppList(out))
                        list.emplace_back(p.name, p.label);
                    if (rc != 0)
                        r->returnError(sdbus::Error(sdbus::Error::Name { error::Unavailable }, "waydroid app list failed"));
                    else
                        r->returnResults(list);
                });
            });
        }),
        sdbus::registerMethod("GetUsage").implementedAs([&] {
            uint64_t mem = 0;
            std::ifstream(cgroup + "/memory.current") >> mem;
            const double up = life.usable() ? std::chrono::duration<double>(Clock::now() - readySince).count() : 0;
            return std::map<std::string, sdbus::Variant> { { "rss_mb", sdbus::Variant(static_cast<uint32_t>(mem >> 20)) },
                                                           { "cpu_pct", sdbus::Variant(cpuPct) },
                                                           { "uptime_s", sdbus::Variant(static_cast<uint32_t>(up)) } };
        }),
        sdbus::registerSignal("StateChanged").withParameters<std::string, std::string>(),
        sdbus::registerSignal("PackageLaunched").withParameters<std::string>())
        .forInterface(iface);

    const int r = svc.run();
    stopLogcat();
    audio.kill();
    if (session.pid > 0) {
        run(cmdStop, std::chrono::seconds(10));
        session.kill();
    }
    return r;
} catch (const std::exception &e) {
    std::fprintf(stderr, "esca-androidd: fatal: %s\n", e.what());
    return 1;
}
