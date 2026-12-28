#include "shellstead/ipc.hpp"
#include "shellstead/error_codes.hpp"
#include "shellstead/raii.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <filesystem>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include "windows_util.hpp"
using Socket = SOCKET;
constexpr Socket bad_socket = INVALID_SOCKET;
using PollFd = WSAPOLLFD;
static void close_socket(Socket s) noexcept { closesocket(s); }
static int socket_error() noexcept { return WSAGetLastError(); }
static bool again(int e) noexcept { return e == WSAEWOULDBLOCK || e == WSAEINTR; }
static int poll_fds(std::span<PollFd> fds, int ms) noexcept {
    return WSAPoll(fds.data(), static_cast<unsigned long>(fds.size()), ms);
}
static void shutdown_socket(Socket s) noexcept { shutdown(s, SD_BOTH); }
static Socket create_socket(int domain, int type, int protocol) noexcept { return ::socket(domain, type, protocol); }
static void nonblocking(Socket s) {
    u_long value = 1;
    if (ioctlsocket(s, FIONBIO, &value)) throw std::runtime_error("ioctlsocket failed");
}
#else
#include "posix_util.hpp"
#include <fcntl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
using Socket = int;
constexpr Socket bad_socket = -1;
using PollFd = pollfd;
static void close_socket(Socket s) noexcept { ::close(s); }
static int socket_error() noexcept { return errno; }
static bool again(int e) noexcept { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
static int poll_fds(std::span<PollFd> fds, int ms) noexcept {
    return ::poll(fds.data(), static_cast<nfds_t>(fds.size()), ms);
}
static void shutdown_socket(Socket s) noexcept { shutdown(s, SHUT_RDWR); }
static Socket create_socket(int domain, int type, int protocol) noexcept {
#if defined(__linux__) && defined(SOCK_CLOEXEC)
    return ::socket(domain, type | SOCK_CLOEXEC, protocol);
#else
    Socket s = ::socket(domain, type, protocol);
    if (s != bad_socket && shellstead::posix::fcntl_setfd_cloexec(s) < 0) {
        ::close(s);
        return bad_socket;
    }
    return s;
#endif
}
static void nonblocking(Socket s) {
    const int flags = shellstead::posix::fcntl_getfl(s);
    if (flags < 0 || shellstead::posix::fcntl_setfl(s, flags | O_NONBLOCK) < 0 ||
        shellstead::posix::fcntl_setfd_cloexec(s) < 0) {
        throw std::runtime_error("fcntl(socket) failed");
    }
}
#endif

namespace shellstead {
namespace {
void initialize_network() {
#ifdef _WIN32
    struct Runtime {
        Runtime() {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed");
        }
        Runtime(const Runtime&) = delete;
        Runtime& operator=(const Runtime&) = delete;
        Runtime(Runtime&&) = delete;
        Runtime& operator=(Runtime&&) = delete;
        ~Runtime() { WSACleanup(); }
    };
    static Runtime runtime;
#endif
}

template <class Addr>
const sockaddr* as_sockaddr(const Addr& addr) noexcept {
    return reinterpret_cast<const sockaddr*>(&addr); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

template <class Addr>
sockaddr* as_sockaddr(Addr& addr) noexcept {
    return reinterpret_cast<sockaddr*>(&addr); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

class UniqueSocket {
public:
    UniqueSocket() noexcept = default;
    explicit UniqueSocket(Socket fd) noexcept : fd_(fd) {}
    ~UniqueSocket() noexcept { reset(); }
    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;
    UniqueSocket(UniqueSocket&& other) noexcept : fd_(other.release()) {}
    UniqueSocket& operator=(UniqueSocket&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }

    [[nodiscard]] Socket get() const noexcept { return fd_; }
    [[nodiscard]] explicit operator bool() const noexcept { return fd_ != bad_socket; }
    [[nodiscard]] Socket release() noexcept { return std::exchange(fd_, bad_socket); }
    void reset(Socket fd = bad_socket) noexcept {
        if (fd_ == fd) return;
        if (fd_ != bad_socket) close_socket(fd_);
        fd_ = fd;
    }

private:
    Socket fd_ = bad_socket;
};

sockaddr_un unix_address(std::string_view path) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof(address.sun_path) || contains_nul(path)) {
        throw std::runtime_error("invalid or overlong AF_UNIX socket path");
    }
    std::ranges::copy(path, std::span<char>(address.sun_path).begin());
#ifdef __APPLE__
    address.sun_len = static_cast<unsigned char>(offsetof(sockaddr_un, sun_path) + path.size() + 1);
#endif
    return address;
}

struct DisconnectedBeforeReply final : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class WakeupHandle {
public:
    WakeupHandle() {
#ifdef _WIN32
        initialize_network();
        UniqueSocket listener(create_socket(AF_INET, SOCK_STREAM, 0));
        if (!listener) throw std::runtime_error("wakeup listener failed");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listener.get(), as_sockaddr(addr), sizeof(addr)) != 0 || ::listen(listener.get(), 1) != 0) {
            throw std::runtime_error("wakeup bind/listen failed");
        }
        int len = sizeof(addr);
        if (getsockname(listener.get(), as_sockaddr(addr), &len) != 0) {
            throw std::runtime_error("wakeup getsockname failed");
        }
        UniqueSocket writer(create_socket(AF_INET, SOCK_STREAM, 0));
        if (!writer || ::connect(writer.get(), as_sockaddr(addr), sizeof(addr)) != 0) {
            throw std::runtime_error("wakeup connect failed");
        }
        UniqueSocket reader(::accept(listener.get(), nullptr, nullptr));
        if (!reader) throw std::runtime_error("wakeup accept failed");
        nonblocking(reader.get());
        nonblocking(writer.get());
        read_ = std::move(reader);
        write_ = std::move(writer);
#else
        std::array<int, 2> fds{-1, -1};
        if (::pipe(fds.data()) != 0) throw std::runtime_error("wakeup pipe failed");
        (void)::fcntl(fds.at(0), F_SETFD, FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
        (void)::fcntl(fds.at(1), F_SETFD, FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
        (void)::fcntl(fds.at(0), F_SETFL, O_NONBLOCK); // NOLINT(cppcoreguidelines-pro-type-vararg)
        (void)::fcntl(fds.at(1), F_SETFL, O_NONBLOCK); // NOLINT(cppcoreguidelines-pro-type-vararg)
        read_.reset(fds.at(0));
        write_.reset(fds.at(1));
#endif
    }
    ~WakeupHandle() noexcept = default;
    WakeupHandle(const WakeupHandle&) = delete;
    WakeupHandle& operator=(const WakeupHandle&) = delete;
    WakeupHandle(WakeupHandle&&) = delete;
    WakeupHandle& operator=(WakeupHandle&&) = delete;

    void signal() noexcept {
        // Nonblocking 1-byte write: if the pipe/socket buffer is already full
        // the monitor is guaranteed to wake and drain it, so EAGAIN is safe.
        const char byte = 1;
#ifdef _WIN32
        (void)send(write_.get(), &byte, 1, 0);
#else
        (void)::write(write_.get(), &byte, 1);
#endif
    }
    void drain() noexcept {
        std::array<char, 64> buf{};
        for (;;) {
#ifdef _WIN32
            const int n = recv(read_.get(), buf.data(), static_cast<int>(buf.size()), 0);
#else
            const auto n = ::read(read_.get(), buf.data(), buf.size());
#endif
            if (n <= 0) break;
        }
    }
    [[nodiscard]] Socket poll_fd() const noexcept { return read_.get(); }

private:
#ifdef _WIN32
    UniqueSocket read_;
    UniqueSocket write_;
#else
    UniqueFd read_;
    UniqueFd write_;
#endif
};

void send_frame_best_effort(Socket socket, std::string_view frame) noexcept {
#ifdef MSG_NOSIGNAL
    int flags = MSG_NOSIGNAL;
#else
    int flags = 0;
#endif
#ifdef MSG_DONTWAIT
    flags |= MSG_DONTWAIT;
#endif
    (void)send(socket, frame.data(), static_cast<int>(frame.size()), flags);
}

void send_busy_best_effort(Socket socket) noexcept {
    static constexpr std::string_view busy_frame =
        "{\"ok\":false,\"error\":\"server busy\",\"code\":\"busy\"}\n";
    send_frame_best_effort(socket, busy_frame);
}

bool peer_closed_before_send(Socket socket) noexcept {
    std::array<PollFd, 1> p{PollFd{socket, POLLIN, 0}};
    const int ready = poll_fds(p, 0);
    if (ready < 0) return !again(socket_error());
    if (ready == 0) return false;
    if ((p.at(0).revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) return true;
    if ((p.at(0).revents & POLLIN) != 0) {
        char byte = 0;
        const auto n = recv(socket, &byte, 1, MSG_PEEK);
        if (n == 0) return true;
        if (n < 0 && !again(socket_error())) return true;
    }
    return false;
}

std::string read_line_buffered(Socket socket, std::string& rx_buffer, std::size_t cap,
                               int timeout_seconds = 5, std::stop_token cancel = {}) {
    if (const auto newline = rx_buffer.find('\n'); newline != std::string::npos) {
        if (newline > cap) throw std::runtime_error("JSON frame too large");
        std::string line = rx_buffer.substr(0, newline);
        rx_buffer.erase(0, newline + 1);
        return line;
    }
    const auto deadline = timeout_seconds > 0
        ? std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds)
        : std::chrono::steady_clock::time_point::max();
    std::array<char, 65536> chunk{};
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancel.stop_requested()) throw std::runtime_error("request cancelled");
        std::array<PollFd, 1> p{PollFd{socket, POLLIN, 0}};
        const int ready = poll_fds(p, 100);
        if (ready < 0) {
            if (again(socket_error())) continue;
            throw std::runtime_error("poll failed");
        }
        if (!ready) continue;
        const int n = static_cast<int>(recv(socket, chunk.data(), static_cast<int>(chunk.size()), 0));
        if (n < 0 && again(socket_error())) continue;
        if (n <= 0) {
            if (rx_buffer.empty()) throw DisconnectedBeforeReply("connection ended before newline");
            throw std::runtime_error("connection ended mid-frame");
        }
        rx_buffer.append(chunk.data(), static_cast<std::size_t>(n));
        if (const auto newline = rx_buffer.find('\n'); newline != std::string::npos) {
            if (newline > cap) throw std::runtime_error("JSON frame too large");
            std::string line = rx_buffer.substr(0, newline);
            rx_buffer.erase(0, newline + 1);
            return line;
        }
        if (rx_buffer.size() > cap) throw std::runtime_error("JSON frame too large");
    }
    throw std::runtime_error("JSON frame timeout");
}

std::string read_line(Socket socket, std::size_t cap, int timeout_seconds = 5, std::stop_token cancel = {}) {
    std::string rx_buffer;
    return read_line_buffered(socket, rx_buffer, cap, timeout_seconds, std::move(cancel));
}

void send_all(Socket socket, std::string_view bytes, int timeout_seconds = 5, std::stop_token cancel = {}) {
    const int effective_timeout = timeout_seconds > 0 ? timeout_seconds : 5;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(effective_timeout);
#if defined(__APPLE__)
    int yes = 1;
    setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    std::size_t sent = 0;
    while (!bytes.empty()) {
        if (cancel.stop_requested()) throw std::runtime_error("request cancelled");
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("response write timeout");
        std::array<PollFd, 1> p{PollFd{socket, POLLOUT, 0}};
        const int ready = poll_fds(p, 50);
        if (ready < 0 && again(socket_error())) continue;
        if (ready < 0) throw std::runtime_error("write poll failed");
        if (!ready) continue;
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        const int n = static_cast<int>(send(
            socket, bytes.data(), static_cast<int>(std::min<std::size_t>(bytes.size(), 65536)), flags));
        if (n < 0 && again(socket_error())) continue;
        if (n <= 0) {
            if (sent == 0) throw DisconnectedBeforeReply("socket closed before write");
            throw std::runtime_error("socket write failed");
        }
        sent += static_cast<std::size_t>(n);
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
}

bool connect_in_progress(int err) noexcept {
#ifdef _WIN32
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
#else
    return err == EINPROGRESS || err == EAGAIN || err == EWOULDBLOCK;
#endif
}

int read_socket_error(Socket fd) noexcept {
    int err = 0;
#ifdef _WIN32
    int len = sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) != 0) return socket_error(); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
#else
    socklen_t len = sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) return socket_error();
