#include "shellstead/ipc.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <set>
#include <stdexcept>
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
static void nonblocking(Socket s) {
    if (::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL) | O_NONBLOCK) < 0 || ::fcntl(s, F_SETFD, FD_CLOEXEC) < 0)
        throw std::runtime_error("fcntl(socket) failed");
}
#endif

namespace shellstead {
namespace {
void initialize_network() {
#ifdef _WIN32
    struct Runtime {
        Runtime() { WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed"); }
        ~Runtime() { WSACleanup(); }
    };
    static Runtime runtime;
#endif
}
struct SocketGuard {
    Socket fd = bad_socket;
    ~SocketGuard() { if (fd != bad_socket) close_socket(fd); }
};
sockaddr_un unix_address(const std::string& path) {
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof(address.sun_path) || path.find('\0') != std::string::npos)
        throw std::runtime_error("invalid or overlong AF_UNIX socket path");
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
#ifdef __APPLE__
    address.sun_len = static_cast<unsigned char>(offsetof(sockaddr_un, sun_path) + path.size() + 1);
#endif
    return address;
}
std::string read_line(Socket socket, std::size_t cap, int timeout_seconds = 5) {
    const auto deadline = timeout_seconds > 0 ? std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds)
                                            : std::chrono::steady_clock::time_point::max();
    std::string buffer; char chunk[65536];
    while (std::chrono::steady_clock::now() < deadline) {
        PollFd p{socket, POLLIN, 0}; const int ready = poll_fds(&p, 1, 100);
        if (ready < 0) { if (again(socket_error())) continue; throw std::runtime_error("poll failed"); }
        if (!ready) continue;
        int n = static_cast<int>(recv(socket, chunk, sizeof(chunk), 0));
        if (n < 0 && again(socket_error())) continue;
        if (n <= 0) throw std::runtime_error("connection ended before newline");
        auto newline = std::find(chunk, chunk + n, '\n');
        buffer.append(chunk, newline);
        if (buffer.size() > cap) throw std::runtime_error("JSON frame too large");
        if (newline != chunk + n) return buffer;
    }
    throw std::runtime_error("JSON frame timeout");
}
void send_all(Socket socket, std::string_view bytes) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
#if defined(__APPLE__)
    int yes = 1; setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    while (!bytes.empty()) {
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("response write timeout");
        PollFd p{socket, POLLOUT, 0}; int ready = poll_fds(&p, 1, 100);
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
bool same_token(const std::string& received, const std::string& expected) {
    unsigned diff = static_cast<unsigned>(received.size() ^ expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) diff |= expected[i] ^ (i < received.size() ? received[i] : 0);
    return diff == 0;
}
}

struct ControlServer::Impl {
    ServerOptions options;
    Handler handler;
    std::string token;
    Socket unix_listener = bad_socket, tcp_listener = bad_socket;
    std::uint16_t port = 0;
    std::atomic<bool> stopping{false};
    bool bound = false;
    std::thread acceptor;
    std::vector<std::thread> workers;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::pair<Socket, bool>> pending;
    std::set<Socket> active;
#ifdef _WIN32
    win::Handle lock;
#else
    int lock = -1;
#endif
    Impl(ServerOptions o, Handler h) : options(std::move(o)), handler(std::move(h)) {}
    void start() {
        initialize_network();
        if (!options.unix_enabled && !options.tcp_port) throw std::runtime_error("TCP-only mode requires --tcp-port");
        auto path = fs_path(options.socket_path);
        if (!path.is_absolute()) throw std::runtime_error("--socket must be an absolute path");
        const auto address = unix_address(options.socket_path); // validate before creating files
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
        lock = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) throw std::runtime_error("socket ownership lock is held or inaccessible");
        struct stat info{};
        if (fstat(lock, &info) || !S_ISREG(info.st_mode) || info.st_uid != getuid()) throw std::runtime_error("unsafe socket lock file");
#endif
        // Never unlink an active endpoint, including a server that doesn't use our lock convention.
        if (options.unix_enabled) {
        SocketGuard probe{::socket(AF_UNIX, SOCK_STREAM, 0)};
        if (probe.fd == bad_socket) throw std::runtime_error("AF_UNIX socket creation failed (OS error " + std::to_string(socket_error()) + ")");
        if (::connect(probe.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
            throw std::runtime_error("socket already has a live server");
        const auto probe_error = socket_error();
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
        unix_listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (unix_listener == bad_socket || ::bind(unix_listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)))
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
            tcp_listener = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); addr.sin_port = htons(*options.tcp_port);
            if (tcp_listener == bad_socket || ::bind(tcp_listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) || ::listen(tcp_listener, 64))
                throw std::runtime_error("loopback TCP bind/listen failed");
#ifdef _WIN32
            int len = sizeof(addr);
#else
            socklen_t len = sizeof(addr);
#endif
            if (getsockname(tcp_listener, reinterpret_cast<sockaddr*>(&addr), &len)) throw std::runtime_error("getsockname failed");
            port = ntohs(addr.sin_port); nonblocking(tcp_listener);
        }
        for (int i = 0; i < 8; ++i) workers.emplace_back([this] { worker(); });
        acceptor = std::thread([this] {
            while (!stopping) {
                PollFd fds[2]{}; bool is_tcp[2]{}; int count = 0;
                if (unix_listener != bad_socket) fds[count++] = {unix_listener, POLLIN, 0};
                if (tcp_listener != bad_socket) { is_tcp[count] = true; fds[count++] = {tcp_listener, POLLIN, 0}; }
                if (poll_fds(fds, count, 100) <= 0) continue;
                for (int i = 0; i < count; ++i) if (fds[i].revents & POLLIN) {
                    auto client = ::accept(fds[i].fd, nullptr, nullptr); if (client == bad_socket) continue;
                    try { nonblocking(client); } catch (...) { close_socket(client); continue; }
                    std::lock_guard guard(mutex);
                    if (stopping || pending.size() >= 64) close_socket(client);
                    else { pending.emplace_back(client, is_tcp[i]); cv.notify_one(); }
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
                auto line = read_line(client, request_limit);
                auto request = Json::parse(line);
                if (!request.is_object()) response = failure("invalid request: expected object");
                else if (tcp && (!request.contains("token") || !request["token"].is_string() || !same_token(request["token"].get<std::string>(), token)))
                    response = failure("unauthorized");
                else {
                    auto reply = handler(request);
                    if (!reply.completion.valid()) response = std::move(reply.response);
                    else {
                        bool disconnected = false;
                        while (reply.completion.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
                            PollFd p{client, POLLIN, 0}; poll_fds(&p, 1, 50);
                            if (stopping || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) { disconnected = true; break; }
                            if (p.revents & POLLIN) {
                                char byte; const auto n = recv(client, &byte, 1, MSG_PEEK);
                                // One request per connection: trailing input is not a second request.
                                if (n >= 0 || !again(socket_error())) { disconnected = true; break; }
                            }
                        }
                        if (disconnected) { if (reply.cancel) reply.cancel(); response = failure("client disconnected"); }
                        else response = reply.completion.get();
                    }
                }
            } catch (const std::exception& error) { response = failure(error.what()); }
            try {
                auto wire = response.dump();
                if (wire.size() > response_limit) wire = failure("response too large").dump();
                send_all(client, wire + "\n");
            } catch (...) {}
            guard.lock(); active.erase(client); close_socket(client); cv.notify_all();
        }
    }
    void stop() noexcept {
        stopping = true; cv.notify_all();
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
std::string rpc(const std::string& endpoint, const Json& request, int timeout_seconds) {
    initialize_network();
    auto payload = request.dump(); if (payload.size() > request_limit) throw std::runtime_error("request too large");
    SocketGuard socket;
    if (endpoint.starts_with("tcp://")) {
        constexpr std::string_view prefix = "tcp://127.0.0.1:";
        if (!endpoint.starts_with(prefix)) throw std::runtime_error("bridge endpoint must be tcp://127.0.0.1:PORT");
        unsigned port = 0; auto tail = std::string_view(endpoint).substr(prefix.size());
        auto [end, error] = std::from_chars(tail.data(), tail.data() + tail.size(), port);
        if (error != std::errc{} || end != tail.data() + tail.size() || port == 0 || port > 65535) throw std::runtime_error("invalid TCP port");
        socket.fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); addr.sin_port = htons(static_cast<std::uint16_t>(port));
        if (socket.fd == bad_socket || ::connect(socket.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) throw std::runtime_error("TCP connect failed");
    } else {
        const auto address = unix_address(endpoint); socket.fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (socket.fd == bad_socket || ::connect(socket.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address))) throw std::runtime_error("AF_UNIX connect failed: " + endpoint);
    }
    nonblocking(socket.fd); send_all(socket.fd, payload + "\n"); return read_line(socket.fd, response_limit, timeout_seconds);
}
}
