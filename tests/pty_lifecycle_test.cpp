#include "shellstead/pty_session.hpp"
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
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

using namespace std::chrono_literals;
using shellstead::IPtyProcess;
using shellstead::PtySession;
using shellstead::SpawnOptions;

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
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
            if (!baseline.contains(fd) && ::fcntl(fd, F_GETFD) != -1) return 9; // NOLINT(cppcoreguidelines-pro-type-vararg)
        }
        std::this_thread::sleep_for(120ms);
        return 0;
    }
    ::signal(SIGHUP, SIG_IGN); ::signal(SIGTERM, SIG_IGN);
    std::array<int, 2> ready{-1, -1}; if (::pipe(ready.data()) < 0) return 2;
    auto leader = ::fork(); if (leader < 0) return 3;
    if (leader == 0) {
        ::close(ready[0]); ::setpgid(0, 0);
        if (mode == "leaderless") {
            auto child = ::fork(); if (child < 0) ::_exit(4);
            if (child > 0) ::_exit(0);
        }
        auto self = ::getpid();
        if (::write(ready[1], &self, sizeof(self)) != sizeof(self)) ::_exit(5);
        ::close(ready[1]);
        for (;;) ::pause();
    }
    ::close(ready[1]); ::setpgid(leader, leader);
    pid_t survivor = -1;
    if (::read(ready[0], &survivor, sizeof(survivor)) != sizeof(survivor)) return 6;
    ::close(ready[0]);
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
    std::string dir_tmpl = "/tmp/shellstead-pty-XXXXXX";
    require(::mkdtemp(dir_tmpl.data()) != nullptr, "mkdtemp failed");
    const std::string directory = dir_tmpl;
    auto marker = std::filesystem::path(directory) / "ready";
    pid_t survivor = -1, shell = -1;
    struct Cleanup {
        std::filesystem::path path; pid_t* survivor = nullptr; pid_t* shell = nullptr;
        Cleanup(std::filesystem::path p, pid_t& s, pid_t& sh) : path(std::move(p)), survivor(&s), shell(&sh) {}
        ~Cleanup() {
            if (*survivor > 0 && ::getsid(*survivor) == *shell) ::kill(*survivor, SIGKILL);
#ifdef __linux__
            if (*survivor > 0) while (::waitpid(*survivor, nullptr, 0) < 0 && errno == EINTR) {}
#endif
            std::filesystem::remove_all(path);
        }
        Cleanup(const Cleanup&) = delete;
        Cleanup& operator=(const Cleanup&) = delete;
        Cleanup(Cleanup&&) = delete;
        Cleanup& operator=(Cleanup&&) = delete;
    } cleanup{directory, survivor, shell};
    PtySession session;
    std::atomic<bool> exited = false;
    SpawnOptions options; options.cwd = directory; options.argv = {executable, "--fixture", mode, marker.string()};
    session.spawn(options, [&](int) { exited = true; });
    auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        std::ifstream input(marker); if ((input >> survivor >> shell) && survivor > 0) break;
        std::this_thread::sleep_for(10ms);
    }
    require(survivor > 0 && running(survivor), "foreground fixture was not ready");
    require(::getpgid(survivor) != shell, "fixture did not create a separate foreground group");
    if (mode == "parent-exits") {
        while (!exited && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(10ms);
        require(exited, "shell exit was not observed while a descendant kept the PTY open");
        require(running(survivor), "foreground did not survive shell exit");
    }
    auto start = std::chrono::steady_clock::now(); session.stop();
    require(std::chrono::steady_clock::now() - start < 2s, "owned process cleanup exceeded grace budget");
    deadline = std::chrono::steady_clock::now() + 2s;
    while (running(survivor) && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(10ms);
    require(!running(survivor), "SIGHUP-ignoring foreground survived teardown");
    errno = 0;
    require(::waitpid(shell, nullptr, WNOHANG) == -1 && errno == ECHILD, "PTY direct child was not reaped");
#ifdef __linux__
    require(::waitpid(survivor, nullptr, 0) == survivor, "subreaper did not reap orphan fixture descendant");
#endif
    survivor = -1; // Do not target a subsequently recycled PID from cleanup.
}

void concurrent_spawns_do_not_leak_fds(const std::string& executable) {
    std::string dir_tmpl = "/tmp/shellstead-pty-race-XXXXXX";
    require(::mkdtemp(dir_tmpl.data()) != nullptr, "mkdtemp failed");
    const std::string directory = dir_tmpl;
    struct DirGuard {
        std::filesystem::path dir;
        explicit DirGuard(std::filesystem::path value) noexcept : dir(std::move(value)) {}
        ~DirGuard() { std::filesystem::remove_all(dir); }
        DirGuard(const DirGuard&) = delete;
        DirGuard& operator=(const DirGuard&) = delete;
        DirGuard(DirGuard&&) = delete;
        DirGuard& operator=(DirGuard&&) = delete;
    } guard{directory};

    const auto baseline_path = std::filesystem::path(directory) / "baseline";
    {
        std::ofstream out(baseline_path);
        for (int fd = 3; fd < 512; ++fd) {
            if (::fcntl(fd, F_GETFD) != -1) out << fd << '\n'; // NOLINT(cppcoreguidelines-pro-type-vararg)
        }
    }
    const auto bad_script = std::filesystem::path(directory) / "bad.sh";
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
                if (std::chrono::steady_clock::now() - started > 500ms) {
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
        require(::prctl(PR_SET_CHILD_SUBREAPER, 1) == 0, "cannot enable fixture subreaping"); // NOLINT(cppcoreguidelines-pro-type-vararg)
#endif
        cancellation_precedes_join(); lifecycle_serializes_resize_stop(); backpressure_timeout_recovers();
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
