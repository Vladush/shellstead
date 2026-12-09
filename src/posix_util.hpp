#pragma once
#ifndef _WIN32
#include <cstdint>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#if __has_include(<linux/openat2.h>)
#include <linux/openat2.h>
#endif
#endif

namespace shellstead::posix {

inline int open_readonly(const char* path, int flags = O_RDONLY | O_CLOEXEC) noexcept {
    return ::open(path, flags); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int openat_fd(int dirfd, const char* name, int flags) noexcept {
    return ::openat(dirfd, name, flags); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

#if defined(__linux__) && defined(SYS_openat2) && __has_include(<linux/openat2.h>)
inline int openat2_no_symlinks(const char* path, std::uint64_t flags) noexcept {
    open_how how{};
    how.flags = flags;
    how.resolve = RESOLVE_NO_SYMLINKS;
    return static_cast<int>(::syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how))); // NOLINT(cppcoreguidelines-pro-type-vararg)
}
#endif

inline int open_create_private(const char* path, int flags, mode_t mode = 0600) noexcept {
    return ::open(path, flags, mode); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int open_directory(const char* path) noexcept {
    return ::open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int fcntl_getfd(int fd) noexcept {
    return ::fcntl(fd, F_GETFD); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int fcntl_setfd_cloexec(int fd) noexcept {
    return ::fcntl(fd, F_SETFD, FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int fcntl_dupfd_cloexec(int fd, int min_fd) noexcept {
#ifdef F_DUPFD_CLOEXEC
    return ::fcntl(fd, F_DUPFD_CLOEXEC, min_fd); // NOLINT(cppcoreguidelines-pro-type-vararg)
#else
    const int duped = ::fcntl(fd, F_DUPFD, min_fd); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (duped >= 0) std::ignore = fcntl_setfd_cloexec(duped);
    return duped;
#endif
}

inline int fcntl_getfl(int fd) noexcept {
    return ::fcntl(fd, F_GETFL); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int fcntl_setfl(int fd, int flags) noexcept {
    return ::fcntl(fd, F_SETFL, flags); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int ioctl_winsize(int fd, const winsize& size) noexcept {
    return ::ioctl(fd, TIOCSWINSZ, &size); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

#if defined(__linux__) && defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
inline int pidfd_open_fd(pid_t pid) noexcept {
    return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)); // NOLINT(cppcoreguidelines-pro-type-vararg)
}

inline int pidfd_send_sig(int pidfd, int signal) noexcept {
    return static_cast<int>(::syscall(SYS_pidfd_send_signal, pidfd, signal, nullptr, 0)); // NOLINT(cppcoreguidelines-pro-type-vararg)
}
#endif
#ifdef __linux__
inline int prctl_set_child_subreaper() noexcept {
    return ::prctl(PR_SET_CHILD_SUBREAPER, 1); // NOLINT(cppcoreguidelines-pro-type-vararg)
}
#endif

} // namespace shellstead::posix
#endif
