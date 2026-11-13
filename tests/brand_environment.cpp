#include "shellstead/protocol.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

static void set(const char* key, const char* value) {
#ifdef _WIN32
    if (_putenv_s(key, value)) throw std::runtime_error("set environment");
#else
    if (setenv(key, value, 1)) throw std::runtime_error("set environment");
#endif
}
static void expect(const std::string& actual, const std::string& wanted) {
    if (actual != wanted) throw std::runtime_error(actual + " != " + wanted);
}
int main() {
    using namespace shellstead;
    for (auto key : {"SHELLSTEAD_SOCKET", "SHELLSTEAD_STATE_DIR", "SHELLSTEAD_TOKEN_FILE"}) set(key, "");
    set("SHELLSTEAD_STATE_DIR", "/custom/state");
    expect(default_socket(), fs_string(fs_path("/custom/state") / "shellstead.sock"));
    set("SHELLSTEAD_SOCKET", "tcp://127.0.0.1:5678");
    expect(default_socket(), "tcp://127.0.0.1:5678");
    set("SHELLSTEAD_TOKEN_FILE", "test-token");
    expect(environment_value("SHELLSTEAD_TOKEN_FILE"), "test-token");
    std::cout << "PASS: environment resolution\n";
}
