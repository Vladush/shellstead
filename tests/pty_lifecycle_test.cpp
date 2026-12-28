#include "shellstead/pty_session.hpp"
#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include "../src/posix_util.hpp"
#include <array>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <set>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace std::chrono_literals;
using shellstead::IPtyProcess;
using shellstead::PtySession;
using shellstead::SpawnOptions;

namespace {
using shellstead::test::eventually;
using shellstead::test::require;
using shellstead::test::ScopeExit;
using shellstead::test::TemporaryDirectory;
struct State {
    std::mutex mutex;
    std::condition_variable changed;
    bool writing = false, cancelled = false, write_left = false, invalid_stop = false;
    bool resizing = false, release_resize = false, stopped = false;
};
class BlockedProcess final : public IPtyProcess {
public:
    explicit BlockedProcess(std::shared_ptr<State> state) : state_(std::move(state)) {}
    void spawn(const SpawnOptions&, Output output, Exit) override { output_ = std::move(output); }
    shellstead::PtyWriteResult write(std::string_view) override {
        std::unique_lock lock(state_->mutex);
        state_->writing = true; state_->changed.notify_all();
        // A deadline also keeps a broken cancellation implementation from hanging
        // this fixture forever; the assertion below rejects that old timeout path.
        state_->changed.wait_for(lock, 5s, [&] { return state_->cancelled; });
        state_->write_left = true;
        return {state_->cancelled ? shellstead::PtyWriteStatus::Cancelled : shellstead::PtyWriteStatus::TimedOut, 0};
    }
    void resize(std::uint16_t, std::uint16_t) override {
        // Synchronous output exercises the VT lock ordering used by ConPTY.
        output_("resizing\r\n");
        std::unique_lock lock(state_->mutex);
        state_->resizing = true; state_->changed.notify_all();
        state_->changed.wait_for(lock, 5s, [&] { return state_->release_resize; });
    }
    void cancel_io() noexcept override {
        std::scoped_lock lock(state_->mutex);
        state_->cancelled = true; state_->changed.notify_all();
    }
    void stop() noexcept override {
        std::scoped_lock lock(state_->mutex);
        state_->invalid_stop |= state_->writing && !state_->write_left;
        state_->stopped = true;
    }
private:
    std::shared_ptr<State> state_;
    Output output_;
};

void cancellation_precedes_join() {
    auto state = std::make_shared<State>();
    PtySession session(std::make_unique<BlockedProcess>(state));
    session.spawn({});
    require(session.write_input("blocked input"), "input was not accepted");
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 2s, [&] { return state->writing; }), "writer did not enter");
    }
    auto start = std::chrono::steady_clock::now();
    session.stop();
    require(std::chrono::steady_clock::now() - start < 1s, "stop waited for the old input timeout");
    require(state->cancelled && state->write_left && state->stopped && !state->invalid_stop,
        "stop released backend resources before cancelling and joining input");
    require(!session.write_input("late input"), "stopped session accepted input");
    session.stop();
}

void lifecycle_serializes_resize_stop() {
    auto state = std::make_shared<State>();
    PtySession session(std::make_unique<BlockedProcess>(state)); session.spawn({});
    auto resize = std::async(std::launch::async, [&] { session.resize(100, 40); });
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 2s, [&] { return state->resizing; }), "resize deadlocked on VT output");
    }
    auto stop = std::async(std::launch::async, [&] { session.stop(); });
    require(stop.wait_for(30ms) == std::future_status::timeout, "stop overlapped an active backend resize");
    {
        std::scoped_lock lock(state->mutex);
        require(!state->stopped, "backend was destroyed during resize");
        state->release_resize = true; state->changed.notify_all();
    }
    require(resize.wait_for(2s) == std::future_status::ready, "resize did not finish"); resize.get();
    require(stop.wait_for(2s) == std::future_status::ready, "stop did not finish after resize"); stop.get();
    session.resize(80, 24); // Does not reuse the stopped backend.
}

