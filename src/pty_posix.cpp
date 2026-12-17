#ifndef _WIN32
#include "shellstead/pty_session.hpp"
#include "posix_util.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <ranges>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <tuple>
#include <unistd.h>
#include <utility>
#ifdef __APPLE__
#include <util.h>
#include <crt_externs.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#else
#include <pty.h>
#endif

namespace shellstead {
namespace {
std::runtime_error os_error(const char* what) {
    return std::runtime_error(std::string(what) + ": " + std::system_category().message(errno));
}

std::string_view cstr_view(std::span<const char> buffer) {
    const auto nul = std::ranges::find(buffer, '\0');
    return {buffer.data(), static_cast<std::size_t>(std::distance(buffer.begin(), nul))};
}

std::map<std::string, std::string> inherited_environment() {
    std::map<std::string, std::string> env;
#ifdef __APPLE__
    char** inherited = *_NSGetEnviron();
#else
    char** inherited = environ;
#endif
    for (auto p = inherited; p != nullptr && *p != nullptr; ++p) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        const std::string_view entry(*p);
        if (const auto eq = entry.find('='); eq != std::string_view::npos) {
            env.emplace(entry.substr(0, eq), entry.substr(eq + 1));
        }
    }
    return env;
}

void set_cloexec(int fd) {
    if (posix::fcntl_setfd_cloexec(fd) < 0) throw os_error("fcntl(F_SETFD)");
}

void set_nonblocking_fd(int fd) {
    const int flags = posix::fcntl_getfl(fd);
    if (flags < 0 || posix::fcntl_setfl(fd, flags | O_NONBLOCK) < 0) throw os_error("fcntl(F_SETFL)");
}

// Reaps an unattached forked child if spawn setup throws before committing.
class UniqueChildPid {
public:
    UniqueChildPid() noexcept = default;
    explicit UniqueChildPid(pid_t pid) noexcept : pid_(pid) {}
    ~UniqueChildPid() noexcept { wait_and_clear(true); }
    UniqueChildPid(const UniqueChildPid&) = delete;
    UniqueChildPid& operator=(const UniqueChildPid&) = delete;
    UniqueChildPid(UniqueChildPid&& other) noexcept : pid_(std::exchange(other.pid_, -1)) {}
    UniqueChildPid& operator=(UniqueChildPid&& other) noexcept {
        if (this != &other) {
            wait_and_clear(true);
            pid_ = other.release();
        }
        return *this;
    }