#endif
    return err;
}

void connect_nonblocking(Socket fd, const sockaddr* addr, std::size_t addr_len,
                         int timeout_seconds, std::stop_token cancel, std::string_view label) {
    nonblocking(fd);
#ifdef _WIN32
    const int len = static_cast<int>(addr_len);
#else
    const auto len = static_cast<socklen_t>(addr_len);
#endif
    if (::connect(fd, addr, len) == 0) return;
    const int err = socket_error();
    if (!connect_in_progress(err)) throw std::runtime_error(std::string(label) + " (OS error " + std::to_string(err) + ")");
    const int effective_timeout = timeout_seconds > 0 ? timeout_seconds : 5;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(effective_timeout);
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancel.stop_requested()) throw std::runtime_error("request cancelled");
        std::array<PollFd, 1> p{PollFd{fd, POLLOUT, 0}};
        const int ready = poll_fds(p, 50);
        if (ready < 0) {
            if (again(socket_error())) continue;
            throw std::runtime_error(std::string(label));
        }
        if (ready == 0) continue;
        const int pending_error = read_socket_error(fd);
        if (pending_error == 0) return;
        throw std::runtime_error(std::string(label) + " (OS error " + std::to_string(pending_error) + ")");
    }
    throw std::runtime_error(std::string(label) + " timed out");
}

bool same_token(std::string_view received, std::string_view expected) noexcept {
    unsigned diff = static_cast<unsigned>(received.size() ^ expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        diff |= static_cast<unsigned>(static_cast<unsigned char>(expected[i]) ^
            (i < received.size() ? static_cast<unsigned char>(received[i]) : 0U));
    }
    return diff == 0;
}