void backpressure_timeout_recovers() {
    class SlowOnceProcess final : public IPtyProcess {
    public:
        void spawn(const SpawnOptions&, Output, Exit) override {}
        shellstead::PtyWriteResult write(std::string_view bytes) override {
            std::scoped_lock lock(mutex_);
            if (attempts_++ == 0 && bytes.size() > 3) {
                received_.append(bytes.substr(0, 3));
                return {shellstead::PtyWriteStatus::TimedOut, 3};
            }
            received_.append(bytes);
            if (received_ == expected_) cv_.notify_all();
            return {shellstead::PtyWriteStatus::Ok, bytes.size()};
        }
        void resize(std::uint16_t cols, std::uint16_t rows) override {
            std::scoped_lock lock(mutex_);
            resized_cols_ = cols;
            resized_rows_ = rows;
        }
        void cancel_io() noexcept override {}
        void stop() noexcept override {}
        bool wait_received(const std::string& target) {
            std::unique_lock lock(mutex_);
            return cv_.wait_for(lock, 2s, [&] { return received_ == target; });
        }
        std::pair<std::uint16_t, std::uint16_t> last_resize() {
            std::scoped_lock lock(mutex_);
            return {resized_cols_, resized_rows_};
        }
    private:
        const std::string expected_ = "hello-backpressure";
        std::mutex mutex_;
        std::condition_variable cv_;
        int attempts_ = 0;
        std::string received_;
        std::uint16_t resized_cols_ = 0, resized_rows_ = 0;
    };
    auto backend = std::make_unique<SlowOnceProcess>();
    auto* raw = backend.get();
    PtySession session(std::move(backend));
    session.spawn({});
    require(session.write_input("hello-backpressure"), "initial chunk accepted");
    require(raw->wait_received("hello-backpressure"), "writer dropped chunk or progress on transient backpressure");
    session.resize(110, 45);
    const auto [cols, rows] = raw->last_resize();
    require(cols == 110 && rows == 45, "resize failed after transient write backpressure");
    session.stop();
}

#ifndef _WIN32
int fixture(const std::string& mode, const char* path) {
    if (mode == "sleep-brief") {
        std::set<int> baseline;
        std::ifstream input(path);
        int open_fd = -1;
        while (input >> open_fd) baseline.insert(open_fd);
        for (int fd = 3; fd < 512; ++fd) {
            if (!baseline.contains(fd) && shellstead::posix::fcntl_getfd(fd) != -1) return 9;
        }
        std::this_thread::sleep_for(120ms);
        return 0;
    }
    ::signal(SIGHUP, SIG_IGN); ::signal(SIGTERM, SIG_IGN);
    std::array<int, 2> raw_ready{-1, -1}; if (::pipe(raw_ready.data()) < 0) return 2;
    shellstead::UniqueFd ready_read(raw_ready[0]);
    shellstead::UniqueFd ready_write(raw_ready[1]);
    auto leader = ::fork(); if (leader < 0) return 3;
    if (leader == 0) {
        ready_read.reset(); ::setpgid(0, 0);
        if (mode == "leaderless") {
            auto child = ::fork(); if (child < 0) ::_exit(4);
            if (child > 0) ::_exit(0);
        }
        auto self = ::getpid();
        if (::write(ready_write.get(), &self, sizeof(self)) != sizeof(self)) ::_exit(5);
        ready_write.reset();
        for (;;) ::pause();
    }
    ready_write.reset(); ::setpgid(leader, leader);
    pid_t survivor = -1;
    if (::read(ready_read.get(), &survivor, sizeof(survivor)) != sizeof(survivor)) return 6;
    ready_read.reset();
    if (::tcsetpgrp(STDIN_FILENO, leader) < 0) return 7;
    if (mode == "leaderless") while (::waitpid(leader, nullptr, 0) < 0 && errno == EINTR) {}
    {
        std::ofstream output(path);
        output << survivor << ' ' << ::getpid() << '\n'; output.flush();
    }
    if (mode == "parent-exits") return 0;
    for (;;) ::pause();
}

