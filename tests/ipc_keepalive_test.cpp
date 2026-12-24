#include "shellstead/ipc.hpp"
#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#endif

using namespace shellstead;
using shellstead::test::require;

namespace {

struct TestEndpoint {
    ServerOptions opts;
    std::string endpoint;
    std::string token;
};

TestEndpoint make_options(const std::filesystem::path& dir, bool tcp_only) {
    TestEndpoint cfg;
    cfg.opts.socket_path = fs_string(dir / "test.sock");
    if (tcp_only) {
        cfg.opts.unix_enabled = false;
        cfg.opts.tcp_port = std::uint16_t{0};
        cfg.opts.token_path = fs_string(dir / "token");
    }
    return cfg;
}

void finish_options(TestEndpoint& cfg, const ControlServer& server, bool tcp_only) {
    if (tcp_only) {
        cfg.endpoint = "tcp://127.0.0.1:" + std::to_string(server.tcp_port());
        cfg.token = read_token(cfg.opts.token_path);
    } else {
        cfg.endpoint = cfg.opts.socket_path;
    }
}

Json with_auth(Json req, const std::string& token) {
    if (!token.empty() && req.is_object()) {
        req["token"] = token;
    }
    return req;
}

void test_keepalive_equivalence_and_zero_starvation(bool tcp_only) {
    const auto dir = std::filesystem::temp_directory_path() / ("shellstead-ka-" + uuid());
    private_directory(fs_string(dir));
    std::atomic<int> calls{0};
    auto cfg = make_options(dir, tcp_only);
    cfg.opts.max_keepalive_connections = 32;
    cfg.opts.keepalive_idle_ms = 5000;

    ControlServer server(cfg.opts, [&](const Json& req, const PeerCredentials& peer) -> ControlReply {
        const int n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
        return success({{"seq", n}, {"echo", req.value("cmd", "")}, {"pid", peer.pid}});
    });
    server.start();
    finish_options(cfg, server, tcp_only);

    // 1. Equivalence between 1-shot rpc() and KeepAliveClient::rpc() over 50 calls.
    KeepAliveClient ka(cfg.endpoint);
    for (int i = 0; i < 50; ++i) {
        const auto ka_res = parse_json_bounded(
            ka.rpc(with_auth({{"cmd", "ping"}, {"args", {{"i", i}}}}, cfg.token)));
        require(ka_res.at("ok").get<bool>(), "keep-alive ping must succeed");
        require(ka_res.at("result").at("echo").get<std::string>() == "ping", "keep-alive ping echo");
    }
    const auto oneshot = parse_json_bounded(rpc(cfg.endpoint, with_auth({{"cmd", "oneshot"}}, cfg.token)));
    require(oneshot.at("ok").get<bool>(), "one-shot rpc must succeed");
    require(oneshot.at("result").at("echo").get<std::string>() == "oneshot", "one-shot rpc echo");
    ka.close();

    // 2. 16 simultaneous persistent keep-alive clients (> 8 server worker threads) must NOT starve!
    std::vector<std::unique_ptr<KeepAliveClient>> clients;
    clients.reserve(16);
    for (int i = 0; i < 16; ++i) {
        auto c = std::make_unique<KeepAliveClient>(cfg.endpoint);
        const auto r = parse_json_bounded(c->rpc(with_auth({{"cmd", "hello-" + std::to_string(i)}}, cfg.token)));
        require(r.at("ok").get<bool>(), "initial keep-alive client call must succeed");
        clients.push_back(std::move(c));
    }
    // All 16 sockets are now parked idle; an extra 1-shot + calls on all 16 must complete rapidly.
    const auto extra = parse_json_bounded(rpc(cfg.endpoint, with_auth({{"cmd", "no-starve"}}, cfg.token)));
    require(extra.at("ok").get<bool>(), "one-shot rpc must not starve behind idle keep-alive sockets");
    for (int i = 0; i < 16; ++i) {
        const auto r = parse_json_bounded(
            clients.at(static_cast<std::size_t>(i))->rpc(with_auth({{"cmd", "round2"}}, cfg.token)));
        require(r.at("ok").get<bool>(), "second round keep-alive call must succeed");
    }
    clients.clear();

    server.stop();
    std::filesystem::remove_all(dir);
}

void test_keepalive_idle_eviction_and_reconnect(bool tcp_only) {
    const auto dir = std::filesystem::temp_directory_path() / ("shellstead-ka-idle-" + uuid());
    private_directory(fs_string(dir));
    auto cfg = make_options(dir, tcp_only);
    cfg.opts.keepalive_idle_ms = 150;

    ControlServer server(cfg.opts, [](const Json& req) -> ControlReply {
        return success({{"cmd", req.value("cmd", "")}});
    });
    server.start();
    finish_options(cfg, server, tcp_only);

    KeepAliveClient ka(cfg.endpoint);
    const auto r1 = parse_json_bounded(ka.rpc(with_auth({{"cmd", "first"}}, cfg.token)));
    require(r1.at("ok").get<bool>(), "first call before idle eviction must succeed");

    // Sleep past server idle eviction timeout; client must transparently reconnect on EOF once.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto r2 = parse_json_bounded(ka.rpc(with_auth({{"cmd", "after-idle"}}, cfg.token)));
    require(r2.at("ok").get<bool>(), "call after idle eviction must reconnect and succeed");
    require(r2.at("result").at("cmd").get<std::string>() == "after-idle", "after-idle cmd echo");
    ka.close();

    server.stop();
    std::filesystem::remove_all(dir);
}

void test_keepalive_preparse_error_does_not_wedge(bool tcp_only) {
    const auto dir = std::filesystem::temp_directory_path() / ("shellstead-ka-fuzz-" + uuid());
    private_directory(fs_string(dir));
    auto cfg = make_options(dir, tcp_only);
    ControlServer server(cfg.opts, [](const Json&) -> ControlReply {
        return success({{"ok", true}});
    });
    server.start();
    finish_options(cfg, server, tcp_only);

    // Non-object JSON on a keepAlive-like call returns failure and closes cleanly.
    const auto bad = parse_json_bounded(rpc(cfg.endpoint, Json::array({1, 2, 3})));
    require(!bad.at("ok").get<bool>(), "non-object JSON request must fail");

    // Subsequent keep-alive client still succeeds cleanly.
    KeepAliveClient ka(cfg.endpoint);
    const auto good = parse_json_bounded(ka.rpc(with_auth({{"cmd", "healthy"}}, cfg.token)));
    require(good.at("ok").get<bool>(), "server must remain healthy after pre-parse error");
    ka.close();

    server.stop();
    std::filesystem::remove_all(dir);
}

} // namespace

int main(int argc, char** argv) {
    bool tcp_only = false;
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (std::string_view(args[i]) == "--tcp-only") {
            tcp_only = true;
        }
    }
    try {
        if (!tcp_only) {
            test_keepalive_equivalence_and_zero_starvation(false);
            test_keepalive_idle_eviction_and_reconnect(false);
            test_keepalive_preparse_error_does_not_wedge(false);
        }
        test_keepalive_equivalence_and_zero_starvation(true);
        test_keepalive_idle_eviction_and_reconnect(true);
        test_keepalive_preparse_error_does_not_wedge(true);
    } catch (const std::exception& error) {
        std::cerr << "IPC keep-alive test: " << error.what();
#ifdef _WIN32
        std::cerr << " (WSAGetLastError=" << WSAGetLastError() << ')';
#endif
        std::cerr << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: ipc_keepalive_test\n";
    return 0;
}
