#include "shellstead/ipc.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <stop_token>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using TestSocket = SOCKET;
constexpr TestSocket invalid_socket = INVALID_SOCKET;
static void close_test_socket(TestSocket fd) { closesocket(fd); }
#else
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using TestSocket = int;
constexpr TestSocket invalid_socket = -1;
static void close_test_socket(TestSocket fd) { ::close(fd); }
#endif

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template <typename F> void eventually(F condition, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!condition()) {
        require(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(5ms);
    }
}
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("shellstead-deferred-" + uuid());
    TemporaryDirectory() {
        std::filesystem::create_directory(path);
        std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;
    ~TemporaryDirectory() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
struct Connection {
    TestSocket fd = invalid_socket;
    struct RawFrame { std::string_view data; };
    Connection(std::uint16_t port, const Json& request, bool slow = false)
        : Connection(port, RawFrame{request.dump()}, slow) {}
    Connection(std::uint16_t port, RawFrame raw_payload, bool slow = false)
        : fd(::socket(AF_INET, SOCK_STREAM, 0)) {
        require(fd != invalid_socket, "create socket");
        if (slow) {
            int receive_buffer = 1024;
            setsockopt(fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receive_buffer), sizeof(receive_buffer)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        }
        sockaddr_in address{}; address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = htons(port);
        require(::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "connect socket"); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        std::string bytes(raw_payload.data);
        bytes.push_back('\n');
        require(send(fd, bytes.data(), static_cast<int>(bytes.size()), 0) == static_cast<int>(bytes.size()), "write request");
    }
    ~Connection() { close(); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&) = delete;
    Connection& operator=(Connection&&) = delete;
    void close() { if (fd != invalid_socket) { close_test_socket(fd); fd = invalid_socket; } }
    [[nodiscard]] bool readable() const {
#ifdef _WIN32
        WSAPOLLFD p{fd, POLLIN, 0}; const auto ready = WSAPoll(&p, 1, 0);
#else
        pollfd p{fd, POLLIN, 0}; const auto ready = ::poll(&p, 1, 0);
#endif
        require(ready >= 0, "readiness poll");
        return ready && (p.revents & POLLIN);
    }
    Json read() {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        std::string result;
        while (std::chrono::steady_clock::now() < deadline) {
#ifdef _WIN32
            WSAPOLLFD p{fd, POLLIN, 0}; const auto ready = WSAPoll(&p, 1, 20);
#else
            pollfd p{fd, POLLIN, 0}; const auto ready = ::poll(&p, 1, 20);
#endif
            require(ready >= 0, "read poll");
            if (!ready) continue;
            std::array<char, 4096> bytes{};
#ifdef _WIN32
            const auto n = recv(fd, bytes.data(), static_cast<int>(bytes.size()), 0);
#else
            const auto n = ::recv(fd, bytes.data(), bytes.size(), 0);
#endif
            require(n > 0, "response ended before newline");
            result.append(bytes.data(), static_cast<std::size_t>(n));
            if (const auto end = result.find('\n'); end != std::string::npos)
                return Json::parse(result.substr(0, end));
        }
        throw std::runtime_error("response timeout");
    }
};
struct Completion {
    std::promise<Json> promise;
    std::atomic<int> cancellations{0};
};
}