bool running(pid_t pid) {
#ifdef __linux__
    std::ifstream file("/proc/" + std::to_string(pid) + "/stat"); std::string line;
    if (!std::getline(file, line)) return false;
    auto end = line.rfind(')');
    return end != std::string::npos && line.at(end + 2) != 'Z' && line.at(end + 2) != 'X';
#else
    return ::kill(pid, 0) == 0 || errno == EPERM;
#endif
}
void owned_foreground_cleanup(const std::string& executable, const std::string& mode) {
    TemporaryDirectory temp("shellstead-pty-");
    const std::string directory = temp.path.string();
    auto marker = temp.path / "ready";
    pid_t survivor = -1, shell = -1;
    const ScopeExit cleanup([&] {
        if (survivor > 0 && ::getsid(survivor) == shell) ::kill(survivor, SIGKILL);
#ifdef __linux__
        if (survivor > 0) while (::waitpid(survivor, nullptr, 0) < 0 && errno == EINTR) {}
#endif
    });
    PtySession session;
    std::atomic<bool> exited = false;
    SpawnOptions options; options.cwd = directory; options.argv = {executable, "--fixture", mode, marker.string()};
    session.spawn(options, [&](int) { exited = true; });
    eventually([&] {
        std::ifstream input(marker);
        return bool(input >> survivor >> shell) && survivor > 0;
    }, "foreground fixture was not ready", 3s, 10ms);
    require(survivor > 0 && running(survivor), "foreground fixture was not ready");
    require(::getpgid(survivor) != shell, "fixture did not create a separate foreground group");
    if (mode == "parent-exits") {
        eventually([&] { return exited.load(); }, "shell exit was not observed while a descendant kept the PTY open", 3s, 10ms);
        require(running(survivor), "foreground did not survive shell exit");
    }
    auto start = std::chrono::steady_clock::now(); session.stop();
    require(std::chrono::steady_clock::now() - start < 2s, "owned process cleanup exceeded grace budget");
    eventually([&] { return !running(survivor); }, "SIGHUP-ignoring foreground survived teardown", 2s, 10ms);
    errno = 0;
    require(::waitpid(shell, nullptr, WNOHANG) == -1 && errno == ECHILD, "PTY direct child was not reaped");
#ifdef __linux__
    require(::waitpid(survivor, nullptr, 0) == survivor, "subreaper did not reap orphan fixture descendant");
#endif
    survivor = -1; // Do not target a subsequently recycled PID from cleanup.
}

void concurrent_spawns_do_not_leak_fds(const std::string& executable) {
    const TemporaryDirectory temp("shellstead-pty-race-");
    const auto directory = shellstead::fs_string(temp.path);

    const auto baseline_path = temp.path / "baseline";
    {
        std::ofstream out(baseline_path);
        for (int fd = 3; fd < 512; ++fd) {
            if (shellstead::posix::fcntl_getfd(fd) != -1) out << fd << '\n';
        }
    }
    const auto bad_script = temp.path / "bad.sh";
    {
        std::ofstream out(bad_script);
        out << "#!/nonexistent-shellstead-interp\n";
    }
    ::chmod(bad_script.c_str(), 0700);

    std::atomic<bool> failed{false};
    std::mutex error_mutex;
    std::string first_error;
    auto record_error = [&](const std::string& message) {
        failed = true;
        std::scoped_lock lock(error_mutex);
        if (first_error.empty()) first_error = message;
    };

    std::vector<std::jthread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int round = 0; round < 6 && !failed; ++round) {
                try {
                    PtySession session;
                    std::mutex exit_mutex;
                    std::condition_variable exit_cv;
                    bool exited = false;
                    int exit_code = -1;
                    SpawnOptions options;
                    options.cwd = directory;
                    options.argv = {executable, "--fixture", "sleep-brief", baseline_path.string()};
                    session.spawn(options, [&](int code) {
                        std::scoped_lock lock(exit_mutex);
                        exit_code = code;
                        exited = true;
                        exit_cv.notify_all();
                    });
                    {
                        std::unique_lock lock(exit_mutex);
                        if (!exit_cv.wait_for(lock, 4s, [&] { return exited; })) {
                            record_error("concurrent child did not exit in time");
                        } else if (exit_code != 0) {
                            record_error("concurrent child inherited unexpected FD (exit code " +
                                std::to_string(exit_code) + ")");
                        }
                    }
                    session.stop();
                } catch (const std::exception& e) {
                    record_error(std::string("sibling spawn failed: ") + e.what());
                }
            }
        });
        threads.emplace_back([&] {
            for (int round = 0; round < 12 && !failed; ++round) {
                auto started = std::chrono::steady_clock::now();
                PtySession session;
                SpawnOptions options;
                options.cwd = directory;
                options.argv = {bad_script.string()};
                bool threw = false;
                try {
                    session.spawn(options);
                } catch (const std::runtime_error&) {
                    threw = true;
                }
                if (!threw) {
                    record_error("failing execve spawn unexpectedly succeeded");
                    break;
                }
                // A genuinely leaked pipe blocks until a sibling child execs or
                // exits; that is effectively unbounded. A loaded hosted macOS
                // runner can otherwise spend >500 ms scheduling the siblings.
                if (std::chrono::steady_clock::now() - started > 5s) {
                    record_error("failing spawn waited on a leaked error pipe held by a sibling child");
                    break;
                }
            }
        });
    }
    for (auto& thread : threads) thread.join();
    require(!failed, first_error.c_str());
}
#endif

