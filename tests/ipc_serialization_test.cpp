#include "shellstead/ipc.hpp"
#include <cstdlib>
#include <iostream>

namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("shellstead-serialization-" + shellstead::uuid());
    TemporaryDirectory() {
        std::filesystem::create_directory(path);
        std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    }
    ~TemporaryDirectory() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;
};
}
int main() {
    using namespace shellstead;
    try {
        TemporaryDirectory temporary;
        ServerOptions options;
        options.socket_path = fs_string(temporary.path / "unused.sock");
        options.token_path = fs_string(temporary.path / "token");
        options.unix_enabled = false; options.tcp_port = 0;
        ControlServer server(options, [](const Json& request) -> ControlReply {
            const auto command = request.at("cmd").get<std::string>();
            if (command == "throw") throw std::runtime_error(std::string("bad byte: ") + char(0xff));
            auto result = success({{"value", command == "valid" ? "valid" : std::string(1, char(0xff))}});
            if (command == "deferred") {
                std::promise<Json> completion; completion.set_value(result);
                return ControlReply(completion.get_future().share(), {});
            }
            return result;
        });
        server.start();
        const auto endpoint = "tcp://127.0.0.1:" + std::to_string(server.tcp_port());
        const auto token = read_token(options.token_path);
        for (const auto* command : {"invalid", "throw", "deferred"}) {
            auto result = Json::parse(rpc(endpoint, {{"cmd", command}, {"token", token}}));
            require(!result.at("ok").get<bool>(), "invalid response must return an error envelope");
            require(result.at("error") == "response serialization failed", "fixed ASCII serialization diagnostic");
            auto next = Json::parse(rpc(endpoint, {{"cmd", "valid"}, {"token", token}}));
            require(next.at("ok").get<bool>() && next.at("result").at("value") == "valid",
                    "later response must remain usable");
        }
        server.stop();
        std::cout << "IPC serialization: immediate, exception and deferred failures return valid replies\n";
    } catch (const std::exception& error) {
        std::cerr << "IPC serialization test: " << error.what() << '\n'; return EXIT_FAILURE;
    }
}
