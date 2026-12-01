#include "shellstead/ipc.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include "windows_util.hpp"
using Socket = SOCKET;
constexpr Socket bad_socket = INVALID_SOCKET;
using PollFd = WSAPOLLFD;
static void close_socket(Socket s) { closesocket(s); }
static int socket_error() { return WSAGetLastError(); }
static bool again(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR; }
static int poll_fds(PollFd* p, unsigned long n, int ms) { return WSAPoll(p, n, ms); }
static void shutdown_socket(Socket s) { shutdown(s, SD_BOTH); }
static Socket create_socket(int domain, int type, int protocol) { return ::socket(domain, type, protocol); }
static void nonblocking(Socket s) { u_long value = 1; if (ioctlsocket(s, FIONBIO, &value)) throw std::runtime_error("ioctlsocket failed"); }
#else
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
static void close_socket(Socket s) { ::close(s); }
static int socket_error() { return errno; }
static bool again(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
static int poll_fds(PollFd* p, unsigned long n, int ms) { return ::poll(p, n, ms); }
static void shutdown_socket(Socket s) { shutdown(s, SHUT_RDWR); }
static Socket create_socket(int domain, int type, int protocol) {
#if defined(__linux__) && defined(SOCK_CLOEXEC)
    return ::socket(domain, type | SOCK_CLOEXEC, protocol);
#else
    Socket s = ::socket(domain, type, protocol);
    if (s != bad_socket && ::fcntl(s, F_SETFD, FD_CLOEXEC) < 0) { // NOLINT(cppcoreguidelines-pro-type-vararg)
        ::close(s);
        return bad_socket;
    }
    return s;
#endif
}
static void nonblocking(Socket s) {
    const int flags = ::fcntl(s, F_GETFL); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (flags < 0 || ::fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0 || // NOLINT(cppcoreguidelines-pro-type-vararg)
        ::fcntl(s, F_SETFD, FD_CLOEXEC) < 0) // NOLINT(cppcoreguidelines-pro-type-vararg)
        throw std::runtime_error("fcntl(socket) failed");
}
#endif

namespace shellstead {
namespace {
void initialize_network() {
#ifdef _WIN32
    struct Runtime {
        Runtime() { WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed"); }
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
struct SocketGuard {
    Socket fd = bad_socket;
    SocketGuard() = default;
    explicit SocketGuard(Socket value) noexcept : fd(value) {}
    ~SocketGuard() { if (fd != bad_socket) close_socket(fd); }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    SocketGuard(SocketGuard&&) = delete;
    SocketGuard& operator=(SocketGuard&&) = delete;
};
sockaddr_un unix_address(const std::string& path) {
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof(address.sun_path) || path.find('\0') != std::string::npos)
        throw std::runtime_error("invalid or overlong AF_UNIX socket path");
    std::ranges::copy(path, std::span<char>(address.sun_path).begin());
#ifdef __APPLE__
    address.sun_len = static_cast<unsigned char>(offsetof(sockaddr_un, sun_path) + path.size() + 1);
#endif
    return address;
}
std::string read_line(Socket socket, std::size_t cap, int timeout_seconds = 5, std::stop_token cancel = {}) {
    const auto deadline = timeout_seconds > 0 ? std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds)
                                            : std::chrono::steady_clock::time_point::max();
    std::string buffer; std::array<char, 65536> chunk{};
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancel.stop_requested()) throw std::runtime_error("request cancelled");
        PollFd p{socket, POLLIN, 0}; const int ready = poll_fds(&p, 1, 100);
        if (ready < 0) { if (again(socket_error())) continue; throw std::runtime_error("poll failed"); }
        if (!ready) continue;
        const int n = static_cast<int>(recv(socket, chunk.data(), static_cast<int>(chunk.size()), 0));
        if (n < 0 && again(socket_error())) continue;
        if (n <= 0) throw std::runtime_error("connection ended before newline");
        const std::string_view received(chunk.data(), static_cast<std::size_t>(n));
        const auto newline = received.find('\n');
        buffer.append(received.substr(0, newline));
        if (buffer.size() > cap) throw std::runtime_error("JSON frame too large");
        if (newline != std::string_view::npos) return buffer;
    }
    throw std::runtime_error("JSON frame timeout");
}
void send_all(Socket socket, std::string_view bytes, int timeout_seconds = 5, std::stop_token cancel = {}) {
    const int effective_timeout = timeout_seconds > 0 ? timeout_seconds : 5;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(effective_timeout);
#if defined(__APPLE__)
    int yes = 1; setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    while (!bytes.empty()) {
        if (cancel.stop_requested()) throw std::runtime_error("request cancelled");
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("response write timeout");
        PollFd p{socket, POLLOUT, 0}; int ready = poll_fds(&p, 1, 50);
        if (ready < 0 && again(socket_error())) continue;
        if (ready < 0) throw std::runtime_error("write poll failed");
        if (!ready) continue;
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        int n = static_cast<int>(send(socket, bytes.data(), static_cast<int>(std::min<std::size_t>(bytes.size(), 65536)), flags));
        if (n < 0 && again(socket_error())) continue;
        if (n <= 0) throw std::runtime_error("socket write failed");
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
                         int timeout_seconds, std::stop_token cancel, const std::string& label) {
    nonblocking(fd);
#ifdef _WIN32
    const int len = static_cast<int>(addr_len);
#else
    const auto len = static_cast<socklen_t>(addr_len);
#endif
    if (::connect(fd, addr, len) == 0) return;
    const int err = socket_error();
    if (!connect_in_progress(err)) throw std::runtime_error(label + " (OS error " + std::to_string(err) + ")");
    const int effective_timeout = timeout_seconds > 0 ? timeout_seconds : 5;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(effective_timeout);
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancel.stop_requested()) throw std::runtime_error("request cancelled");
        PollFd p{fd, POLLOUT, 0};
        const int ready = poll_fds(&p, 1, 50);
        if (ready < 0) {
            if (again(socket_error())) continue;
            throw std::runtime_error(label);
        }
        if (ready == 0) continue;
        const int pending_error = read_socket_error(fd);
        if (pending_error == 0) return;
        throw std::runtime_error(label + " (OS error " + std::to_string(pending_error) + ")");
    }
    throw std::runtime_error(label + " timed out");
}
bool same_token(const std::string& received, const std::string& expected) {
    unsigned diff = static_cast<unsigned>(received.size() ^ expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) diff |= expected[i] ^ (i < received.size() ? received[i] : 0);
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
    if (callback) { try { callback(); } catch (...) {} }
}
}