void spawn_validation_and_failed_queue_reset() {
    class ThrowOnSecondSpawnPty final : public IPtyProcess {
    public:
        void spawn(const SpawnOptions&, Output, Exit) override {
            if (fail_) throw std::runtime_error("simulated spawn failure");
        }
        shellstead::PtyWriteResult write(std::string_view bytes) override {
            std::scoped_lock lock(mutex_);
            written_.append(bytes);
            if (!written_.empty()) cv_.notify_all();
            return {shellstead::PtyWriteStatus::Ok, bytes.size()};
        }
        void resize(std::uint16_t, std::uint16_t) override {}
        void cancel_io() noexcept override {}
        void stop() noexcept override {}
        void set_fail(bool value) { fail_ = value; }
        std::string wait_written() {
            std::unique_lock lock(mutex_);
            cv_.wait_for(lock, 2s, [&] { return !written_.empty(); });
            return written_;
        }
    private:
        bool fail_ = true;
        std::mutex mutex_;
        std::condition_variable cv_;
        std::string written_;
    };

    // M10: failed spawn must clear queued bytes so retry does not replay stale input.
    auto mock = std::make_unique<ThrowOnSecondSpawnPty>();
    auto* raw = mock.get();
    PtySession retry_session(std::move(mock));
    bool threw = false;
    try { retry_session.spawn({}); } catch (const std::exception&) { threw = true; }
    require(threw, "simulated spawn failure did not throw");
    require(!retry_session.write_input("stale"), "failed spawn session accepted input");
    raw->set_fail(false);
    retry_session.spawn({});
    require(retry_session.write_input("fresh"), "retry spawn rejected fresh input");
    require(raw->wait_written() == "fresh", "retry spawn sent unexpected bytes");
    retry_session.stop();

    // H7 & L7: Reject NUL in argv/cwd/env, empty or '=' env keys, and invalid codepoints.
    auto expect_spawn_throws = [](const SpawnOptions& opts, const char* label) {
        PtySession s;
        bool rejected = false;
        try { s.spawn(opts); } catch (const std::exception&) { rejected = true; }
        require(rejected, label);
    };
    SpawnOptions bad_argv;
    bad_argv.argv = {std::string("sh\0bad", 6)};
    expect_spawn_throws(bad_argv, "argv with NUL byte must be rejected");
    SpawnOptions bad_cwd;
    bad_cwd.argv = {"sh"};
    bad_cwd.cwd = std::string("/tmp\0bad", 8);
    expect_spawn_throws(bad_cwd, "cwd with NUL byte must be rejected");
    SpawnOptions bad_env_eq;
    bad_env_eq.argv = {"sh"};
    bad_env_eq.environment["BAD=KEY"] = "val";
    expect_spawn_throws(bad_env_eq, "env key containing '=' must be rejected");
    SpawnOptions bad_env_empty;
    bad_env_empty.argv = {"sh"};
    bad_env_empty.environment[""] = "val";
    expect_spawn_throws(bad_env_empty, "empty env key must be rejected");

    PtySession key_session;
    bool bad_cp = false;
    try { std::ignore = key_session.key_input({{"key", "A"}, {"codepoint", -1}}); }
    catch (const std::exception&) { bad_cp = true; }
    require(bad_cp, "negative codepoint must be rejected");
    for (const auto& bad_key : {
             shellstead::Json{{"action", 4294967297LL}},
             shellstead::Json{{"action", shellstead::Json::parse("9223372036854775808")}},
             shellstead::Json{{"mods", 4294967296LL}},
             shellstead::Json{{"codepoint", shellstead::Json::parse("18446744073709551615")}}}) {
        bool rejected = false;
        try { std::ignore = key_session.key_input(bad_key); } catch (const std::exception&) { rejected = true; }
        require(rejected, "64-bit integer narrowing in key_input must be rejected");
    }

    // Dynamic OSC 11 default color change and spawn() resize before output must refresh frame.
    class DynamicColorMockPty final : public IPtyProcess {
    public:
        void spawn(const SpawnOptions&, Output out, Exit) override { out_ = std::move(out); }
        shellstead::PtyWriteResult write(std::string_view bytes) override { return {shellstead::PtyWriteStatus::Ok, bytes.size()}; }
        void resize(std::uint16_t, std::uint16_t) override {}
        void cancel_io() noexcept override {}
        void stop() noexcept override {}
        void push(std::string_view bytes) const { if (out_) out_(bytes); }
    private:
        Output out_;
    };
    auto color_mock = std::make_unique<DynamicColorMockPty>();
    auto* raw_color = color_mock.get();
    PtySession frame_session(std::move(color_mock));
    frame_session.set_theme(false);
    const auto pre_frame = frame_session.frame(0, PtySession::FrameFormat::Runs);
    require(pre_frame.at("rows") == 24 && pre_frame.at("lines").size() == 24, "initial frame baseline");
    SpawnOptions resized_opts;
    resized_opts.cols = 100;
    resized_opts.rows = 30;
    frame_session.spawn(resized_opts);
    const auto post_spawn_frame = frame_session.frame(pre_frame.at("revision").get<std::uint64_t>(), PtySession::FrameFormat::Runs);
    require(post_spawn_frame.at("cols") == 100 && post_spawn_frame.at("rows") == 30 && post_spawn_frame.at("lines").size() == 30,
            "spawn resize must bump revision and refresh all rows");
    require(frame_session.write_input(""), "empty write_input should be a no-op returning true");
    const auto base_rev = post_spawn_frame.at("revision").get<std::uint64_t>();
    raw_color->push("\x1b]11;#002244\x07");
    const auto osc_frame = frame_session.frame(base_rev, PtySession::FrameFormat::Runs);
    require(osc_frame.at("defaultBg") == 0x002244U && osc_frame.at("lines").size() == 30,
            "OSC 11 default background change must invalidate and resend rows");
    frame_session.stop();
}

