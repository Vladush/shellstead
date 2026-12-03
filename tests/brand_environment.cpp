#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <iostream>

int main() {
    using namespace shellstead;
    using shellstead::test::require;
    using shellstead::test::ScopedEnvVar;
    const ScopedEnvVar socket_env("SHELLSTEAD_SOCKET", "");
    const ScopedEnvVar state_dir_env("SHELLSTEAD_STATE_DIR", "/custom/state");
    const ScopedEnvVar token_file_env("SHELLSTEAD_TOKEN_FILE", "test-token");
    require(default_socket() == fs_string(fs_path("/custom/state") / "shellstead.sock"), "state dir mismatch");
    socket_env.set("tcp://127.0.0.1:5678");
    require(default_socket() == "tcp://127.0.0.1:5678", "socket override mismatch");
    require(environment_value("SHELLSTEAD_TOKEN_FILE") == "test-token", "token file mismatch");
    std::cout << "PASS: environment resolution\n";
}
