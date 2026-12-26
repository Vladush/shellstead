#pragma once
#include "shellstead/protocol.hpp"
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>

namespace shellstead {
// A deferred response keeps this one request/connection open. cancel is invoked
// when admission fails, the client disconnects, or the server stops before
// completion is consumed. It runs at most once, outside transport locks, and
// must enqueue any expensive cleanup rather than blocking the completion loop.
struct ControlReply {
    Json response;
    std::shared_future<Json> completion;
    std::function<void()> cancel;
    bool is_viewer = false;
    ControlReply(Json value) : response(std::move(value)) {}
    ControlReply(std::shared_future<Json> future, std::function<void()> cleanup, bool viewer = false)
        : completion(std::move(future)), cancel(std::move(cleanup)), is_viewer(viewer) {}
};
struct ServerOptions {
    std::string socket_path;
    std::optional<std::uint16_t> tcp_port; // nullopt: disabled; 0: OS-assigned port
    std::string token_path;
    bool unix_enabled = true; // Explicit TCP-only testing/embedding mode; never an automatic fallback.
    std::size_t max_deferred_requests = 64; // Shared by agent/non-viewer deferred replies.
    std::size_t max_viewer_deferred = 32; // Dedicated budget for GUI viewer long-poll snapshots.
    std::size_t max_keepalive_connections = 64; // Idle persistent connections parked outside worker pool.
    int keepalive_idle_ms = 60000; // Idle eviction timeout for parked keep-alive sockets.
};
struct PeerCredentials {
    int pid = -1;
    bool is_tcp = false;
};
class ControlServer {
public:
    using Handler = std::function<ControlReply(const Json&)>;
    using ContextHandler = std::function<ControlReply(const Json&, const PeerCredentials&)>;
    ControlServer(ServerOptions, Handler);
    ControlServer(ServerOptions, ContextHandler);
    ~ControlServer();
    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;
    ControlServer(ControlServer&&) = delete;
    ControlServer& operator=(ControlServer&&) = delete;
    void start();
    void stop() noexcept;
    [[nodiscard]] std::uint16_t tcp_port() const;
    [[nodiscard]] std::size_t deferred_requests() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// A tcp://127.0.0.1:PORT endpoint is a loopback TCP transport for platforms without AF_UNIX.
[[nodiscard]] std::string rpc(std::string_view endpoint, const Json& request, int timeout_seconds = 5, std::stop_token cancel = {});

// Persistent NDJSON fast-lane client with reconnect-on-EOF.
// Thread-safe (internal leaf mutex); intended for non-blocking RPCs.
class KeepAliveClient {
public:
    explicit KeepAliveClient(std::string endpoint);
    ~KeepAliveClient() noexcept;
    KeepAliveClient(const KeepAliveClient&) = delete;
    KeepAliveClient& operator=(const KeepAliveClient&) = delete;
    KeepAliveClient(KeepAliveClient&&) = delete;
    KeepAliveClient& operator=(KeepAliveClient&&) = delete;

    [[nodiscard]] std::string rpc(const Json& request, int timeout_seconds = 5, std::stop_token cancel = {}, bool read_only = false);
    void close() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
