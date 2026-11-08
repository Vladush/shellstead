#pragma once
#include "shellstead/protocol.hpp"
#include <functional>
#include <future>
#include <memory>
#include <optional>

namespace shellstead {
// A deferred response keeps this one request/connection open. cancel is invoked
// when the client disconnects or the server stops, never on the GUI thread.
struct ControlReply {
    Json response;
    std::shared_future<Json> completion;
    std::function<void()> cancel;
    ControlReply(Json value) : response(std::move(value)) {}
    ControlReply(std::shared_future<Json> future, std::function<void()> cleanup)
        : completion(std::move(future)), cancel(std::move(cleanup)) {}
};
struct ServerOptions {
    std::string socket_path;
    std::optional<std::uint16_t> tcp_port; // nullopt: disabled; 0: OS-assigned port
    std::string token_path;
    bool unix_enabled = true; // Explicit TCP-only testing/embedding mode; never an automatic fallback.
};
class ControlServer {
public:
    using Handler = std::function<ControlReply(const Json&)>;
    ControlServer(ServerOptions, Handler);
    ~ControlServer();
    void start();
    void stop() noexcept;
    std::uint16_t tcp_port() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// A tcp://127.0.0.1:PORT endpoint is an shellstead extension; upstream is AF_UNIX.
std::string rpc(const std::string& endpoint, const Json& request, int timeout_seconds = 5);
}