// --- semantic wheel routing (Amended Approach A) ---------------------------
// Drives PtySession::wheel_input against synthetic VT mode state and inspects
// the bytes the daemon would enqueue. Golden vectors pin direction, formats,
// modifiers, fractional-DPR bounds, the exited-pane split, and batch writes.
class WheelMockPty final : public IPtyProcess {
public:
    void spawn(const SpawnOptions&, Output out, Exit) override { out_ = std::move(out); }
    shellstead::PtyWriteResult write(std::string_view bytes) override {
        std::scoped_lock lock(mutex_);
        ++write_calls_;
        written_.append(bytes);
        changed_.notify_all();
        return {shellstead::PtyWriteStatus::Ok, bytes.size()};
    }
    void resize(std::uint16_t, std::uint16_t) override {}
    void cancel_io() noexcept override {}
    void stop() noexcept override {}
    void push(std::string_view bytes) const { if (out_) out_(bytes); }
    bool wait_for(std::string_view needle) {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, 2s, [&] {
            return written_.find(needle) != std::string::npos;
        });
    }
    int write_calls() {
        std::scoped_lock lock(mutex_);
        return write_calls_;
    }
    std::string bytes() {
        std::scoped_lock lock(mutex_);
        return written_;
    }
    std::size_t occurrences(std::string_view needle) {
        std::scoped_lock lock(mutex_);
        std::size_t hits = 0;
        for (auto pos = written_.find(needle); pos != std::string::npos;
             pos = written_.find(needle, pos + needle.size())) {
            ++hits;
        }
        return hits;
    }
private:
    Output out_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::string written_;
    int write_calls_ = 0;
};

struct WheelFixture {
    std::unique_ptr<PtySession> session;
    WheelMockPty* raw = nullptr;
};

WheelFixture wheel_fixture() {
    auto mock = std::make_unique<WheelMockPty>();
    auto* raw = mock.get();
    auto session = std::make_unique<PtySession>(std::move(mock));
    session->spawn({});
    return {std::move(session), raw};
}