    [[nodiscard]] pid_t get() const noexcept { return pid_; }
    [[nodiscard]] pid_t release() noexcept { return std::exchange(pid_, -1); }
    void wait_and_clear(bool kill_first) noexcept {
        if (pid_ <= 0) return;
        if (kill_first) {
            ::kill(-pid_, SIGKILL);
            ::kill(pid_, SIGKILL);
        }
        while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
        pid_ = -1;
    }

private:
    pid_t pid_ = -1;
};

// Keep the direct child waitable until teardown, pinning this session ID. Children
// that deliberately create a different session (setsid) are outside our ownership.
// Enumerating the session includes foreground and leaderless/background groups.
struct OwnedProcess { pid_t pid; std::uint64_t birth; };
#ifndef __APPLE__
bool process_identity(pid_t pid, pid_t sid, std::uint64_t& birth) {
    const UniqueFd fd(posix::open_readonly(("/proc/" + std::to_string(pid) + "/stat").c_str()));
    if (!fd) return false;
    std::array<char, 4096> raw{};
    std::size_t total = 0;
    while (total < raw.size()) {
        const auto target = std::span<char>(raw).subspan(total);
        const auto n = ::read(fd.get(), target.data(), target.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += static_cast<std::size_t>(n);
    }
    const std::string line(raw.data(), total);
    const auto end = line.rfind(')');
    if (end == std::string::npos || end + 2 >= line.size()) return false;
    std::istringstream fields(line.substr(end + 2));
    char state = '\0';
    pid_t parent = 0, group = 0, session = 0;
    if (!(fields >> state >> parent >> group >> session) || session != sid || state == 'Z' || state == 'X') return false;
    std::string ignored;
    // starttime is field 22; session was field 6.
    for (int field = 7; field < 22; ++field) {
        if (!(fields >> ignored)) return false;
    }
    return static_cast<bool>(fields >> birth);
}
#else
bool process_identity(pid_t pid, pid_t sid, std::uint64_t& birth) {
    std::array<int, 4> mib{CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    kinfo_proc info{};
    std::size_t size = sizeof(info);
    if (::sysctl(mib.data(), static_cast<unsigned int>(mib.size()), &info, &size, nullptr, 0) < 0 ||
        size == 0 || info.kp_proc.p_stat == SZOMB || ::getsid(pid) != sid) {
        return false;
    }
    birth = static_cast<std::uint64_t>(info.kp_proc.p_starttime.tv_sec) * 1000000 + info.kp_proc.p_starttime.tv_usec;
    return true;
}
#endif

std::vector<OwnedProcess> owned_processes(pid_t sid) {
    std::vector<OwnedProcess> result;
#ifdef __APPLE__
    std::array<int, 4> mib{CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    std::size_t size = 0;
    if (::sysctl(mib.data(), static_cast<unsigned int>(mib.size()), nullptr, &size, nullptr, 0) < 0) return result;
    std::vector<kinfo_proc> processes(size / sizeof(kinfo_proc) + 64);
    size = processes.size() * sizeof(kinfo_proc);
    if (::sysctl(mib.data(), static_cast<unsigned int>(mib.size()), processes.data(), &size, nullptr, 0) < 0) return result;
    for (const auto& proc : std::span<const kinfo_proc>(processes.data(), size / sizeof(kinfo_proc))) {
        const auto pid = proc.kp_proc.p_pid;
        std::uint64_t birth = 0;
        if (pid > 0 && process_identity(pid, sid, birth)) result.push_back({pid, birth});
    }
#else
    const UniqueCHandle<DIR*, ::closedir> directory(::opendir("/proc"));
    if (!directory) return result;
    while (auto* entry = ::readdir(directory.get())) {
        std::uint32_t value = 0;
        if (!parse_uint(cstr_view(entry->d_name), value) || value == 0 || value > INT32_MAX) continue;
        const auto pid = static_cast<pid_t>(value);
        std::uint64_t birth = 0;
        if (process_identity(pid, sid, birth)) result.push_back({pid, birth});
    }
#endif
    return result;
}

void signal_owned(const OwnedProcess& process, pid_t sid, int signal) {
#if defined(__linux__) && defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
    // A pidfd targets the original process even if its numeric PID is reused
    // between this identity check and delivery. Never fall back after ESRCH.
    const UniqueFd handle(posix::pidfd_open_fd(process.pid));
    if (handle) {
        std::uint64_t birth = 0;
        if (process_identity(process.pid, sid, birth) && birth == process.birth) {
            posix::pidfd_send_sig(handle.get(), signal);
        }
        return;
    }
    if (errno != ENOSYS && errno != EINVAL) return;
#endif
    // macOS / old kernels lack pidfd signalling. Revalidate both session and
    // birth time immediately before targeted delivery; no process-name matching
    // or stale process-group broadcast. This fallback has a residual PID race.
    std::uint64_t birth = 0;
    if (process_identity(process.pid, sid, birth) && birth == process.birth) ::kill(process.pid, signal);
}

class PosixPty final : public IPtyProcess {
public:
    PosixPty() = default;
    ~PosixPty() override { stop(); }
    PosixPty(const PosixPty&) = delete;
    PosixPty& operator=(const PosixPty&) = delete;
    PosixPty(PosixPty&&) = delete;
    PosixPty& operator=(PosixPty&&) = delete;

    void spawn(const SpawnOptions& options, Output output, Exit exited) override {
        if (fd_ || options.argv.empty()) throw std::runtime_error("invalid or repeated PTY spawn");
        if (contains_nul(options.cwd)) throw std::runtime_error("cwd must not contain NUL bytes");
        for (const auto& arg : options.argv) {
            if (contains_nul(arg)) throw std::runtime_error("argv must not contain NUL bytes");
        }
        for (const auto& [key, value] : options.environment) {
            if (key.empty() || key.find('=') != std::string::npos || contains_nul(key) || contains_nul(value)) {
                throw std::runtime_error("invalid environment entry");
            }
        }
        // Resolve PATH and construct all strings/vectors before fork. The child must not allocate,
        // acquire C++ locks, or call setenv after a multi-threaded fork.
        auto env = inherited_environment();
        for (const auto& [key, value] : options.environment) env[key] = value;
        std::string executable = options.argv.at(0);
        if (executable.find('/') == std::string::npos) {
            const std::string path = env.contains("PATH") ? env.at("PATH") : "/usr/bin:/bin";
            std::string fallback_cwd = ".";
            if (!options.cwd.empty()) {
                std::error_code ec;
                const auto cwd_path = fs_path(options.cwd);
                if (cwd_path.is_absolute()) {
                    fallback_cwd = options.cwd;
                } else {
                    const auto base = std::filesystem::current_path(ec);
                    fallback_cwd = ec ? options.cwd : fs_string((base / cwd_path).lexically_normal());
                }
            }
            bool found = false;
            for (const auto part : std::views::split(std::string_view(path), ':')) {
                const std::string_view raw_dir(part);
                std::string dir;
                if (raw_dir.empty()) dir = fallback_cwd;
                else if (raw_dir.starts_with('/')) dir = std::string(raw_dir);
                else dir = fallback_cwd + "/" + std::string(raw_dir);
                auto candidate = dir + "/" + executable;
                struct stat st{};
                if (::stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(candidate.c_str(), X_OK) == 0) {
                    executable = std::move(candidate);
                    found = true;
                    break;
                }
            }
            if (!found) throw std::runtime_error("executable not found: " + executable);
        }
        std::vector<std::string> environment;
        environment.reserve(env.size());
        for (const auto& [k, v] : env) environment.push_back(k + "=" + v);
        std::vector<std::string> child_argv = options.argv;
        std::vector<char*> envp, argv;
        envp.reserve(environment.size() + 1);
        for (auto& s : environment) envp.push_back(s.data());
        envp.push_back(nullptr);
        argv.reserve(child_argv.size() + 1);
        for (auto& s : child_argv) argv.push_back(s.data());
        argv.push_back(nullptr);

        std::array<int, 2> raw_errors{-1, -1};
        static std::mutex spawn_fork_mutex;
        std::unique_lock fork_lock(spawn_fork_mutex);
        UniqueFd read_err;
        UniqueFd write_err;
#if defined(__linux__) && defined(O_CLOEXEC)
        if (::pipe2(raw_errors.data(), O_CLOEXEC) < 0) throw os_error("pipe2");
        read_err.reset(raw_errors.at(0));
        write_err.reset(raw_errors.at(1));
#else
        if (::pipe(raw_errors.data()) < 0) throw os_error("pipe");
        read_err.reset(raw_errors.at(0));
        write_err.reset(raw_errors.at(1));
        set_cloexec(read_err.get());
        set_cloexec(write_err.get());
#endif
        auto move_above_stdio = [](UniqueFd& fd) {
            if (fd && fd.get() <= STDERR_FILENO) {
                const int moved = posix::fcntl_dupfd_cloexec(fd.get(), STDERR_FILENO + 1);
                if (moved < 0) throw os_error("fcntl(F_DUPFD_CLOEXEC)");
                fd.reset(moved);
            }
        };
        move_above_stdio(read_err);
        move_above_stdio(write_err);
        winsize size{options.rows, options.cols, 0, 0};
        const char* cwd = options.cwd.c_str();
        const char* exe = executable.c_str();
        long fd_limit = 65536;
        struct rlimit rl{};
        if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
            fd_limit = static_cast<long>(std::min<rlim_t>(rl.rlim_cur, 1048576));
        } else {
            const long sc = ::sysconf(_SC_OPEN_MAX);
            if (sc > 0) fd_limit = std::min(sc, 1048576L);
        }
        int raw_master = -1;
        const auto child = ::forkpty(&raw_master, nullptr, nullptr, &size);
        if (child == 0) {
            ::close(read_err.get());
            bool closed_range = false;
#if defined(__linux__) && defined(CLOSE_RANGE_CLOEXEC)
            // Mark any inherited third-party descriptors close-on-exec without touching write_err before execve.
            closed_range = (::close_range(3, ~0U, CLOSE_RANGE_CLOEXEC) == 0);
#ifdef SYS_close_range
            if (!closed_range && errno == EINVAL) {
                const int err_fd = write_err.get();
                const bool left = (err_fd <= 3) || (::close_range(3, static_cast<unsigned>(err_fd - 1), 0) == 0);
                const bool right = (::close_range(static_cast<unsigned>(err_fd + 1), ~0U, 0) == 0);
                closed_range = left && right;
            }
#endif
#endif
            if (!closed_range) {
#ifdef F_MAXFD
                const int max_open = ::fcntl(0, F_MAXFD); // NOLINT(cppcoreguidelines-pro-type-vararg)
                if (max_open >= 3) fd_limit = static_cast<long>(max_open) + 1;
#endif
                for (int fd = 3; fd < static_cast<int>(fd_limit); ++fd) {
                    if (fd != write_err.get()) std::ignore = posix::fcntl_setfd_cloexec(fd);
                }
            }
            struct sigaction action{};
            action.sa_handler = SIG_DFL;
            sigemptyset(&action.sa_mask);
            for (int sig : {SIGINT, SIGTERM, SIGHUP, SIGPIPE, SIGCHLD, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU}) {
                ::sigaction(sig, &action, nullptr);
            }
            sigset_t mask;
            sigemptyset(&mask);
            ::sigprocmask(SIG_SETMASK, &mask, nullptr);
            if (*cwd == '\0' || ::chdir(cwd) == 0) ::execve(exe, argv.data(), envp.data());
            int saved = errno;
            // <= PIPE_BUF, so the error fits in one atomic write.
            while (::write(write_err.get(), &saved, sizeof(saved)) < 0 && errno == EINTR) {}
            ::_exit(127);
        }
        const int fork_errno = errno;
        write_err.reset();
        if (child < 0) {
            errno = fork_errno;
            throw os_error("forkpty");
        }
        // Destroy master fd before waiting on child_guard so XNU ttywait cannot stall on unwind.
        UniqueChildPid child_guard(child);
        UniqueFd master(raw_master);
        set_cloexec(master.get());
        set_nonblocking_fd(master.get());
        fork_lock.unlock();
        int child_error = 0;
        ssize_t n = 0;
        for (;;) {
            n = ::read(read_err.get(), &child_error, sizeof(child_error));
            if (n >= 0 || errno != EINTR) break;
        }
        if (n < 0) child_error = errno;
        read_err.reset();
        if (n != 0) {
            master.reset();
            child_guard.wait_and_clear(n < 0);
            throw std::runtime_error("PTY child startup failed: " + std::system_category().message(child_error));
        }
        fd_ = std::move(master);
        pid_ = child_guard.release();
        stopping_ = false;
        input_cancelled_ = false;
        try {
            reader_ = std::jthread([this, output = std::move(output)] {
                std::array<char, 65536> buffer{};
                while (!stopping_) {
                    pollfd p{fd_.get(), POLLIN, 0};
                    const auto ready = ::poll(&p, 1, 50);
                    if (ready < 0) {
                        if (errno == EINTR) continue;
                        break;
                    }
                    if (ready == 0) continue;
                    const auto bytes = ::read(fd_.get(), buffer.data(), buffer.size());
                    if (bytes > 0) {
                        output({buffer.data(), static_cast<std::size_t>(bytes)});
                        continue;
                    }
                    if (bytes < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                    // Linux PTY EOF is EIO; macOS returns zero.
                    break;
                }
            });
            // Output can remain open after the shell exits. Observe exit separately
            // and retain the waitable child so its SID cannot be recycled before stop.
            waiter_ = std::jthread([this, exited = std::move(exited)] {
                while (!stopping_) {
                    siginfo_t info{};
                    if (::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT) < 0) {
                        if (errno == EINTR) continue;
                        break;
                    }
                    if (info.si_pid == pid_ &&
                        (info.si_code == CLD_EXITED || info.si_code == CLD_KILLED || info.si_code == CLD_DUMPED)) {
                        if (exited) exited(info.si_code == CLD_EXITED ? info.si_status : 128 + info.si_status);
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            });
        } catch (...) {
            stop();
            throw;
        }
    }

    PtyWriteResult write(std::string_view bytes) override {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::size_t total = 0;
        while (!bytes.empty() && !input_cancelled_) {
            const auto n = ::write(fd_.get(), bytes.data(), bytes.size());
            if (n > 0) {
                const auto wrote = static_cast<std::size_t>(n);
                total += wrote;
                bytes.remove_prefix(wrote);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (std::chrono::steady_clock::now() > deadline) return {PtyWriteStatus::TimedOut, total};
                pollfd p{fd_.get(), POLLOUT, 0};
                ::poll(&p, 1, 50);
                continue;
            }
            return {PtyWriteStatus::Closed, total};
        }
        if (bytes.empty()) return {PtyWriteStatus::Ok, total};
        return {PtyWriteStatus::Cancelled, total};
    }

    void resize(std::uint16_t cols, std::uint16_t rows) override {
        winsize size{rows, cols, 0, 0};
        while (posix::ioctl_winsize(fd_.get(), size) < 0) {
            if (errno != EINTR) throw os_error("TIOCSWINSZ");
        }
    }

    void cancel_io() noexcept override { input_cancelled_ = true; }

    void stop() noexcept override {
        if (!fd_ && pid_ <= 0) return;
        cancel_io();
        stopping_ = true;
        auto join_or_detach = [](std::jthread& worker) noexcept {
            if (!worker.joinable()) return;
            if (worker.get_id() == std::this_thread::get_id()) worker.detach();
            else worker.join();
        };
        join_or_detach(reader_);
        join_or_detach(waiter_);
        if (pid_ > 0) {
            try {
                // Escalate all still-owned processes independently of whether
                // the shell exited. Re-scan after grace to catch newly forked
                // descendants and groups whose leader has already exited.
                const auto initial = owned_processes(pid_);
                for (const auto& child : initial) {
                    signal_owned(child, pid_, SIGHUP);
                    signal_owned(child, pid_, SIGCONT);
                }
                for (int pass = 0; pass < 20; ++pass) {
                    const bool alive = std::ranges::any_of(initial, [this](const OwnedProcess& child) {
                        std::uint64_t birth = 0;
                        return process_identity(child.pid, pid_, birth) && birth == child.birth;
                    });
                    if (!alive) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                for (int pass = 0; pass < 3; ++pass) {
                    const auto remaining = owned_processes(pid_);
                    if (remaining.empty()) break;
                    for (const auto& child : remaining) signal_owned(child, pid_, SIGKILL);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            } catch (...) {
                // The direct child's unreaped PID also pins its original group
                // ID. Allocation/proc-table failure must not skip shell cleanup.
                ::kill(-pid_, SIGKILL);
            }
            fd_.reset();
            ::kill(-pid_, SIGKILL);
            ::kill(pid_, SIGKILL);
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
            pid_ = -1;
        }
        fd_.reset();
    }

    [[nodiscard]] int child_pid() const noexcept override { return static_cast<int>(pid_); }

private:
    UniqueFd fd_;
    pid_t pid_ = -1;
    std::atomic<bool> stopping_{false}, input_cancelled_{false};
    std::jthread reader_, waiter_;
};
} // namespace

std::unique_ptr<IPtyProcess> make_pty_process() { return std::make_unique<PosixPty>(); }
} // namespace shellstead
#endif
