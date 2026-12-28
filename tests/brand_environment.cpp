#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <fstream>
#include <iostream>
#ifndef _WIN32
#include <sys/stat.h>
#endif

int main() {
    using namespace shellstead;
    using shellstead::test::require;
    using shellstead::test::ScopedEnvVar;
    using shellstead::test::TemporaryDirectory;
    const ScopedEnvVar socket_env("SHELLSTEAD_SOCKET", "");
    const ScopedEnvVar state_dir_env("SHELLSTEAD_STATE_DIR", "/custom/state");
    const ScopedEnvVar token_file_env("SHELLSTEAD_TOKEN_FILE", "test-token");
    require(default_socket() == fs_string(fs_path("/custom/state") / "shellstead.sock"), "state dir mismatch");
    socket_env.set("tcp://127.0.0.1:5678");
    require(default_socket() == "tcp://127.0.0.1:5678", "socket override mismatch");
    require(environment_value("SHELLSTEAD_TOKEN_FILE") == "test-token", "token file mismatch");

    // Client discovery must find a TCP-only GUI daemon when its AF_UNIX path
    // does not exist. This is the Windows default transport, but the same
    // private readiness file contract applies everywhere.
    const TemporaryDirectory temp("shellstead-discovery-");
    socket_env.set("");
    token_file_env.set("");
    const auto temp_state = fs_string(temp.path);
    state_dir_env.set(temp_state.c_str());
    const auto endpoint = fs_string(temp.path / "shellstead.sock");
    {
        const auto ready_file = endpoint + ".ready.json";
        std::ofstream ready(ready_file);
        ready << R"({"ready":true,"socket":"tcp://127.0.0.1:4567","protocol":1})" << '\n';
        ready.close();
#ifndef _WIN32
        require(::chmod(ready_file.c_str(), 0600) == 0, "chmod ready.json 0600");
#endif
    }
    {
        std::ofstream token(temp.path / "shellstead.token");
        token << "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n";
    }
    require(default_client_endpoint() == "tcp://127.0.0.1:4567", "ready endpoint discovery mismatch");
    require(default_token_path() == fs_string(temp.path / "shellstead.token"), "ready token discovery mismatch");

    // An existing AF_UNIX endpoint is authoritative; stale TCP metadata must not
    // silently redirect a client away from an explicitly configured daemon.
    {
        std::ofstream socket_file(temp.path / "shellstead.sock");
        socket_file << "placeholder";
    }
    require(default_client_endpoint() == endpoint, "AF_UNIX endpoint must win over stale readiness metadata");
    std::cout << "PASS: environment and client endpoint resolution\n";
}
