#include "shellstead/ipc.hpp"
#include "shellstead/protocol.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace shellstead;

namespace {

void test_keepalive_equivalence_and_zero_starvation() {
    const auto dir = std::filesystem::temp_directory_path() / ("shellstead-ka-" + uuid());
    private_directory(fs_string(dir));
    const auto sock = fs_string(dir / "test.sock");
    std::atomic<int> calls{0};
    ServerOptions opts;
    opts.socket_path = sock;
    opts.max_keepalive_connections = 32;
    opts.keepalive_idle_ms = 5000;

    ControlServer server(opts, [&](const Json& req, const PeerCredentials& peer) -> ControlReply {
        const int n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
        return success({{"seq", n}, {"echo", req.value("cmd", "")}, {"pid", peer.pid}});
    });
    server.start();

    // 1. Equivalence between 1-shot rpc() and KeepAliveClient::rpc() over 50 calls.
    KeepAliveClient ka(sock);
    for (int i = 0; i < 50; ++i) {
        const auto ka_res = parse_json_bounded(ka.rpc({{"cmd", "ping"}, {"args", {{"i", i}}}}));
        assert(ka_res.at("ok").get<bool>());
        assert(ka_res.at("result").at("echo").get<std::string>() == "ping");
    }
    const auto oneshot = parse_json_bounded(rpc(sock, {{"cmd", "oneshot"}}));
    assert(oneshot.at("ok").get<bool>());
    assert(oneshot.at("result").at("echo").get<std::string>() == "oneshot");
    ka.close();

    // 2. 16 simultaneous persistent keep-alive clients (> 8 server worker threads) must NOT starve!
    std::vector<std::unique_ptr<KeepAliveClient>> clients;
    clients.reserve(16);
    for (int i = 0; i < 16; ++i) {
        auto c = std::make_unique<KeepAliveClient>(sock);
        const auto r = parse_json_bounded(c->rpc({{"cmd", "hello-" + std::to_string(i)}}));
        assert(r.at("ok").get<bool>());
        clients.push_back(std::move(c));
    }
    // All 16 sockets are now parked idle; an extra 1-shot + calls on all 16 must complete rapidly.
    const auto extra = parse_json_bounded(rpc(sock, {{"cmd", "no-starve"}}));
    assert(extra.at("ok").get<bool>());
    for (int i = 0; i < 16; ++i) {
        const auto r = parse_json_bounded(clients.at(static_cast<std::size_t>(i))->rpc({{"cmd", "round2"}}));
        assert(r.at("ok").get<bool>());
    }
    clients.clear();

    server.stop();
    std::filesystem::remove_all(dir);
}

void test_keepalive_idle_eviction_and_reconnect() {
    const auto dir = std::filesystem::temp_directory_path() / ("shellstead-ka-idle-" + uuid());
    private_directory(fs_string(dir));
    const auto sock = fs_string(dir / "test.sock");
    ServerOptions opts;
    opts.socket_path = sock;
    opts.keepalive_idle_ms = 150;

    ControlServer server(opts, [](const Json& req) -> ControlReply {
        return success({{"cmd", req.value("cmd", "")}});
    });
    server.start();

    KeepAliveClient ka(sock);
    const auto r1 = parse_json_bounded(ka.rpc({{"cmd", "first"}}));
    assert(r1.at("ok").get<bool>());

    // Sleep past server idle eviction timeout; client must transparently reconnect on EOF once.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto r2 = parse_json_bounded(ka.rpc({{"cmd", "after-idle"}}));
    assert(r2.at("ok").get<bool>());
    assert(r2.at("result").at("cmd").get<std::string>() == "after-idle");
    ka.close();

    server.stop();
    std::filesystem::remove_all(dir);
}

void test_keepalive_preparse_error_does_not_wedge() {
    const auto dir = std::filesystem::temp_directory_path() / ("shellstead-ka-fuzz-" + uuid());
    private_directory(fs_string(dir));
    const auto sock = fs_string(dir / "test.sock");
    ServerOptions opts;
    opts.socket_path = sock;
    ControlServer server(opts, [](const Json&) -> ControlReply {
        return success({{"ok", true}});
    });
    server.start();

    // Non-object JSON on a keepAlive-like call returns failure and closes cleanly.
    const auto bad = parse_json_bounded(rpc(sock, Json::array({1, 2, 3})));
    assert(!bad.at("ok").get<bool>());

    // Subsequent keep-alive client still succeeds cleanly.
    KeepAliveClient ka(sock);
    const auto good = parse_json_bounded(ka.rpc({{"cmd", "healthy"}}));
    assert(good.at("ok").get<bool>());
    ka.close();

    server.stop();
    std::filesystem::remove_all(dir);
}

} // namespace

int main() {
    test_keepalive_equivalence_and_zero_starvation();
    test_keepalive_idle_eviction_and_reconnect();
    test_keepalive_preparse_error_does_not_wedge();
    std::cout << "PASS: ipc_keepalive_test\n";
    return 0;
}