struct ControlServer::Impl {
    ServerOptions options;
    Handler handler;
    std::string token;
    Socket unix_listener = bad_socket, tcp_listener = bad_socket;
    std::uint16_t port = 0;
    std::atomic<bool> stopping{false};
    std::stop_source server_stop;
    bool bound = false;
    std::mutex mutex;
    std::condition_variable cv;
    std::condition_variable deferred_cv;
    std::deque<std::pair<Socket, bool>> pending;
    std::set<Socket> active;
    struct Deferred {
        Socket client;
        std::shared_future<Json> completion;
        std::function<void()> cancel;
        std::string wire;
        std::size_t sent = 0;
        std::chrono::steady_clock::time_point deadline;
    };
    std::deque<Deferred> incoming_deferred;
    std::size_t deferred_count = 0;
#ifdef _WIN32
    win::Handle lock;
#else
    int lock = -1;
#endif
    std::jthread completion_monitor;
    std::vector<std::jthread> workers;
    std::jthread acceptor;
    Impl(ServerOptions o, Handler h) : options(std::move(o)), handler(std::move(h)) {}
    void start() {
        if (!options.max_deferred_requests || options.max_deferred_requests > 1024)
            throw std::runtime_error("deferred request limit must be between 1 and 1024");
        initialize_network();
        if (!options.unix_enabled && !options.tcp_port) throw std::runtime_error("TCP-only mode requires --tcp-port");
        auto path = fs_path(options.socket_path);
        if (!path.is_absolute()) throw std::runtime_error("--socket must be an absolute path");
        sockaddr_un address{};
        if (options.unix_enabled) address = unix_address(options.socket_path); // validate before creating files
        private_directory(fs_string(path.parent_path()));
        auto lock_path = options.socket_path + ".lock";
#ifdef _WIN32
        win::PrivateSecurity security;
        lock.reset(CreateFileW(win::wide(lock_path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, security.get(), OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!lock) throw std::runtime_error("socket ownership lock is held or inaccessible");
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(lock.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("unsafe socket lock path");
#else
        lock = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600); // NOLINT(cppcoreguidelines-pro-type-vararg)
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) throw std::runtime_error("socket ownership lock is held or inaccessible");
        struct stat info{};
        if (fstat(lock, &info) || !S_ISREG(info.st_mode) || info.st_uid != getuid()) throw std::runtime_error("unsafe socket lock file");
#endif
        // Never unlink an active endpoint, including a server that doesn't use our lock convention.
        if (options.unix_enabled) {
        SocketGuard probe{create_socket(AF_UNIX, SOCK_STREAM, 0)};
        if (probe.fd == bad_socket) throw std::runtime_error("AF_UNIX socket creation failed (OS error " + std::to_string(socket_error()) + ")");
        nonblocking(probe.fd);
        int probe_error = 0;
        if (::connect(probe.fd, as_sockaddr(address), sizeof(address)) == 0)
            throw std::runtime_error("socket already has a live server");
        probe_error = socket_error();
        if (connect_in_progress(probe_error)) {
            PollFd p{probe.fd, POLLOUT, 0};
            if (poll_fds(&p, 1, 200) > 0) {
                probe_error = read_socket_error(probe.fd);
                if (probe_error == 0) throw std::runtime_error("socket already has a live server");
            }
        }
#ifdef _WIN32
        auto attrs = GetFileAttributesW(win::wide(options.socket_path).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            if (probe_error != WSAECONNREFUSED) throw std::runtime_error("existing endpoint is not proven stale");
            win::Handle existing(CreateFileW(win::wide(options.socket_path).c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            FILE_ATTRIBUTE_TAG_INFO tag{};
            if (!existing || !GetFileInformationByHandleEx(existing.get(), FileAttributeTagInfo, &tag, sizeof(tag)) ||
                tag.ReparseTag != IO_REPARSE_TAG_AF_UNIX) throw std::runtime_error("refusing to replace a non-socket file");
            existing.reset();
            if (!DeleteFileW(win::wide(options.socket_path).c_str())) throw win::error("remove stale socket");
        }
#else
        if (probe_error != ECONNREFUSED && probe_error != ENOENT)
            throw std::runtime_error("existing endpoint is not proven stale");
        struct stat existing{};
        if (::lstat(options.socket_path.c_str(), &existing) == 0) {
            if (!S_ISSOCK(existing.st_mode) || existing.st_uid != getuid()) throw std::runtime_error("refusing to replace non-owned socket path");
            if (::unlink(options.socket_path.c_str())) throw std::runtime_error("cannot remove stale socket");
        }
#endif
        unix_listener = create_socket(AF_UNIX, SOCK_STREAM, 0);
#ifndef _WIN32
        if (unix_listener != bad_socket) (void)::fchmod(unix_listener, 0600);
#endif
        if (unix_listener == bad_socket || ::bind(unix_listener, as_sockaddr(address), sizeof(address)))
            throw std::runtime_error("AF_UNIX bind failed");
        bound = true;
#ifdef _WIN32
        if (!SetFileSecurityW(win::wide(options.socket_path).c_str(),
                DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                security.get()->lpSecurityDescriptor)) throw win::error("protect AF_UNIX socket");
#else
        if (::chmod(options.socket_path.c_str(), 0600)) throw std::runtime_error("cannot protect socket");
#endif
        if (::listen(unix_listener, 64)) throw std::runtime_error("AF_UNIX listen failed");
        nonblocking(unix_listener);
        }
        if (options.tcp_port) {
            token = random_hex(32);
            if (options.token_path.empty()) options.token_path = fs_string(path.parent_path() / "shellstead.token");
            write_private_file(options.token_path, token + "\n");
            tcp_listener = create_socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
            if (tcp_listener != bad_socket) {
                BOOL exclusive = TRUE;
                setsockopt(tcp_listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            }
#endif
            sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); addr.sin_port = htons(*options.tcp_port);
            if (tcp_listener == bad_socket || ::bind(tcp_listener, as_sockaddr(addr), sizeof(addr)) || ::listen(tcp_listener, 64))
                throw std::runtime_error("loopback TCP bind/listen failed");
#ifdef _WIN32
            int len = sizeof(addr);
#else
            socklen_t len = sizeof(addr);
#endif
            if (getsockname(tcp_listener, as_sockaddr(addr), &len)) throw std::runtime_error("getsockname failed");
            port = ntohs(addr.sin_port); nonblocking(tcp_listener);
        }
        completion_monitor = std::jthread([this] { monitor(); });
        for (int i = 0; i < 8; ++i) workers.emplace_back([this] { worker(); });
        acceptor = std::jthread([this] {
            while (!stopping) {
                std::array<PollFd, 2> fds{}; std::array<bool, 2> is_tcp{}; std::size_t count = 0;
                if (unix_listener != bad_socket) { fds.at(count) = {unix_listener, POLLIN, 0}; ++count; }
                if (tcp_listener != bad_socket) { is_tcp.at(count) = true; fds.at(count) = {tcp_listener, POLLIN, 0}; ++count; }
                if (poll_fds(fds.data(), static_cast<unsigned long>(count), 100) <= 0) continue;
                for (std::size_t i = 0; i < count; ++i) if (fds.at(i).revents & POLLIN) {
#if defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
                    auto client = ::accept4(fds.at(i).fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (client == bad_socket) continue;
#else
                    auto client = ::accept(fds.at(i).fd, nullptr, nullptr); if (client == bad_socket) continue;
                    try { nonblocking(client); } catch (...) { close_socket(client); continue; }
#endif
#if defined(__APPLE__)
                    int yes = 1; setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
                    std::scoped_lock guard(mutex);
                    if (stopping || pending.size() >= 64) close_socket(client);
                    else { pending.emplace_back(client, is_tcp.at(i)); cv.notify_one(); }
                }
            }
        });
    }
    void worker() {
        for (;;) {
            std::unique_lock guard(mutex);
            cv.wait(guard, [this] { return stopping || !pending.empty(); });
            if (stopping) return;
            auto [client, tcp] = pending.front(); pending.pop_front(); active.insert(client); guard.unlock();
            Json response;
            try {
                auto line = read_line(client, request_limit, 5, server_stop.get_token());
                auto request = parse_json_bounded(line);
                if (!request.is_object()) response = failure("invalid request: expected object");
                else if (tcp && (!request.contains("token") || !request["token"].is_string() || !same_token(request["token"].get<std::string>(), token)))
                    response = failure("unauthorized");
                else {
                    auto reply = handler(request);
                    if (!reply.completion.valid()) response = std::move(reply.response);
                    // Short off-model operations usually finish immediately. A
                    // bounded grace avoids the deferred poll interval for those
                    // replies without pinning a worker to a long-lived waiter.
                    else if (reply.completion.wait_for(std::chrono::milliseconds(1)) == std::future_status::ready)
                        response = reply.completion.get();
                    else {
                        bool admitted = false;
                        {
                            std::scoped_lock transfer(mutex);
                            if (!stopping && deferred_count < options.max_deferred_requests) {
                                incoming_deferred.push_back({client, std::move(reply.completion), std::move(reply.cancel), {}, 0, {}});
                                ++deferred_count;
                                active.erase(client);
                                admitted = true;
                                cv.notify_all();
                                deferred_cv.notify_one();
                            }
                        }
                        if (admitted) continue; // The monitor now exclusively owns this socket.
                        cancel_reply(reply.cancel);
                        response = failure(stopping ? "server stopping" : "too many deferred requests");
                    }
                }
            } catch (const std::exception& error) { response = failure(error.what()); }
            // A partially sent frame must only be closed, never followed by a
            // second envelope that could be mistaken for a successful reply.
            try { send_all(client, response_frame(response), 5, server_stop.get_token()); } catch (...) {}
            guard.lock(); active.erase(client); close_socket(client); cv.notify_all();
        }
    }
    void monitor() {
        // Only this thread closes or polls admitted sockets. stop() never closes
        // them, so an fd cannot be reused underneath a monitor poll snapshot.
        std::vector<Deferred> entries;
        entries.reserve(options.max_deferred_requests);
        std::size_t buffered = 0;
        auto stop_deadline = std::chrono::steady_clock::time_point::max();
        for (;;) {
            {
                std::unique_lock guard(mutex);
                if (entries.empty())
                    deferred_cv.wait_for(guard, std::chrono::milliseconds(5), [this] { return stopping || !incoming_deferred.empty(); });
                while (!incoming_deferred.empty()) {
                    entries.push_back(std::move(incoming_deferred.front()));
                    incoming_deferred.pop_front();
                }
            }
            const auto now = std::chrono::steady_clock::now();
            if (stopping && stop_deadline == std::chrono::steady_clock::time_point::max())
                stop_deadline = now + std::chrono::milliseconds(100);
            if (entries.empty()) {
                if (stopping) return;
                continue;
            }
            std::vector<PollFd> polls;
            polls.reserve(entries.size());
            for (const auto& entry : entries)
                polls.push_back({entry.client, static_cast<short>(POLLIN | (entry.wire.empty() ? 0 : POLLOUT)), 0});
            // Futures have no socket readiness notification. The bounded poll
            // also detects their completion and new arrivals within 5 ms.
            if (poll_fds(polls.data(), static_cast<unsigned long>(polls.size()), 5) < 0 && !again(socket_error())) {
                for (auto& p : polls) p.revents = POLLERR;
            }
            for (std::size_t i = entries.size(); i-- > 0;) {
                auto& entry = entries[i];
                const auto ready = polls[i].revents;
                bool remove = (ready & (POLLERR | POLLHUP | POLLNVAL)) != 0;
                if (!remove && (ready & POLLIN)) {
                    char byte = 0;
                    const auto n = recv(entry.client, &byte, 1, MSG_PEEK);
                    // There is exactly one request per connection. EOF and
                    // trailing input both abandon this deferred response.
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
                        // addition to the existing per-response limit. Small
                        // overload envelopes add at most one per registry slot.
                        if (buffered + entry.wire.size() > response_limit + 1)
                            entry.wire = response_frame(failure("deferred response buffer limit reached"));
                        buffered += entry.wire.size();
                        entry.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    } else if (stopping) remove = true;
                }
                if (!remove && !entry.wire.empty()) {
                    if (std::chrono::steady_clock::now() >= std::min(entry.deadline, stop_deadline)) remove = true;
                    else {
                        // One nonblocking chunk per entry per pass: a slow
                        // reader cannot monopolize the completion service.
#ifdef MSG_NOSIGNAL
                        constexpr int flags = MSG_NOSIGNAL;
#else
                        constexpr int flags = 0;
#endif
                        const auto remaining = std::string_view(entry.wire).substr(entry.sent, 65536);
                        const auto n = send(entry.client, remaining.data(), static_cast<int>(remaining.size()), flags);
                        if (n > 0) { entry.sent += static_cast<std::size_t>(n); remove = entry.sent == entry.wire.size(); }
                        else if (!n || !again(socket_error())) remove = true;
                    }
                }
                if (remove) {
                    cancel_reply(entry.cancel); // No transport mutex is held.
                    buffered -= entry.wire.size();
                    close_socket(entry.client);
                    entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
                    std::scoped_lock guard(mutex);
                    --deferred_count;
                    cv.notify_all();
                }
            }
        }
    }
    void stop() noexcept {
        server_stop.request_stop();
        { std::scoped_lock guard(mutex); stopping = true; }
        cv.notify_all(); deferred_cv.notify_all();
        if (acceptor.joinable()) acceptor.join();
        {
            std::unique_lock guard(mutex);
            for (auto [client, tcp] : pending) { (void)tcp; close_socket(client); } pending.clear();
            // Give already-dispatched short replies (including shutdown) a bounded flush window.
            cv.wait_for(guard, std::chrono::milliseconds(100), [this] { return active.empty(); });
            for (auto client : active) shutdown_socket(client);
        }
        for (auto& worker : workers) if (worker.joinable()) worker.join();
        workers.clear();
        if (completion_monitor.joinable()) completion_monitor.join();
        for (Socket* socket : {&unix_listener, &tcp_listener}) if (*socket != bad_socket) { close_socket(*socket); *socket = bad_socket; }
        if (bound) {
#ifdef _WIN32
            DeleteFileW(win::wide(options.socket_path).c_str());
#else
            ::unlink(options.socket_path.c_str());
#endif
            bound = false;
        }
#ifdef _WIN32
        lock.reset();
#else
        if (lock >= 0) { ::close(lock); lock = -1; }
#endif
        // Keep the ownership lock inode; unlinking it would race a new instance acquiring it.
    }
};
ControlServer::ControlServer(ServerOptions options, Handler handler) : impl_(std::make_unique<Impl>(std::move(options), std::move(handler))) {}
ControlServer::~ControlServer() { stop(); }
void ControlServer::start() { try { impl_->start(); } catch (...) { impl_->stop(); throw; } }
void ControlServer::stop() noexcept { impl_->stop(); }
std::uint16_t ControlServer::tcp_port() const { return impl_->port; }
std::size_t ControlServer::deferred_requests() const {
    std::scoped_lock guard(impl_->mutex);
    return impl_->deferred_count;
}
std::string rpc(const std::string& endpoint, const Json& request, int timeout_seconds, std::stop_token cancel) {
    initialize_network();
    auto payload = request.dump(); if (payload.size() > request_limit) throw std::runtime_error("request too large");
    SocketGuard socket;
    if (endpoint.starts_with("tcp://")) {
        constexpr std::string_view prefix = "tcp://127.0.0.1:";
        if (!endpoint.starts_with(prefix)) throw std::runtime_error("bridge endpoint must be tcp://127.0.0.1:PORT");
        unsigned port = 0;
        const auto tail = std::string_view(endpoint).substr(prefix.size());
        if (!parse_uint(tail, port) || port == 0 || port > 65535) throw std::runtime_error("invalid TCP port");
        socket.fd = create_socket(AF_INET, SOCK_STREAM, 0);
        if (socket.fd == bad_socket) throw std::runtime_error("TCP socket creation failed");
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); addr.sin_port = htons(static_cast<std::uint16_t>(port));
        connect_nonblocking(socket.fd, as_sockaddr(addr), sizeof(addr), timeout_seconds, cancel, "TCP connect failed");
    } else {
        const auto address = unix_address(endpoint); socket.fd = create_socket(AF_UNIX, SOCK_STREAM, 0);
        if (socket.fd == bad_socket) throw std::runtime_error("AF_UNIX socket creation failed: " + endpoint);
        connect_nonblocking(socket.fd, as_sockaddr(address), sizeof(address), timeout_seconds, cancel, "AF_UNIX connect failed: " + endpoint);
    }
    send_all(socket.fd, payload + "\n", timeout_seconds, cancel);
    return read_line(socket.fd, response_limit, timeout_seconds, cancel);
}
}
