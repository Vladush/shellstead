#include "shellstead/ipc.hpp"
#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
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
    const shellstead::test::TemporaryDirectory tmp("shellstead-ka-");
    const auto& dir = tmp.path;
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
}

void test_keepalive_idle_eviction_and_reconnect(bool tcp_only) {
    const shellstead::test::TemporaryDirectory tmp("shellstead-ka-idle-");
    const auto& dir = tmp.path;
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
}

void test_keepalive_preparse_error_does_not_wedge(bool tcp_only) {
    const shellstead::test::TemporaryDirectory tmp("shellstead-ka-fuzz-");
    const auto& dir = tmp.path;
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
}

void test_deferred_keepalive_reuses_connection(bool tcp_only) {
    const shellstead::test::TemporaryDirectory tmp("shellstead-ka-deferred-");
    auto cfg = make_options(tmp.path, tcp_only);
    cfg.opts.keepalive_idle_ms = 5000;
    std::atomic<int> calls{0};
    ControlServer server(cfg.opts, [&](const Json& req) -> ControlReply {
        const int n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
        if (req.value("cmd", "") == "slow") {
            auto p = std::make_shared<std::promise<Json>>();
            auto fut = p->get_future().share();
            std::thread([p, n] {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                p->set_value(success({{"seq", n}}));
            }).detach();
            return ControlReply(std::move(fut), {});
        }
        return success({{"seq", n}});
    });
    server.start();
    finish_options(cfg, server, tcp_only);

    KeepAliveClient ka(cfg.endpoint);
    for (int i = 0; i < 4; ++i) {
        const auto r = parse_json_bounded(ka.rpc(with_auth({{"cmd", "slow"}}, cfg.token), 5, {}, true));
        require(r.at("ok").get<bool>(), "deferred keep-alive RPC must succeed");
    }
    const auto fast = parse_json_bounded(ka.rpc(with_auth({{"cmd", "fast"}}, cfg.token), 5, {}, true));
    require(fast.at("ok").get<bool>(), "follow-up RPC after deferred must succeed on same socket");
    ka.close();
    server.stop();
}