shellstead::Json wheel_args(int rows) {
    return {{"rows", rows}, {"x", 0}, {"y", 0}, {"cellWidth", 8}, {"cellHeight", 18}};
}
shellstead::Json wheel_args(int rows, double x, double y, double cell_width, double cell_height,
                            int mods = 0) {
    return {{"rows", rows}, {"x", x}, {"y", y}, {"cellWidth", cell_width},
            {"cellHeight", cell_height}, {"mods", mods}};
}

// Asserts one single write for a writing route and returns the exact bytes.
std::string wheel_bytes(WheelFixture& f, const shellstead::Json& args, std::string_view route) {
    const auto result = f.session->wheel_input(args);
    require(result.ok && result.route == std::string(route), "unexpected wheel route: got " + result.route);
    require(f.raw->wait_for("\x1b"), "wheel route produced no bytes");
    require(f.raw->write_calls() == 1, "writing route must enqueue exactly one write");
    return f.raw->bytes();
}

// Asserts a route that must not write any PTY input.
void wheel_no_write(WheelFixture& f, const shellstead::Json& args, std::string_view route,
                    bool pane_alive = true) {
    const auto result = pane_alive ? f.session->wheel_input(args)
                                   : f.session->wheel_input(args, false);
    require(result.ok && result.route == std::string(route), "unexpected no-write route: got " + result.route);
    require(f.raw->write_calls() == 0, "no-write route must not enqueue input");
}