std::string response_frame(const Json& response) {
    std::string wire;
    try {
        wire = response.dump();
        if (wire.size() > response_limit) wire = failure("response too large").dump();
    } catch (...) {
        wire = "{\"ok\":false,\"error\":\"response serialization failed\"}";
    }
    wire += '\n';
    return wire;
}

void cancel_reply(std::function<void()>& cancel) noexcept {
    auto callback = std::move(cancel);
    if (callback) {
        try { callback(); } catch (...) {}
    }
}

bool verify_unix_peer(Socket client, int& out_pid) noexcept {
    out_pid = -1;
#ifdef _WIN32
#ifdef SIO_AF_UNIX_GETPEERPID
    try {
        ULONG peer_pid = 0;
        DWORD returned = 0;
        if (WSAIoctl(client, SIO_AF_UNIX_GETPEERPID, nullptr, 0, &peer_pid, sizeof(peer_pid), &returned, nullptr, nullptr) != 0) {
            // Some Windows versions support AF_UNIX sockets but do not implement
            // this peer-PID ioctl. The socket endpoint has a protected DACL for
            // the current logon user; rely on that ACL only when the OS explicitly
            // reports the ioctl as unsupported.
            return WSAGetLastError() == WSAEOPNOTSUPP;
        }
        if (returned != sizeof(peer_pid)) {
            return false;
        }
        out_pid = static_cast<int>(peer_pid);
        const win::Handle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, peer_pid));
        if (!proc) return false;
        HANDLE raw_peer = nullptr;
        if (!OpenProcessToken(proc.get(), TOKEN_QUERY, &raw_peer)) return false;
        const win::Handle peer_token(raw_peer);
        HANDLE raw_self = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_self)) return false;
        const win::Handle self_token(raw_self);
        auto token_sid = [](HANDLE tok, std::vector<unsigned char>& buf) -> PSID {
            DWORD needed = 0;
            GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
            if (needed < sizeof(TOKEN_USER)) return nullptr;
            buf.resize(needed);
            if (!GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed) || needed < sizeof(TOKEN_USER)) {
                return nullptr;
            }
            return reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        };
        std::vector<unsigned char> peer_buf, self_buf;
        PSID peer_sid = token_sid(peer_token.get(), peer_buf);
        PSID self_sid = token_sid(self_token.get(), self_buf);
        return peer_sid && self_sid && EqualSid(peer_sid, self_sid);
    } catch (...) {
        return false;
    }
#else
    (void)client;
    return true;
#endif
#elif defined(__linux__)
    ucred cred{};
    socklen_t len = sizeof(cred);
    if (::getsockopt(client, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 &&
        len == sizeof(cred) && cred.uid == ::geteuid()) {
        out_pid = static_cast<int>(cred.pid);
        return true;
    }
    return false;
#else
    uid_t euid = 0;
    gid_t egid = 0;
    if (::getpeereid(client, &euid, &egid) != 0 || euid != ::geteuid()) return false;
#ifdef LOCAL_PEERPID
    pid_t peer_pid = -1;
    socklen_t pid_len = sizeof(peer_pid);
    if (::getsockopt(client, SOL_LOCAL, LOCAL_PEERPID, &peer_pid, &pid_len) == 0 && pid_len == sizeof(peer_pid)) {
        out_pid = static_cast<int>(peer_pid);
    }
#endif
    return true;
#endif
}
} // namespace

struct ControlServer::Impl {
    struct PendingClient {
        UniqueSocket socket;
        PeerCredentials peer;
        bool keep_alive = false;
        bool tcp_authed = false;
        std::string sticky_pane_token;
        std::string rx_buffer;
    };
    struct IdleKeepAlive {
        PendingClient client;
        std::chrono::steady_clock::time_point idle_deadline;
        bool retired = false;
    };
    struct IngressClient {
        PendingClient client;
        std::chrono::steady_clock::time_point deadline;
        std::size_t scan_offset = 0;
        bool retired = false;
    };
    static constexpr std::size_t max_unauthed_tcp_ingress = 64UZ;
    ServerOptions options;
    ContextHandler handler;
    std::string token;
    UniqueSocket unix_listener, tcp_listener;
    std::atomic<std::uint16_t> port{0};
    std::atomic<bool> stopping{false};
    std::stop_source read_stop, write_stop;
    bool bound = false;
    std::mutex mutex;
    std::condition_variable cv;
    WakeupHandle ingress_wakeup;
    WakeupHandle deferred_wakeup;
    WakeupHandle keepalive_wakeup;
    std::deque<PendingClient> unix_pending, tcp_pending;
    std::deque<IngressClient> incoming_ingress;
    std::size_t unauthed_tcp_ingress_count = 0;
    std::deque<IdleKeepAlive> incoming_keepalives;
    std::size_t keepalive_count = 0;
    std::size_t active_tcp_workers = 0;
    std::set<Socket> active;
    struct Deferred {
        PendingClient client;
        std::shared_future<Json> completion;
        std::function<void()> cancel;
        std::string wire;
        std::size_t sent = 0;
        std::chrono::steady_clock::time_point deadline;
        bool is_viewer = false;
        bool retired = false;
    };
    std::deque<Deferred> incoming_deferred;
    std::size_t deferred_count = 0;
    std::size_t viewer_deferred_count = 0;
#ifdef _WIN32
    win::Handle lock;
#else
    UniqueFd lock;
#endif
    std::jthread ingress_monitor;
    std::jthread completion_monitor;
    std::jthread keepalive_monitor;
    std::vector<std::jthread> workers;
    std::jthread acceptor;

    Impl(ServerOptions o, ContextHandler h) : options(std::move(o)), handler(std::move(h)) {}