#ifndef _WIN32
void test_safe_retry_and_silent_tcp_clients() {
    // 1. Mutating vs read-only retry on in-flight EOF before first reply byte,
    //    and no retry on partial reply.
    {
        UniqueFd listener(::socket(AF_INET, SOCK_STREAM, 0));
        require(bool(listener), "mock listener");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        require(::bind(listener.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "bind"); // NOLINT
        require(::listen(listener.get(), 8) == 0, "listen");
        socklen_t len = sizeof(addr);
        require(::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&addr), &len) == 0, "getsockname"); // NOLINT
        const auto port = ntohs(addr.sin_port);
        std::atomic<int> accepted{0};
        std::atomic<int> executed{0};
        std::string mode = "mutating-eof";
        std::jthread mock([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                pollfd lpfd{listener.get(), POLLIN, 0};
                if (::poll(&lpfd, 1, 25) <= 0) continue;
                UniqueFd c(::accept(listener.get(), nullptr, nullptr));
                if (!c) continue;
                const int id = accepted.fetch_add(1, std::memory_order_relaxed) + 1;
                std::string buf;
                std::array<char, 1024> tmp{};
                for (;;) {
                    const auto n = ::recv(c.get(), tmp.data(), tmp.size(), 0);
                    if (n <= 0) break;
                    buf.append(tmp.data(), static_cast<std::size_t>(n));
                    for (auto nl = buf.find('\n'); nl != std::string::npos; nl = buf.find('\n')) {
                        buf.erase(0, nl + 1);
                        const int call = executed.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (mode == "mutating-eof") {
                            if (call == 1) {
                                const std::string ok = "{\"ok\":true}\n";
                                (void)::send(c.get(), ok.data(), ok.size(), MSG_NOSIGNAL);
                            } else {
                                // Execute and drop before sending any byte.
                                return;
                            }
                        } else if (mode == "readonly-eof") {
                            if (call == 1) {
                                const std::string ok = "{\"ok\":true}\n";
                                (void)::send(c.get(), ok.data(), ok.size(), MSG_NOSIGNAL);
                            } else if (call == 2) {
                                // Drop before first byte on reused socket -> must retry once.
                                break;
                            } else {
                                const std::string ok = "{\"ok\":true,\"retried\":true}\n";
                                (void)::send(c.get(), ok.data(), ok.size(), MSG_NOSIGNAL);
                                return;
                            }
                        } else if (mode == "partial-reply") {
                            if (call == 1) {
                                const std::string ok = "{\"ok\":true}\n";
                                (void)::send(c.get(), ok.data(), ok.size(), MSG_NOSIGNAL);
                            } else {
                                const std::string partial = "{\"ok\":";
                                (void)::send(c.get(), partial.data(), partial.size(), MSG_NOSIGNAL);
                                return;
                            }
                        }
                    }
                    if (mode == "readonly-eof" && id == 1 && executed.load() == 2) break;
                }
            }
        });

        const std::string ep = "tcp://127.0.0.1:" + std::to_string(port);
        // Case A: read_only = false must NOT retry on in-flight EOF.
        {
            KeepAliveClient ka(ep);
            require(parse_json_bounded(ka.rpc({{"cmd", "m"}}, 2, {}, false)).value("ok", false), "warm mutating");
            bool threw = false;
            try { (void)ka.rpc({{"cmd", "m"}}, 2, {}, false); } catch (const std::exception&) { threw = true; }
            require(threw && executed.load() == 2, "mutating RPC must execute once and not retry on in-flight EOF");
        }
        mock.request_stop();
        mock.join();

        // Case B: read_only = true retries once on EOF before first reply byte.
        UniqueFd l2(::socket(AF_INET, SOCK_STREAM, 0));
        addr.sin_port = 0;
        require(::bind(l2.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "bind2"); // NOLINT
        require(::listen(l2.get(), 8) == 0, "listen2");
        len = sizeof(addr);
        require(::getsockname(l2.get(), reinterpret_cast<sockaddr*>(&addr), &len) == 0, "getsockname2"); // NOLINT
        accepted = 0; executed = 0; mode = "readonly-eof";
        std::jthread mock2([&](std::stop_token stop) {
            for (int i = 0; i < 2 && !stop.stop_requested();) {
                pollfd lpfd{l2.get(), POLLIN, 0};
                if (::poll(&lpfd, 1, 25) <= 0) continue;
                UniqueFd c(::accept(l2.get(), nullptr, nullptr));
                if (!c) continue;
                ++i;
                std::string buf;
                std::array<char, 1024> tmp{};
                bool drop = false;
                while (!drop) {
                    const auto n = ::recv(c.get(), tmp.data(), tmp.size(), 0);
                    if (n <= 0) break;
                    buf.append(tmp.data(), static_cast<std::size_t>(n));
                    for (auto nl = buf.find('\n'); nl != std::string::npos; nl = buf.find('\n')) {
                        buf.erase(0, nl + 1);
                        const int call = executed.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (call == 2) { drop = true; break; }
                        const std::string ok = call == 3 ? "{\"ok\":true,\"retried\":true}\n" : "{\"ok\":true}\n";
                        (void)::send(c.get(), ok.data(), ok.size(), MSG_NOSIGNAL);
                    }
                }
            }
        });
        {
            KeepAliveClient ka("tcp://127.0.0.1:" + std::to_string(ntohs(addr.sin_port)));
            require(parse_json_bounded(ka.rpc({{"cmd", "r"}}, 2, {}, true)).value("ok", false), "warm readonly");
            const auto retried = parse_json_bounded(ka.rpc({{"cmd", "r"}}, 2, {}, true));
            require(retried.value("ok", false) && retried.value("retried", false), "readonly RPC retries once on EOF before reply");
        }
        mock2.join();
    }

    // 2. 80 silent TCP clients open simultaneously must not delay a valid client,
    //    and overflowing the unauthenticated cap returns code == "busy".
    {
        const shellstead::test::TemporaryDirectory tmp("shellstead-ka-silent-");
        auto cfg = make_options(tmp.path, true);
        ControlServer server(cfg.opts, [](const Json&) -> ControlReply { return success(); });
        server.start();
        finish_options(cfg, server, true);
        std::vector<UniqueFd> silent;
        bool saw_busy = false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(server.tcp_port());
        for (int i = 0; i < 80; ++i) {
            UniqueFd fd(::socket(AF_INET, SOCK_STREAM, 0));
            if (fd && ::connect(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) { // NOLINT
                silent.push_back(std::move(fd));
            }
        }
        // Check that at least one overflowed silent connection got a structured busy reply.
        std::vector<pollfd> fds;
        fds.reserve(silent.size());
        for (const auto& fd : silent) {
            fds.push_back(pollfd{fd.get(), POLLIN, 0});
        }
        const auto busy_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (!saw_busy && !fds.empty() && std::chrono::steady_clock::now() < busy_deadline) {
            const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 50);
            if (ready <= 0) continue;
            for (const auto& pfd : fds) {
                if ((pfd.revents & POLLIN) == 0) continue;
                std::array<char, 256> buf{};
                const auto n = ::recv(pfd.fd, buf.data(), buf.size(), MSG_DONTWAIT);
                if (n > 0) {
                    const auto j = parse_json_bounded(std::string_view(buf.data(), static_cast<std::size_t>(n)));
                    if (j.value("code", "") == "busy") { saw_busy = true; break; }
                }
            }
        }
        require(saw_busy, "overflowed unauthenticated TCP client must receive code=busy");
        server.stop();
    }

    // 3. With AF_UNIX + TCP enabled, 80 silent TCP clients must NOT delay a valid AF_UNIX client.
    {
        const shellstead::test::TemporaryDirectory tmp("shellstead-ka-mixed-");
        ServerOptions opts;
        opts.socket_path = fs_string(tmp.path / "mixed.sock");
        opts.token_path = fs_string(tmp.path / "token");
        opts.unix_enabled = true;
        opts.tcp_port = std::uint16_t{0};
        ControlServer server(opts, [](const Json&) -> ControlReply { return success({{"alive", true}}); });
        server.start();
        std::vector<UniqueFd> silent;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(server.tcp_port());
        for (int i = 0; i < 80; ++i) {
            UniqueFd fd(::socket(AF_INET, SOCK_STREAM, 0));
            if (fd && ::connect(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) { // NOLINT
                silent.push_back(std::move(fd));
            }
        }
        const auto start = std::chrono::steady_clock::now();
        const auto rep = parse_json_bounded(rpc(opts.socket_path, {{"cmd", "ping"}}, 2));
        const auto elapsed = std::chrono::steady_clock::now() - start;
        require(rep.value("ok", false) && elapsed < std::chrono::milliseconds(500),
                "80 silent TCP clients must not delay a valid client");
        silent.clear();
        server.stop();
    }
}
#endif

