#ifndef _WIN32
#include "shellstead/pty_session.hpp"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#include <crt_externs.h>
#else
#include <pty.h>
extern char** environ;
#endif

namespace shellstead {
namespace {
std::runtime_error os_error(const char* what) { return std::runtime_error(std::string(what) + ": " + std::strerror(errno)); }
class PosixPty final : public IPtyProcess {
public:
    ~PosixPty() override { stop(); }
    void spawn(const SpawnOptions& options, Output output, Exit exited) override {
        if (fd_ >= 0 || options.argv.empty()) throw std::runtime_error("invalid or repeated PTY spawn");
        // Resolve PATH and construct all strings/vectors before fork. The child must not allocate,
        // acquire C++ locks, or call setenv after a multi-threaded fork.
        std::map<std::string, std::string> env;
#ifdef __APPLE__
        char** inherited = *_NSGetEnviron();
#else
        char** inherited = environ;
#endif
        for (auto p = inherited; p && *p; ++p) {
            std::string entry(*p); const auto eq = entry.find('=');
            if (eq != std::string::npos) env[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
        for (const auto& [key, value] : options.environment) env[key] = value;
        std::string executable = options.argv[0];
        if (executable.find('/') == std::string::npos) {
            const std::string path = env.contains("PATH") ? env["PATH"] : "/usr/bin:/bin";
            bool found = false;
            for (std::size_t begin = 0; begin <= path.size();) {
                auto end = path.find(':', begin); if (end == std::string::npos) end = path.size();
                auto dir = path.substr(begin, end - begin);
                if (dir.empty()) dir = options.cwd;
                else if (dir[0] != '/') dir = options.cwd + "/" + dir;
                auto candidate = dir + "/" + executable;
                if (::access(candidate.c_str(), X_OK) == 0) { executable = candidate; found = true; break; }
                begin = end + 1;
            }
            if (!found) throw std::runtime_error("executable not found: " + executable);
        }
        std::vector<std::string> environment;
        for (const auto& [k, v] : env) environment.push_back(k + "=" + v);
        std::vector<char*> envp, argv;
        for (auto& s : environment) envp.push_back(s.data());
        envp.push_back(nullptr);
        for (const auto& s : options.argv) argv.push_back(const_cast<char*>(s.c_str()));
        argv.push_back(nullptr);
        int errors[2]; if (::pipe(errors) < 0) throw os_error("pipe");
        for (int fd : errors) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        winsize size{options.rows, options.cols, 0, 0};
        const char* cwd = options.cwd.c_str();
        const char* exe = executable.c_str();
        auto child = ::forkpty(&fd_, nullptr, nullptr, &size);
        if (child == 0) {
            ::close(errors[0]);
            sigset_t mask; ::sigemptyset(&mask); ::sigprocmask(SIG_SETMASK, &mask, nullptr);
            struct sigaction action{}; action.sa_handler = SIG_DFL; ::sigemptyset(&action.sa_mask);
            for (int sig : {SIGINT, SIGTERM, SIGHUP, SIGPIPE, SIGCHLD}) ::sigaction(sig, &action, nullptr);
            if (::chdir(cwd) == 0) ::execve(exe, argv.data(), envp.data());
            int saved = errno;
            // <= PIPE_BUF, so the error fits in one atomic write.
            while (::write(errors[1], &saved, sizeof(saved)) < 0 && errno == EINTR) {}
            ::_exit(127);
        }
        ::close(errors[1]);
        if (child < 0) { ::close(errors[0]); throw os_error("forkpty"); }
        pid_ = child;
        int child_error = 0; ssize_t n;
        do { n = ::read(errors[0], &child_error, sizeof(child_error)); } while (n < 0 && errno == EINTR);
        ::close(errors[0]);
        if (n != 0) {
            ::close(fd_); fd_ = -1;
            if (n < 0) ::kill(-pid_, SIGKILL);
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
            pid_ = -1;
            throw std::runtime_error("PTY child startup failed: " + std::string(std::strerror(child_error)));
        }
        ::fcntl(fd_, F_SETFD, FD_CLOEXEC);
        ::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK);
        stopping_ = false;
        reader_ = std::thread([this, output = std::move(output), exited = std::move(exited)] {
            char buffer[65536];
            while (!stopping_) {
                pollfd p{fd_, POLLIN, 0}; const auto ready = ::poll(&p, 1, 50);
                if (ready < 0) { if (errno == EINTR) continue; break; }
                if (ready == 0) continue;
                const auto bytes = ::read(fd_, buffer, sizeof(buffer));
                if (bytes > 0) { output({buffer, static_cast<std::size_t>(bytes)}); continue; }
                if (bytes < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                // Linux PTY EOF is EIO; macOS returns zero.
                break;
            }
            int status = 0; pid_t reaped = 0;
            // EOF can precede waitability. Avoid a blocking wait that shutdown cannot cancel.
            while (!stopping_ && (reaped = ::waitpid(pid_, &status, WNOHANG)) == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (reaped == pid_) {
                reaped_ = true;
                if (exited) exited(WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
            }
        });
    }
    bool write(std::string_view bytes) override {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!bytes.empty() && !stopping_) {
            const auto n = ::write(fd_, bytes.data(), bytes.size());
            if (n > 0) { bytes.remove_prefix(static_cast<std::size_t>(n)); continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN) {
                if (std::chrono::steady_clock::now() > deadline) return false;
                pollfd p{fd_, POLLOUT, 0}; ::poll(&p, 1, 50); continue;
            }
            return false;
        }
        return bytes.empty();
    }
    void resize(std::uint16_t cols, std::uint16_t rows) override {
        winsize size{rows, cols, 0, 0};
        if (::ioctl(fd_, TIOCSWINSZ, &size) < 0) throw os_error("TIOCSWINSZ");
    }
    void stop() noexcept override {
        if (fd_ < 0) return;
        stopping_ = true;
        if (reader_.joinable()) reader_.join();
        // Reap the shell exactly once. Its foreground/background process group is terminated too.
        if (!reaped_ && pid_ > 0) {
            const auto foreground = ::tcgetpgrp(fd_);
            if (foreground > 0 && foreground != pid_) ::kill(-foreground, SIGHUP);
            ::kill(-pid_, SIGHUP);
            bool done = false;
            for (int i = 0; i < 20; ++i) {
                const auto result = ::waitpid(pid_, nullptr, WNOHANG);
                if (result == pid_ || (result < 0 && errno == ECHILD)) { done = true; break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!done) {
                ::kill(-pid_, SIGKILL);
                while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
            }
        }
        ::close(fd_); fd_ = -1; pid_ = -1;
    }
private:
    int fd_ = -1; pid_t pid_ = -1;
    std::atomic<bool> stopping_{false}, reaped_{false};
    std::thread reader_;
};
}
std::unique_ptr<IPtyProcess> make_pty_process() { return std::make_unique<PosixPty>(); }
}
#endif