    void start() {
        if (!options.max_deferred_requests || options.max_deferred_requests > 1024) {
            throw std::runtime_error("deferred request limit must be between 1 and 1024");
        }
        initialize_network();
        if (!options.unix_enabled && !options.tcp_port) throw std::runtime_error("TCP-only mode requires --tcp-port");
        const auto path = fs_path(options.socket_path);
        if (!path.is_absolute()) throw std::runtime_error("--socket must be an absolute path");
        sockaddr_un address{};
        if (options.unix_enabled) address = unix_address(options.socket_path);
        private_directory(fs_string(path.parent_path()));
        const auto lock_path = options.socket_path + ".lock";
#ifdef _WIN32
        win::PrivateSecurity security;
        lock.reset(CreateFileW(win::wide(lock_path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, security.get(), OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!lock) throw std::runtime_error("socket ownership lock is held or inaccessible");
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(lock.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            throw std::runtime_error("unsafe socket lock path");
        }
#else
        lock.reset(posix::open_create_private(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (!lock || flock(lock.get(), LOCK_EX | LOCK_NB) < 0) throw std::runtime_error("socket ownership lock is held or inaccessible");
        struct stat info{};
        if (fstat(lock.get(), &info) || !S_ISREG(info.st_mode) || info.st_uid != getuid()) {
            throw std::runtime_error("unsafe socket lock file");
        }
#endif
        // Never unlink an active endpoint, including a server that doesn't use our lock convention.
        if (options.unix_enabled) {
            UniqueSocket probe(create_socket(AF_UNIX, SOCK_STREAM, 0));
            if (!probe) throw std::runtime_error("AF_UNIX socket creation failed (OS error " + std::to_string(socket_error()) + ")");
            nonblocking(probe.get());
            int probe_error = 0;
            if (::connect(probe.get(), as_sockaddr(address), sizeof(address)) == 0) {
                throw std::runtime_error("socket already has a live server");
            }
            probe_error = socket_error();
            if (connect_in_progress(probe_error)) {
                std::array<PollFd, 1> p{PollFd{probe.get(), POLLOUT, 0}};
                if (poll_fds(p, 200) > 0) {
                    probe_error = read_socket_error(probe.get());
                    if (probe_error == 0) throw std::runtime_error("socket already has a live server");
                }
            }
#ifdef _WIN32
            const auto wide_socket = win::wide(options.socket_path);
            const auto attrs = GetFileAttributesW(wide_socket.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES) {
                if (probe_error != WSAECONNREFUSED) throw std::runtime_error("existing endpoint is not proven stale");
                win::Handle existing(CreateFileW(wide_socket.c_str(), FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
                FILE_ATTRIBUTE_TAG_INFO tag{};
                if (!existing || !GetFileInformationByHandleEx(existing.get(), FileAttributeTagInfo, &tag, sizeof(tag)) ||
                    tag.ReparseTag != IO_REPARSE_TAG_AF_UNIX) {
                    throw std::runtime_error("refusing to replace a non-socket file");
                }
                existing.reset();
                if (!DeleteFileW(wide_socket.c_str())) throw win::error("remove stale socket");
            }
#else
            if (probe_error != ECONNREFUSED && probe_error != ENOENT) {
                throw std::runtime_error("existing endpoint is not proven stale");
            }
            struct stat existing{};
            if (::lstat(options.socket_path.c_str(), &existing) == 0) {
                if (!S_ISSOCK(existing.st_mode) || existing.st_uid != getuid()) {
                    throw std::runtime_error("refusing to replace non-owned socket path");
                }
                if (::unlink(options.socket_path.c_str())) throw std::runtime_error("cannot remove stale socket");
            }
#endif
            unix_listener.reset(create_socket(AF_UNIX, SOCK_STREAM, 0));
#ifndef _WIN32
            if (unix_listener) std::ignore = ::fchmod(unix_listener.get(), 0600);
#endif
            if (!unix_listener || ::bind(unix_listener.get(), as_sockaddr(address), sizeof(address))) {
                throw std::runtime_error("AF_UNIX bind failed");
            }
            bound = true;
#ifdef _WIN32
            if (!SetFileSecurityW(wide_socket.c_str(),
                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                    security.get()->lpSecurityDescriptor)) {
                throw win::error("protect AF_UNIX socket");
            }
#else
            if (::chmod(options.socket_path.c_str(), 0600)) throw std::runtime_error("cannot protect socket");
#endif
            if (::listen(unix_listener.get(), 128)) throw std::runtime_error("AF_UNIX listen failed");
            nonblocking(unix_listener.get());
        }
        if (options.tcp_port) {
            tcp_listener.reset(create_socket(AF_INET, SOCK_STREAM, 0));
#ifdef _WIN32
            if (tcp_listener) {
                BOOL exclusive = TRUE;
                setsockopt(tcp_listener.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            }
#endif
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(*options.tcp_port);
            if (!tcp_listener || ::bind(tcp_listener.get(), as_sockaddr(addr), sizeof(addr)) || ::listen(tcp_listener.get(), 128)) {
                throw std::runtime_error("loopback TCP bind/listen failed");
            }
#ifdef _WIN32
            int len = sizeof(addr);
#else
            socklen_t len = sizeof(addr);
#endif
            if (getsockname(tcp_listener.get(), as_sockaddr(addr), &len)) throw std::runtime_error("getsockname failed");
            port.store(ntohs(addr.sin_port), std::memory_order_release);
            nonblocking(tcp_listener.get());
            // Write the token only after bind/listen succeed so a failed start
            // never overwrites a live daemon's token file.
            token = random_hex(32);
            if (options.token_path.empty()) options.token_path = fs_string(path.parent_path() / "shellstead.token");
            write_private_file(options.token_path, token + "\n");
        }
        keepalive_monitor = std::jthread([this] { monitor_keepalives(); });
        completion_monitor = std::jthread([this] { monitor(); });
        ingress_monitor = std::jthread([this] { monitor_ingress(); });
        for (int i = 0; i < 8; ++i) workers.emplace_back([this] { worker(); });
        const std::size_t pending_cap = std::min<std::size_t>(256UZ, std::max<std::size_t>(64UZ, options.max_deferred_requests + 16UZ));
        acceptor = std::jthread([this, pending_cap] {
            while (!stopping) {
                std::array<PollFd, 2> fds{};
                std::array<bool, 2> is_tcp{};
                std::size_t count = 0;
                if (unix_listener) fds.at(count++) = {unix_listener.get(), POLLIN, 0};
                if (tcp_listener) {
                    is_tcp.at(count) = true;
                    fds.at(count++) = {tcp_listener.get(), POLLIN, 0};
                }
                if (poll_fds(std::span<PollFd>(fds).first(count), 100) <= 0) continue;
                for (std::size_t i = 0; i < count; ++i) {
                    if (!(fds.at(i).revents & POLLIN)) continue;
#if defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
                    UniqueSocket client(::accept4(fds.at(i).fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
                    if (!client) continue;
#else
                    UniqueSocket client(::accept(fds.at(i).fd, nullptr, nullptr));
                    if (!client) continue;
                    try { nonblocking(client.get()); } catch (...) { continue; }
#endif
#if defined(__APPLE__)
                    int yes = 1;
                    setsockopt(client.get(), SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
                    int peer_pid = -1;
                    if (!is_tcp.at(i) && !verify_unix_peer(client.get(), peer_pid)) {
                        continue;
                    }
                    UniqueSocket rejected;
                    {
                        std::scoped_lock guard(mutex);
                        if (!stopping) {
                            const bool tcp_conn = is_tcp.at(i);
                            if (tcp_conn && (tcp_pending.size() >= pending_cap ||
                                             unauthed_tcp_ingress_count >= max_unauthed_tcp_ingress)) {
                                rejected = std::move(client);
                            } else if (!tcp_conn && unix_pending.size() >= pending_cap) {
                                rejected = std::move(client);
                            } else {
                                if (tcp_conn) ++unauthed_tcp_ingress_count;
                                const auto deadline = std::chrono::steady_clock::now() +
                                    std::chrono::seconds(tcp_conn ? 2 : 5);
                                incoming_ingress.push_back(
                                    {{std::move(client), PeerCredentials{peer_pid, tcp_conn}, false, false, {}, {}},
                                     deadline, 0, false});
                                ingress_wakeup.signal();
                            }
                        }
                    }
                    if (rejected) {
                        send_busy_best_effort(rejected.get());
                    }
                }
            }
        });
    }

    void worker() {
        const std::size_t max_tcp_workers = options.unix_enabled ? 4UZ : 8UZ;
        for (;;) {
            PendingClient pending;
            {
                std::unique_lock guard(mutex);
                cv.wait(guard, [this, max_tcp_workers] {
                    return stopping || !unix_pending.empty() || (!tcp_pending.empty() && active_tcp_workers < max_tcp_workers);
                });
                if (stopping) return;
                if (!unix_pending.empty()) {
                    pending = std::move(unix_pending.front());
                    unix_pending.pop_front();
                } else {
                    pending = std::move(tcp_pending.front());
                    tcp_pending.pop_front();
                    ++active_tcp_workers;
                }
                active.insert(pending.socket.get());
            }
            process_client(std::move(pending));
        }
    }

    void process_client(PendingClient pending) {
        const bool tcp = pending.peer.is_tcp;
        ScopeExit retire_active([this, &pending, tcp]() noexcept {
            std::scoped_lock guard(mutex);
            active.erase(pending.socket.get());
            if (tcp && active_tcp_workers > 0) --active_tcp_workers;
            pending.socket.reset();
            cv.notify_all();
        });
        Json response;
        bool parse_or_auth_failed = false;
        bool keep_alive = pending.keep_alive;
        try {
            const auto line = read_line_buffered(
                pending.socket.get(), pending.rx_buffer, request_limit, tcp ? 2 : 5, read_stop.get_token());
            auto request = parse_json_bounded(line);
            if (!request.is_object()) {
                response = failure("invalid request: expected object");
                parse_or_auth_failed = true;
            } else {
                const bool authed_now = !tcp || pending.tcp_authed ||
                    (request.contains("token") && request["token"].is_string() &&
                     same_token(request["token"].get_ref<const std::string&>(), token));
                if (!authed_now) {
                    response = failure("unauthorized");
                    parse_or_auth_failed = true;
                } else {
                    if (tcp) pending.tcp_authed = true;
                    if (const auto ka = request.find("keepAlive"); ka != request.end() && ka->is_boolean()) {
                        keep_alive = ka->get<bool>();
                    }
                    if (const auto pt = request.find("paneToken"); pt != request.end() && pt->is_string()) {
                        pending.sticky_pane_token = pt->get<std::string>();
                    } else if (keep_alive && !pending.sticky_pane_token.empty()) {
                        request["paneToken"] = pending.sticky_pane_token;
                    }
                    auto reply = handler(request, pending.peer);
                    if (!reply.completion.valid()) {
                        response = std::move(reply.response);
                    } else if (reply.completion.wait_for(std::chrono::milliseconds(1)) == std::future_status::ready) {
                        // Short off-model operations usually finish immediately; avoid the deferred poll interval.
                        response = reply.completion.get();
                    } else {
                        pending.keep_alive = keep_alive;
                        const bool is_viewer = reply.is_viewer;
                        {
                            std::scoped_lock transfer(mutex);
                            const bool has_slot = is_viewer
                                ? (viewer_deferred_count < options.max_viewer_deferred)
                                : (deferred_count < options.max_deferred_requests);
                            if (!stopping && has_slot) {
                                const Socket raw = pending.socket.get();
                                active.erase(raw);
                                if (tcp && active_tcp_workers > 0) --active_tcp_workers;
                                if (is_viewer) ++viewer_deferred_count;
                                else ++deferred_count;
                                retire_active.release(); // The monitor now exclusively owns this socket.
                                incoming_deferred.push_back(
                                    {std::move(pending), std::move(reply.completion), std::move(reply.cancel),
                                     {}, 0, {}, is_viewer, false});
                                cv.notify_all();
                                deferred_wakeup.signal();
                                return;
                            }
                        }
                        cancel_reply(reply.cancel);
                        response = failure(stopping ? "server stopping" : "too many deferred requests",
                                           stopping ? std::string_view{} : error_code::busy);
                        keep_alive = false;
                    }
                }
            }
        } catch (const std::exception& error) {
            response = failure(error.what());
            parse_or_auth_failed = true;
        }
        // A partially sent frame must only be closed, never followed by a
        // second envelope that could be mistaken for a successful reply.
        bool send_ok = false;
        try {
            send_all(pending.socket.get(), response_frame(response), 5, write_stop.get_token());
            send_ok = true;
        } catch (...) {}
        if (send_ok && keep_alive && !parse_or_auth_failed && !stopping) {
            pending.keep_alive = true;
            std::scoped_lock transfer(mutex);
            if (!stopping && keepalive_count < options.max_keepalive_connections) {
                const Socket raw = pending.socket.get();
                active.erase(raw);
                if (tcp && active_tcp_workers > 0) --active_tcp_workers;
                ++keepalive_count;
                retire_active.release(); // keepalive_monitor now owns this idle socket.
                const auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(std::max(100, options.keepalive_idle_ms));
                incoming_keepalives.push_back({std::move(pending), deadline, false});
                cv.notify_all();
                keepalive_wakeup.signal();
            }
        }
    }

    void monitor_ingress() {
        std::vector<IngressClient> entries;
        const std::size_t pending_cap = std::min<std::size_t>(
            256UZ, std::max<std::size_t>(64UZ, options.max_deferred_requests + 16UZ));
        std::array<char, 65536> chunk{};
        for (;;) {
            bool stop_seen = false;
            {
                std::scoped_lock guard(mutex);
                while (!incoming_ingress.empty()) {
                    entries.push_back(std::move(incoming_ingress.front()));
                    incoming_ingress.pop_front();
                }
                stop_seen = stopping.load(std::memory_order_relaxed);
            }
            if (stop_seen) {
                std::size_t dropped_unauthed = 0;
                for (auto& e : entries) {
                    if (e.client.peer.is_tcp && !e.client.tcp_authed) ++dropped_unauthed;
                    e.client.socket.reset();
                }
                entries.clear();
                if (dropped_unauthed > 0) {
                    std::scoped_lock guard(mutex);
                    unauthed_tcp_ingress_count = (unauthed_tcp_ingress_count >= dropped_unauthed)
                        ? (unauthed_tcp_ingress_count - dropped_unauthed) : 0;
                }
                return;
            }
            // Fast-path entries that already hold a complete frame in rx_buffer.
            const auto now = std::chrono::steady_clock::now();
            std::vector<PendingClient> ready_unix;
            std::vector<PendingClient> ready_tcp;
            std::size_t retired_unauthed = 0;
            std::size_t retired_count = 0;
            auto next_deadline = std::chrono::steady_clock::time_point::max();
            for (auto& entry : entries) {
                const auto nl = entry.client.rx_buffer.find('\n', entry.scan_offset);
                if (nl != std::string::npos) {
                    if (entry.client.peer.is_tcp && !entry.client.tcp_authed) ++retired_unauthed;
                    if (entry.client.peer.is_tcp) ready_tcp.push_back(std::move(entry.client));
                    else ready_unix.push_back(std::move(entry.client));
                    entry.retired = true;
                    ++retired_count;
                } else {
                    entry.scan_offset = entry.client.rx_buffer.size();
                    if (entry.deadline < next_deadline) next_deadline = entry.deadline;
                }
            }
            if (retired_count == 0) {
                int wait_ms = -1;
                if (next_deadline != std::chrono::steady_clock::time_point::max()) {
                    const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(next_deadline - now).count();
                    wait_ms = static_cast<int>(std::clamp<std::int64_t>(rem, 1, 1000));
                }
                std::vector<PollFd> polls;
                polls.reserve(entries.size() + 1);
                polls.push_back({ingress_wakeup.poll_fd(), POLLIN, 0});
                for (const auto& entry : entries) {
                    polls.push_back({entry.client.socket.get(), POLLIN, 0});
                }
                const int rc = poll_fds(polls, wait_ms);
                if (rc > 0 && (polls.at(0).revents & POLLIN) != 0) {
                    ingress_wakeup.drain();
                } else if (rc < 0 && !again(socket_error())) {
                    for (std::size_t i = 1; i < polls.size(); ++i) polls.at(i).revents = POLLERR;
                }
                const auto after = std::chrono::steady_clock::now();
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    auto& entry = entries.at(i);
                    const auto revents = polls.at(i + 1).revents;
                    bool drop = after >= entry.deadline || (revents & (POLLERR | POLLNVAL)) != 0;
                    std::string_view error_frame;
                    if (!drop && (revents & POLLIN) != 0) {
                        const int n = static_cast<int>(recv(entry.client.socket.get(), chunk.data(), static_cast<int>(chunk.size()), 0));
                        if (n > 0) {
                            entry.client.rx_buffer.append(chunk.data(), static_cast<std::size_t>(n));
                            const auto nl = entry.client.rx_buffer.find('\n', entry.scan_offset);
                            if (nl != std::string::npos) {
                                if (nl > request_limit) {
                                    error_frame = "{\"ok\":false,\"error\":\"JSON frame too large\"}\n";
                                    drop = true;
                                } else {
                                    if (entry.client.peer.is_tcp && !entry.client.tcp_authed) ++retired_unauthed;
                                    if (entry.client.peer.is_tcp) ready_tcp.push_back(std::move(entry.client));
                                    else ready_unix.push_back(std::move(entry.client));
                                    entry.retired = true;
                                    ++retired_count;
                                    continue;
                                }
                            } else {
                                entry.scan_offset = entry.client.rx_buffer.size();
                                if (entry.client.rx_buffer.size() > request_limit) {
                                    error_frame = "{\"ok\":false,\"error\":\"JSON frame too large\"}\n";
                                    drop = true;
                                }
                            }
                        } else if (n == 0 || !again(socket_error())) {
                            if (n == 0 && !entry.client.rx_buffer.empty()) {
                                error_frame = "{\"ok\":false,\"error\":\"connection ended mid-frame\"}\n";
                            }
                            drop = true;
                        }
                    } else if (!drop && (revents & POLLHUP) != 0) {
                        if (!entry.client.rx_buffer.empty()) {
                            error_frame = "{\"ok\":false,\"error\":\"connection ended mid-frame\"}\n";
                        }
                        drop = true;
                    }
                    if (drop) {
                        if (!error_frame.empty() && entry.client.socket) {
                            send_frame_best_effort(entry.client.socket.get(), error_frame);
                        }
                        if (entry.client.peer.is_tcp && !entry.client.tcp_authed) ++retired_unauthed;
                        entry.client.socket.reset();
                        entry.retired = true;
                        ++retired_count;
                    }
                }
            }
            if (retired_count > 0) {
                std::erase_if(entries, [](const IngressClient& e) { return e.retired; });
                std::vector<UniqueSocket> overflow;
                {
                    std::scoped_lock guard(mutex);
                    if (retired_unauthed > 0) {
                        unauthed_tcp_ingress_count = (unauthed_tcp_ingress_count >= retired_unauthed)
                            ? (unauthed_tcp_ingress_count - retired_unauthed) : 0;
                    }
                    for (auto& c : ready_unix) {
                        if (!stopping && unix_pending.size() < pending_cap) unix_pending.push_back(std::move(c));
                        else overflow.push_back(std::move(c.socket));
                    }
                    for (auto& c : ready_tcp) {
                        if (!stopping && tcp_pending.size() < pending_cap) tcp_pending.push_back(std::move(c));
                        else overflow.push_back(std::move(c.socket));
                    }
                    if (!ready_unix.empty() || !ready_tcp.empty()) cv.notify_all();
                }
                for (auto& s : overflow) {
                    if (s) send_busy_best_effort(s.get());
                }
            }
        }
    }

    void monitor_keepalives() {
        std::vector<IdleKeepAlive> entries;
        entries.reserve(options.max_keepalive_connections);
        for (;;) {
            bool stop_seen = false;
            {
                std::scoped_lock guard(mutex);
                while (!incoming_keepalives.empty()) {
                    entries.push_back(std::move(incoming_keepalives.front()));
                    incoming_keepalives.pop_front();
                }
                stop_seen = stopping.load(std::memory_order_relaxed);
            }
            if (stop_seen) {
                if (!entries.empty()) {
                    const std::size_t dropped = entries.size();
                    entries.clear();
                    std::scoped_lock guard(mutex);
                    keepalive_count -= dropped;
                    cv.notify_all();
                }
                return;
            }
            const auto now = std::chrono::steady_clock::now();
            auto next_deadline = std::chrono::steady_clock::time_point::max();
            for (const auto& entry : entries) {
                if (entry.idle_deadline < next_deadline) next_deadline = entry.idle_deadline;
            }
            int wait_ms = -1;
            if (next_deadline != std::chrono::steady_clock::time_point::max()) {
                const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(next_deadline - now).count();
                wait_ms = static_cast<int>(std::clamp<std::int64_t>(rem, 1, 1000));
            }
            std::vector<PollFd> polls;
            polls.reserve(entries.size() + 1);
            polls.push_back({keepalive_wakeup.poll_fd(), POLLIN, 0});
            for (const auto& entry : entries) {
                polls.push_back({entry.client.socket.get(), POLLIN, 0});
            }
            const int rc = poll_fds(polls, wait_ms);
            if (rc > 0 && (polls.at(0).revents & POLLIN) != 0) {
                keepalive_wakeup.drain();
            } else if (rc < 0 && !again(socket_error())) {
                for (std::size_t i = 1; i < polls.size(); ++i) polls.at(i).revents = POLLERR;
            }
            const auto after = std::chrono::steady_clock::now();
            std::vector<PendingClient> ready_ingress;
            std::size_t retired_count = 0;
            for (std::size_t i = 0; i < entries.size(); ++i) {
                auto& entry = entries.at(i);
                const auto revents = polls.at(i + 1).revents;
                const bool has_buffered = !entry.client.rx_buffer.empty();
                const bool has_error = !has_buffered && (revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
                if (has_error) {
                    entry.client.socket.reset();
                    entry.retired = true;
                    ++retired_count;
                    continue;
                }
                if (has_buffered || (revents & POLLIN) != 0) {
                    if (!has_buffered) {
                        char peek_byte = 0;
                        const auto n = recv(entry.client.socket.get(), &peek_byte, 1, MSG_PEEK);
                        if (n == 0 || (n < 0 && !again(socket_error()))) {
                            entry.client.socket.reset();
                            entry.retired = true;
                            ++retired_count;
                            continue;
                        }
                        if (n < 0) continue;
                    }
                    ready_ingress.push_back(std::move(entry.client));
                    entry.retired = true;
                    ++retired_count;
                    continue;
                }
                if (after >= entry.idle_deadline) {
                    entry.client.socket.reset();
                    entry.retired = true;
                    ++retired_count;
                }
            }
            if (retired_count > 0) {
                std::erase_if(entries, [](const IdleKeepAlive& entry) { return entry.retired; });
                std::scoped_lock guard(mutex);
                keepalive_count -= retired_count;
                for (auto& c : ready_ingress) {
                    if (!stopping) {
                        const auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::seconds(c.peer.is_tcp ? 2 : 5);
                        incoming_ingress.push_back({std::move(c), deadline, 0, false});
                    }
                }
                if (!ready_ingress.empty()) ingress_wakeup.signal();
                cv.notify_all();
            }
        }
    }

    void monitor() {
        // Only this thread closes or polls admitted sockets. stop() never closes
        // them, so an fd cannot be reused underneath a monitor poll snapshot.
        std::vector<Deferred> entries;
        entries.reserve(options.max_deferred_requests + options.max_viewer_deferred);
        std::size_t buffered = 0;
        auto stop_deadline = std::chrono::steady_clock::time_point::max();
        for (;;) {
            bool stop_seen = false;
            {
                std::scoped_lock guard(mutex);
                while (!incoming_deferred.empty()) {
                    entries.push_back(std::move(incoming_deferred.front()));
                    incoming_deferred.pop_front();
                }
                stop_seen = stopping.load(std::memory_order_relaxed);
            }
            const auto now = std::chrono::steady_clock::now();
            if (stop_seen && stop_deadline == std::chrono::steady_clock::time_point::max()) {
                stop_deadline = now + std::chrono::milliseconds(100);
            }
            if (entries.empty()) {
                if (stop_seen) return;
                std::array<PollFd, 1> wp{PollFd{deferred_wakeup.poll_fd(), POLLIN, 0}};
                if (poll_fds(wp, -1) > 0 && (wp.at(0).revents & POLLIN) != 0) {
                    deferred_wakeup.drain();
                }
                continue;
            }
            std::vector<PollFd> polls;
            polls.reserve(entries.size() + 1);
            polls.push_back({deferred_wakeup.poll_fd(), POLLIN, 0});
            for (const auto& entry : entries) {
                polls.push_back({entry.client.socket.get(), static_cast<short>(POLLIN | (entry.wire.empty() ? 0 : POLLOUT)), 0});
            }
            // Futures have no socket readiness notification; bounded 5 ms wait only when deferred requests exist.
            const int rc = poll_fds(polls, 5);
            if (rc > 0 && (polls.at(0).revents & POLLIN) != 0) {
                deferred_wakeup.drain();
            } else if (rc < 0 && !again(socket_error())) {
                for (std::size_t i = 1; i < polls.size(); ++i) polls.at(i).revents = POLLERR;
            }
            std::size_t retired_agent = 0;
            std::size_t retired_viewer = 0;
            for (std::size_t i = 0; i < entries.size(); ++i) {
                auto& entry = entries.at(i);
                const auto ready = polls.at(i + 1).revents;
                bool remove = (ready & (POLLERR | POLLHUP | POLLNVAL)) != 0;
                bool completed_cleanly = false;
                if (!remove && (ready & POLLIN)) {
                    char byte = 0;
                    const auto n = recv(entry.client.socket.get(), &byte, 1, MSG_PEEK);
                    remove = n >= 0 || !again(socket_error());
                }
                if (!remove && entry.completion.valid()) {
                    if (entry.completion.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
                        Json result;
                        try { result = entry.completion.get(); }
                        catch (const std::exception& error) { result = failure(error.what()); }
                        catch (...) { result = failure("deferred request failed"); }
                        entry.completion = {};
                        entry.cancel = {}; // Completion won the cancellation race.
                        entry.wire = response_frame(result);
                        // Bound the aggregate output held by slow readers, in
                        // addition to the existing per-response limit.
                        if (buffered + entry.wire.size() > response_limit + 1) {
                            entry.wire = response_frame(failure("deferred response buffer limit reached"));
                        }
                        buffered += entry.wire.size();
                        entry.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    } else if (stop_seen) {
                        remove = true;
                    }
                }
                if (!remove && !entry.wire.empty()) {
                    if (std::chrono::steady_clock::now() >= std::min(entry.deadline, stop_deadline)) {
                        remove = true;
                    } else {
#ifdef MSG_NOSIGNAL
                        constexpr int flags = MSG_NOSIGNAL;
#else
                        constexpr int flags = 0;
#endif
                        const auto remaining = std::string_view(entry.wire).substr(entry.sent, 65536);
                        const auto n = send(entry.client.socket.get(), remaining.data(), static_cast<int>(remaining.size()), flags);
                        if (n > 0) {
                            entry.sent += static_cast<std::size_t>(n);
                            if (entry.sent == entry.wire.size()) {
                                remove = true;
                                completed_cleanly = true;
                            }
                        } else if (!n || !again(socket_error())) {
                            remove = true;
                        }
                    }
                }
                if (remove) {
                    cancel_reply(entry.cancel); // No transport mutex is held.
                    buffered -= entry.wire.size();
                    if (completed_cleanly && entry.client.keep_alive && !stopping.load(std::memory_order_relaxed)) {
                        std::scoped_lock transfer(mutex);
                        if (!stopping && keepalive_count < options.max_keepalive_connections) {
                            ++keepalive_count;
                            const auto deadline = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(std::max(100, options.keepalive_idle_ms));
                            incoming_keepalives.push_back({std::move(entry.client), deadline, false});
                            keepalive_wakeup.signal();
                        } else {
                            entry.client.socket.reset();
                        }
                    } else {
                        entry.client.socket.reset();
                    }
                    entry.retired = true;
                    if (entry.is_viewer) ++retired_viewer;
                    else ++retired_agent;
                }
            }
            if (retired_agent > 0 || retired_viewer > 0) {
                std::erase_if(entries, [](const Deferred& entry) { return entry.retired; });
                std::scoped_lock guard(mutex);
                deferred_count -= retired_agent;
                viewer_deferred_count -= retired_viewer;
                cv.notify_all();
            }
        }
    }

    void stop() noexcept {
        read_stop.request_stop();
        {
            std::scoped_lock guard(mutex);
            stopping = true;
        }
        cv.notify_all();
        ingress_wakeup.signal();
        deferred_wakeup.signal();
        keepalive_wakeup.signal();
        if (acceptor.joinable()) acceptor.join();
        if (ingress_monitor.joinable()) ingress_monitor.join();
        {
            std::unique_lock guard(mutex);
            unix_pending.clear();
            tcp_pending.clear();
            // Give already-dispatched short replies (including shutdown) a bounded flush window.
            cv.wait_for(guard, std::chrono::milliseconds(100), [this] { return active.empty(); });
            write_stop.request_stop();
            for (const auto client : active) shutdown_socket(client);
        }
        for (auto& w : workers) if (w.joinable()) w.join();
        workers.clear();
        // Join completion_monitor BEFORE keepalive_monitor so neither workers nor
        // completion_monitor can push into incoming_keepalives after it exits.
        if (completion_monitor.joinable()) completion_monitor.join();
        if (keepalive_monitor.joinable()) keepalive_monitor.join();
        {
            std::scoped_lock guard(mutex);
            incoming_keepalives.clear();
            keepalive_count = 0;
        }
        secure_zero(std::as_writable_bytes(std::span<char>(token.data(), token.size())));
        token.clear();
        unix_listener.reset();
        tcp_listener.reset();
        if (bound) {
#ifdef _WIN32
            DeleteFileW(win::wide(options.socket_path).c_str());
#else
            ::unlink(options.socket_path.c_str());
#endif
            bound = false;
        }
        lock.reset();
        // Keep the ownership lock inode; unlinking it would race a new instance acquiring it.
    }
};

ControlServer::ControlServer(ServerOptions options, Handler handler)
    : impl_(std::make_unique<Impl>(std::move(options),
          [h = std::move(handler)](const Json& req, const PeerCredentials&) { return h(req); })) {}
ControlServer::ControlServer(ServerOptions options, ContextHandler handler)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(handler))) {}
ControlServer::~ControlServer() { stop(); }
void ControlServer::start() { try { impl_->start(); } catch (...) { impl_->stop(); throw; } }
void ControlServer::stop() noexcept { impl_->stop(); }
std::uint16_t ControlServer::tcp_port() const { return impl_->port.load(std::memory_order_acquire); }
std::size_t ControlServer::deferred_requests() const {
    std::scoped_lock guard(impl_->mutex);
    return impl_->deferred_count;
}

std::string rpc(std::string_view endpoint, const Json& request, int timeout_seconds, std::stop_token cancel) {
    initialize_network();
    auto payload = request.dump();
    if (payload.size() > request_limit) throw std::runtime_error("request too large");
    UniqueSocket socket;
    if (endpoint.starts_with("tcp://")) {
        constexpr std::string_view prefix = "tcp://127.0.0.1:";
        if (!endpoint.starts_with(prefix)) throw std::runtime_error("bridge endpoint must be tcp://127.0.0.1:PORT");
        unsigned port = 0;
        const auto tail = endpoint.substr(prefix.size());
        if (!parse_uint(tail, port) || port == 0 || port > 65535) throw std::runtime_error("invalid TCP port");
        socket.reset(create_socket(AF_INET, SOCK_STREAM, 0));
        if (!socket) throw std::runtime_error("TCP socket creation failed");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(static_cast<std::uint16_t>(port));
        connect_nonblocking(socket.get(), as_sockaddr(addr), sizeof(addr), timeout_seconds, cancel, "TCP connect failed");
    } else {
        const auto address = unix_address(endpoint);
        socket.reset(create_socket(AF_UNIX, SOCK_STREAM, 0));
        if (!socket) throw std::runtime_error("AF_UNIX socket creation failed: " + std::string(endpoint));
        connect_nonblocking(socket.get(), as_sockaddr(address), sizeof(address), timeout_seconds, cancel,
                            "AF_UNIX connect failed: " + std::string(endpoint));
    }
    payload.push_back('\n');
    send_all(socket.get(), payload, timeout_seconds, cancel);
    return read_line(socket.get(), response_limit, timeout_seconds, cancel);
}

struct KeepAliveClient::Impl {
    std::string endpoint;
    std::mutex mutex;
    UniqueSocket socket;
    std::string rx_buffer;

    explicit Impl(std::string ep) : endpoint(std::move(ep)) {}

    void connect_locked(int timeout_seconds, std::stop_token cancel) {
        initialize_network();
        rx_buffer.clear();
        if (endpoint.starts_with("tcp://")) {
            constexpr std::string_view prefix = "tcp://127.0.0.1:";
            if (!endpoint.starts_with(prefix)) throw std::runtime_error("bridge endpoint must be tcp://127.0.0.1:PORT");
            unsigned port = 0;
            const auto tail = std::string_view(endpoint).substr(prefix.size());
            if (!parse_uint(tail, port) || port == 0 || port > 65535) throw std::runtime_error("invalid TCP port");
            socket.reset(create_socket(AF_INET, SOCK_STREAM, 0));
            if (!socket) throw std::runtime_error("TCP socket creation failed");
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(static_cast<std::uint16_t>(port));
            connect_nonblocking(socket.get(), as_sockaddr(addr), sizeof(addr), timeout_seconds, cancel, "TCP connect failed");
        } else {
            const auto address = unix_address(endpoint);
            socket.reset(create_socket(AF_UNIX, SOCK_STREAM, 0));
            if (!socket) throw std::runtime_error("AF_UNIX socket creation failed: " + endpoint);
            connect_nonblocking(socket.get(), as_sockaddr(address), sizeof(address), timeout_seconds, cancel,
                                "AF_UNIX connect failed: " + endpoint);
        }
    }

    std::string send_once(const std::string& framed, int timeout_seconds, std::stop_token cancel) {
        send_all(socket.get(), framed, timeout_seconds, cancel);
        return read_line_buffered(socket.get(), rx_buffer, response_limit, timeout_seconds, cancel);
    }
};

KeepAliveClient::KeepAliveClient(std::string endpoint)
    : impl_(std::make_unique<Impl>(std::move(endpoint))) {}
KeepAliveClient::~KeepAliveClient() noexcept = default;

void KeepAliveClient::close() noexcept {
    std::scoped_lock lock(impl_->mutex);
    impl_->socket.reset();
    impl_->rx_buffer.clear();
}

std::string KeepAliveClient::rpc(const Json& request, int timeout_seconds, std::stop_token cancel, bool read_only) {
    Json framed_req = request;
    framed_req["keepAlive"] = true;
    auto payload = framed_req.dump();
    if (payload.size() > request_limit) throw std::runtime_error("request too large");
    payload.push_back('\n');

    std::scoped_lock lock(impl_->mutex);
    bool reused = static_cast<bool>(impl_->socket);
    // Detect already-closed idle sockets BEFORE sending any bytes so even
    // mutating RPCs reconnect cleanly without risking duplicate execution.
    if (reused && impl_->rx_buffer.empty() && peer_closed_before_send(impl_->socket.get())) {
        impl_->socket.reset();
        reused = false;
    }
    if (!reused) {
        impl_->connect_locked(timeout_seconds, cancel);
    }
    try {
        return impl_->send_once(payload, timeout_seconds, cancel);
    } catch (const DisconnectedBeforeReply&) {
        impl_->socket.reset();
        impl_->rx_buffer.clear();
        if (!reused || !read_only || cancel.stop_requested()) throw;
        impl_->connect_locked(timeout_seconds, cancel);
        try {
            return impl_->send_once(payload, timeout_seconds, cancel);
        } catch (...) {
            impl_->socket.reset();
            impl_->rx_buffer.clear();
            throw;
        }
    } catch (...) {
        impl_->socket.reset();
        impl_->rx_buffer.clear();
        throw;
    }
}

} // namespace shellstead