void wheel_routing_vectors() {
    // Direction-sign golden vectors (wheel-up is negative rows).
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        require(wheel_bytes(f, wheel_args(-1), "mouse") == "\x1b[<64;1;1M", "wheel-up SGR 64");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        require(wheel_bytes(f, wheel_args(1), "mouse") == "\x1b[<65;1;1M", "wheel-down SGR 65");
    }
    // Tracking modes 1000/1002/1003 all report to the app.
    for (const char* mode : {"1000", "1002", "1003"}) {
        auto f = wheel_fixture();
        f.raw->push(std::string("\x1b[?1049h\x1b[?") + mode + "h\x1b[?1006h");
        require(wheel_bytes(f, wheel_args(-1), "mouse") == "\x1b[<64;1;1M",
                std::string("tracking ") + mode + " SGR bytes");
    }
    // Mouse tracking on the primary screen still routes to the app.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h\x1b[?1006h");
        require(wheel_bytes(f, wheel_args(-1), "mouse") == "\x1b[<64;1;1M", "primary tracking SGR");
    }
    // Exact format vectors.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h");
        require(wheel_bytes(f, wheel_args(-1), "mouse") == "\x1b[M`!!", "X10 wheel-up bytes");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h");
        require(wheel_bytes(f, wheel_args(1), "mouse") == "\x1b[Ma!!", "X10 wheel-down bytes");
    }
    {
        auto f = wheel_fixture();
        f.session->resize(120, 30);
        f.raw->push("\x1b[?1000h\x1b[?1005h");
        require(wheel_bytes(f, wheel_args(-1, 800, 0, 8, 18), "mouse") == "\x1b[M`\xC2\x85!",
                "1005 UTF-8 multi-byte coordinates");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h\x1b[?1015h");
        require(wheel_bytes(f, wheel_args(-1), "mouse") == "\x1b[96;1;1M", "1015 URXVT bytes");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h\x1b[?1015h");
        require(wheel_bytes(f, wheel_args(1), "mouse") == "\x1b[97;1;1M", "1015 wheel-down bytes");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h\x1b[?1016h");
        require(wheel_bytes(f, wheel_args(-1, 16, 36, 8, 18), "mouse") == "\x1b[<64;16;36M",
                "1016 SGR-Pixels device pixels");
    }
    // Alt screen 1047/1049 + 1007 default -> arrows; DECCKM changes the sequence.
    for (const char* alt : {"1047", "1049"}) {
        auto f = wheel_fixture();
        f.raw->push(std::string("\x1b[?") + alt + "h");
        require(wheel_bytes(f, wheel_args(-1), "alt_scroll") == "\x1b[A", "normal cursor up");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1h");
        require(wheel_bytes(f, wheel_args(-1), "alt_scroll") == "\x1bOA", "DECCKM wheel-up");
    }
    // Ctrl/Alt/Super must not alter the plain alt-scroll arrow (Ghostty parity).
    for (int mods : {2, 4, 8}) {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h");
        require(wheel_bytes(f, wheel_args(-1, 0, 0, 8, 18, mods), "alt_scroll") == "\x1b[A",
                "modifier must not alter alt-scroll arrow");
    }
    // Kitty keyboard flags keep the daemon key-encoder path but still emit the arrow.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[>1u");
        require(wheel_bytes(f, wheel_args(-1), "alt_scroll") == "\x1b[A", "Kitty alt-scroll bytes");
    }
    // Shift override -> viewport with no input on primary/alt/mouse tracking.
    for (const char* modes : {"", "\x1b[?1049h", "\x1b[?1049h\x1b[?1000h\x1b[?1006h"}) {
        auto f = wheel_fixture();
        if (*modes) f.raw->push(modes);
        wheel_no_write(f, wheel_args(-1, 0, 0, 8, 18, 1), "viewport");
    }
    // rows 0 -> none; primary screen and 1007-off -> viewport.
    {
        auto f = wheel_fixture();
        wheel_no_write(f, {{"rows", 0}}, "none");
        wheel_no_write(f, {{"rows", -1}}, "viewport");
        f.raw->push("\x1b[?1049h\x1b[?1007l");
        wheel_no_write(f, {{"rows", -1}}, "viewport");
    }
    // X10 tracking cannot report wheel buttons: clean fallthrough, not encoding_failed.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?9h");
        wheel_no_write(f, wheel_args(-1), "viewport");
    }
    {
        // X10 reports no wheel-button state; the route must fall through cleanly
        // (viewport or alt_scroll) instead of surfacing encoding_failed.
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?9h");
        const auto result = f.session->wheel_input(wheel_args(-1));
        require(result.ok && result.code.empty() && result.route != "mouse",
                "?9h wheel must fall through, not mouse/encoding_failed");
        require(result.route == "viewport" || result.route == "alt_scroll",
                "?9h fallthrough must be viewport or alt_scroll");
        if (result.route == "viewport") require(f.raw->write_calls() == 0, "?9h viewport must not write");
        else require(f.raw->write_calls() == 1, "?9h alt_scroll must write once");
    }
    // Missing geometry under mouse tracking is a domain error, not a mis-encode.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        const auto result = f.session->wheel_input({{"rows", -1}});
        require(!result.ok && result.code == "geometry_required", "geometry_required");
        require(f.raw->write_calls() == 0, "geometry_required must not write");
    }
    // Missing geometry is fine on non-encoding routes.
    {
        auto f = wheel_fixture();
        require(f.session->wheel_input({{"rows", -1}}).route == "viewport", "viewport no geometry");
        f.raw->push("\x1b[?1049h");
        require(f.session->wheel_input({{"rows", -1}}).route == "alt_scroll", "alt_scroll no geometry");
    }
    // Burst: rows -3 is three reports in exactly one write.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        const auto result = f.session->wheel_input(wheel_args(-3));
        require(result.ok && result.route == "mouse" && result.rows == -3, "burst route/rows");
        require(f.raw->wait_for("\x1b[<64;"), "burst produced no bytes");
        require(f.raw->write_calls() == 1, "burst must be one write");
        require(f.raw->occurrences("\x1b[<64;") == 3, "rows -3 must emit three reports");
    }
    // Accepted bounds: rows 256 in one write; mods 63 (includes Shift) -> viewport;
    // mods 62 (all non-Shift bits) still routes to the mouse encoder.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        const auto result = f.session->wheel_input(wheel_args(256));
        require(result.ok && result.route == "mouse" && result.rows == 256, "rows 256");
        require(f.raw->wait_for("\x1b[<65;"), "rows 256 produced no bytes");
        require(f.raw->write_calls() == 1, "rows 256 must be one write");
        require(f.raw->occurrences("\x1b[<65;") == 256, "rows 256 must emit 256 reports");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        const auto result = f.session->wheel_input(wheel_args(-256));
        require(result.ok && result.route == "mouse" && result.rows == -256, "rows -256");
        require(f.raw->wait_for("\x1b[<64;"), "rows -256 produced no bytes");
        require(f.raw->write_calls() == 1, "rows -256 must be one write");
        require(f.raw->occurrences("\x1b[<64;") == 256, "rows -256 must emit 256 reports");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        wheel_no_write(f, wheel_args(-1, 0, 0, 8, 18, 63), "viewport");
        const auto result = f.session->wheel_input(wheel_args(-1, 0, 0, 8, 18, 62));
        require(result.ok && result.route == "mouse", "mods 62 accepted");
        require(f.raw->wait_for("\x1b[<"), "mods 62 produced no bytes");
    }
    // Fractional DPR: cell formats clamp inside the grid; 1016 keeps raw pixels.
    for (double cell_width : {9.4, 11.25}) {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h\x1b[?1006h");
        const auto result = f.session->wheel_input(wheel_args(-1, 751, 18, cell_width, 18.0));
        require(result.ok && result.route == "mouse", "fractional SGR route");
        require(f.raw->wait_for("\x1b[<64;"), "fractional SGR produced no bytes");
        const auto bytes = f.raw->bytes();
        const auto marker = bytes.find("64;");
        require(marker != std::string::npos, "fractional SGR framing");
        const int column = std::stoi(bytes.substr(marker + 3));
        require(column >= 1 && column <= 80, "fractional SGR column must stay within 80");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1000h\x1b[?1016h");
        require(wheel_bytes(f, wheel_args(-1, 751, 18, 9.4, 18.0), "mouse") == "\x1b[<64;751;18M",
                "1016 fractional must keep raw device pixels");
    }
    // C-2 exited-pane split: viewport stays available; PTY-write routes do not.
    {
        auto f = wheel_fixture();
        wheel_no_write(f, {{"rows", -1}}, "viewport", false);
        wheel_no_write(f, {{"rows", 0}}, "none", false);
        f.raw->push("\x1b[?1049h");
        const auto alt = f.session->wheel_input({{"rows", -1}}, false);
        require(!alt.ok && alt.code == "pane_unavailable", "exited alt_scroll pane_unavailable");
        require(f.raw->write_calls() == 0, "exited alt_scroll must not write");
    }
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        const auto mouse = f.session->wheel_input(wheel_args(-1), false);
        require(!mouse.ok && mouse.code == "pane_unavailable", "exited mouse pane_unavailable");
        require(f.raw->write_calls() == 0, "exited mouse must not write");
    }
    // write_input failure (stopped writer) -> pane_unavailable, no bytes.
    {
        auto f = wheel_fixture();
        f.raw->push("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        f.session->stop();
        const auto result = f.session->wheel_input(wheel_args(-1));
        require(!result.ok && result.code == "pane_unavailable", "stopped session pane_unavailable");
        require(f.raw->write_calls() == 0, "stopped session must not write");
    }
}
void noop_resize_does_not_bump_revision() {
    auto state = std::make_shared<State>();
    PtySession session(std::make_unique<BlockedProcess>(state));
    SpawnOptions opts;
    opts.cols = 80;
    opts.rows = 24;
    session.spawn(opts);
    const auto rev_before = session.revision();
    session.resize(80, 24);
    require(session.revision() == rev_before, "same-size resize must not bump revision");
    require(!state->resizing, "same-size resize must not call backend resize");
    session.stop();
}

}


int main(int argc, char** argv) {
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
#ifndef _WIN32
    if (argc == 4 && std::string(args[1]) == "--fixture") return fixture(args[2], args[3]);
#endif
    try {
#ifdef __linux__
        // Reap deliberately orphaned fixture children ourselves, including in
        // containers whose PID 1 does not run a normal init reaper.
        require(shellstead::posix::prctl_set_child_subreaper() == 0, "cannot enable fixture subreaping");
#endif
        cancellation_precedes_join(); lifecycle_serializes_resize_stop(); backpressure_timeout_recovers();
        spawn_validation_and_failed_queue_reset();
        noop_resize_does_not_bump_revision();
        wheel_routing_vectors();
#ifndef _WIN32
        const auto executable = std::filesystem::absolute(args[0]).string();
        owned_foreground_cleanup(executable, "foreground");
        owned_foreground_cleanup(executable, "parent-exits");
        owned_foreground_cleanup(executable, "leaderless");
        concurrent_spawns_do_not_leak_fds(executable);
#endif
        std::cout << "PTY lifecycle checks passed\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