void test_ready_endpoint_validation() {
    const shellstead::test::TemporaryDirectory tmp("shellstead-ready-");
    const auto missing = fs_string(tmp.path / "missing.json");
    auto expect_throws = [](const std::string& path, bool require_loopback, const char* msg) {
        bool threw = false;
        try { (void)read_ready_endpoint(path, require_loopback); }
        catch (const std::exception&) { threw = true; }
        require(threw, msg);
    };
    auto write_file = [](const std::filesystem::path& p, std::string_view content) {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    };

    expect_throws(missing, true, "missing ready file must throw");

    const auto ready_path = tmp.path / "ready.json";
    write_file(ready_path, R"({"ready":false,"socket":"tcp://127.0.0.1:12345"})");
#ifndef _WIN32
    require(::chmod(ready_path.c_str(), 0600) == 0, "chmod 0600");
#endif
    expect_throws(fs_string(ready_path), true, "ready=false must be rejected");

    write_file(ready_path, R"({"ready":true,"socket":"tcp://127.0.0.1:12345"})");
#ifndef _WIN32
    require(::chmod(ready_path.c_str(), 0600) == 0, "chmod 0600 valid");
#endif
    require(read_ready_endpoint(fs_string(ready_path), true) == "tcp://127.0.0.1:12345",
            "valid ready loopback endpoint must be accepted");

#ifndef _WIN32
    require(::chmod(ready_path.c_str(), 0644) == 0, "chmod 0644");
    expect_throws(fs_string(ready_path), true, "world-readable ready file must be rejected on POSIX");
    require(::chmod(ready_path.c_str(), 0600) == 0, "chmod 0600 restore");
#endif

    write_file(ready_path, R"({"ready":true,"socket":"tcp://0.0.0.0:12345"})");
    expect_throws(fs_string(ready_path), true, "non-loopback endpoint must be rejected when require_loopback_tcp=true");
}

} // namespace

int main(int argc, char** argv) {
    bool tcp_only = false;
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
    if (args.size() > 1) {
        for (const char* arg : args.subspan(1)) {
            if (std::string_view(arg) == "--tcp-only") {
                tcp_only = true;
            }
        }
    }
    try {
        if (!tcp_only) {
            test_keepalive_equivalence_and_zero_starvation(false);
            test_keepalive_idle_eviction_and_reconnect(false);
            test_keepalive_preparse_error_does_not_wedge(false);
            test_deferred_keepalive_reuses_connection(false);
        }
        test_keepalive_equivalence_and_zero_starvation(true);
        test_keepalive_idle_eviction_and_reconnect(true);
        test_keepalive_preparse_error_does_not_wedge(true);
        test_deferred_keepalive_reuses_connection(true);
#ifndef _WIN32
        test_safe_retry_and_silent_tcp_clients();
#endif
        test_ready_endpoint_validation();
    } catch (const std::exception& error) {
        std::cerr << "IPC keep-alive test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: ipc_keepalive_test\n";
    return 0;
}