int main() {
    try {
        TemporaryDirectory temporary;
        ServerOptions options;
        options.socket_path = fs_string(temporary.path / "unused.sock");
        options.token_path = fs_string(temporary.path / "token");
        options.unix_enabled = false; options.tcp_port = std::uint16_t{0};
        options.max_deferred_requests = 16;
        std::mutex records_mutex;
        std::map<int, std::shared_ptr<Completion>> records;
        ControlServer* server_ptr = nullptr;
        ControlServer server(options, [&](const Json& request) -> ControlReply {
            const auto command = request.at("cmd").get<std::string>();
            if (command == "version" || command == "status" || command == "snapshot") return success({{"ready", true}});
            auto record = std::make_shared<Completion>();
            auto future = record->promise.get_future().share();
            {
                std::scoped_lock guard(records_mutex);
                records.emplace(request.at("id").get<int>(), record);
            }
            return ControlReply(std::move(future), [&, record] {
                // This reentrant transport read deadlocks if a callback runs
                // under the registry mutex, including admission rejection.
                (void)server_ptr->deferred_requests();
                ++record->cancellations;
            });
        });
        server_ptr = &server;
        server.start();
        const auto token = read_token(options.token_path);
        auto connect = [&](int id, bool slow = false) {
            return std::make_unique<Connection>(server.tcp_port(),
                Json{{"cmd", id % 2 ? "session.wait" : "overlay.wait"}, {"id", id}, {"token", token}}, slow);
        };
        auto record = [&](int id) {
            std::scoped_lock guard(records_mutex);
            auto found = records.find(id);
            return found == records.end() ? std::shared_ptr<Completion>{} : found->second;
        };
        auto responsive = [&] {
            const auto start = std::chrono::steady_clock::now();
            for (const auto* command : {"version", "status", "snapshot"}) {
                Connection request(server.tcp_port(), {{"cmd", command}, {"token", token}});
                require(request.read().at("ok").get<bool>(), "ordinary request must succeed");
            }
            require(std::chrono::steady_clock::now() - start < 1s, "ordinary requests starved by deferred replies");
        };
        std::vector<std::unique_ptr<Connection>> waiting;
        for (int id = 0; id < 16; ++id) waiting.push_back(connect(id));
        eventually([&] { return server.deferred_requests() == 16; }, "admit more than eight deferred requests");
        responsive();
        auto overload = connect(16);
        auto rejected = overload->read();
        require(!rejected.at("ok").get<bool>() && rejected.at("error") == "too many deferred requests", "bounded admission response");
        require(record(16)->cancellations == 1, "rejected operation must be cancelled once");
        waiting[0]->close();
        eventually([&] { return server.deferred_requests() == 15; }, "disconnect releases admission capacity");
        require(record(0)->cancellations == 1, "disconnect must cancel once");
        waiting[0] = connect(17);
        eventually([&] { return server.deferred_requests() == 16; }, "reuse disconnected capacity");
        record(1)->promise.set_value(success({{"complete", true}}));
        require(waiting[1]->read().at("ok").get<bool>(), "deferred completion response");
        eventually([&] { return server.deferred_requests() == 15; }, "completed reply releases capacity");
        require(record(1)->cancellations == 0, "successful completion must not cancel");
        waiting.clear();
        eventually([&] { return server.deferred_requests() == 0; }, "disconnect all waiting requests");

        // A saturated TCP receive window must not block unrelated completions.
        auto slow = connect(100, true);
        auto fast = connect(101);
        eventually([&] { return server.deferred_requests() == 2; }, "admit slow and fast readers");
        record(100)->promise.set_value(success({{"text", std::string(16UZ * 1024UZ * 1024UZ, 'x')}}));
        eventually([&] { return slow->readable(); }, "slow response started writing");
        const auto completion_start = std::chrono::steady_clock::now();
        record(101)->promise.set_value(success({{"fast", true}}));
        require(fast->read().at("result").at("fast").get<bool>(), "slow reader blocked another completion");
        require(std::chrono::steady_clock::now() - completion_start < 1s, "slow reader delayed another completion");
        responsive();
        require(server.deferred_requests() == 1, "large slow response should remain buffered");
        slow->close();
        eventually([&] { return server.deferred_requests() == 0; }, "abandon slow response");

        // Exercise completion versus disconnect and rapid descriptor reuse.
        for (int id = 200; id < 230; ++id) {
            auto client = connect(id);
            eventually([&] { return server.deferred_requests() == 1; }, "race request admitted");
            std::thread complete([item = record(id)] { item->promise.set_value(success()); });
            client->close();
            complete.join();
            eventually([&] { return server.deferred_requests() == 0; }, "race request drained");
        }
        eventually([&] { return server.deferred_requests() == 0; }, "race requests drained");
        for (int id = 200; id < 230; ++id) require(record(id)->cancellations <= 1, "race callback repeated");
        responsive();

        // Deeply nested JSON must fail safely without stack overflow and leave workers responsive.
        const auto deep_payload = std::string(70, '[') + std::string(70, ']');
        Connection deep(server.tcp_port(), Connection::RawFrame{deep_payload});
        require(!deep.read().at("ok").get<bool>(), "deeply nested JSON must be rejected");
        responsive();

        // Cancelled rpc() stop_token must return immediately before connect/read completion.
        std::stop_source pre_cancelled;
        pre_cancelled.request_stop();
        const auto cancel_start = std::chrono::steady_clock::now();
        bool cancelled_threw = false;
        try {
            (void)rpc("tcp://127.0.0.1:" + std::to_string(server.tcp_port()), {{"cmd", "version"}, {"token", token}}, 5, pre_cancelled.get_token());
        } catch (const std::exception&) {
            cancelled_threw = true;
        }
        require(cancelled_threw && std::chrono::steady_clock::now() - cancel_start < 300ms, "cancelled rpc() must fail promptly");

        for (int id = 300; id < 315; ++id) waiting.push_back(connect(id));
        auto stop_slow = connect(315, true);
        eventually([&] { return server.deferred_requests() == 16; }, "pending waits before stop");
        record(315)->promise.set_value(success({{"text", std::string(16UZ * 1024UZ * 1024UZ, 'x')}}));
        eventually([&] { return stop_slow->readable(); }, "slow response before stop");
        const auto stop_start = std::chrono::steady_clock::now();
        server.stop(); server.stop();
        require(std::chrono::steady_clock::now() - stop_start < 1500ms, "server stop exceeded bounded flush");
        require(server.deferred_requests() == 0, "shutdown must release registry");
        for (int id = 300; id < 315; ++id) require(record(id)->cancellations == 1, "shutdown must cancel once");
        require(record(315)->cancellations == 0, "consumed completion remains complete during stop");
        std::cout << "Deferred IPC: bounded admission, worker availability, disconnect, slow reader, races and shutdown passed\n";
    } catch (const std::exception& error) {
        std::cerr << "Deferred IPC test: " << error.what() << '\n'; return EXIT_FAILURE;
    }
}
