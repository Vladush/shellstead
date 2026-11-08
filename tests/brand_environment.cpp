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
    for (auto key : {"SHELLSTEAD_SOCKET", "SHELLSTEAD_STATE_DIR", "AGTERM_SOCKET", "AGTERM_STATE_DIR"}) set(key, "");
    set("AGTERM_STATE_DIR", "/legacy");
    expect(default_socket(), fs_string(fs_path("/legacy") / "agterm.sock"));
    set("AGTERM_SOCKET", "tcp://127.0.0.1:1234");
    expect(default_socket(), "tcp://127.0.0.1:1234");
    set("SHELLSTEAD_STATE_DIR", "/new");
    expect(default_socket(), fs_string(fs_path("/new") / "shellstead.sock"));
    set("SHELLSTEAD_SOCKET", "tcp://127.0.0.1:5678");
    expect(default_socket(), "tcp://127.0.0.1:5678");
    set("AGTERM_TOKEN_FILE", "legacy-token"); set("SHELLSTEAD_TOKEN_FILE", "");
    expect(environment_value("SHELLSTEAD_TOKEN_FILE"), "legacy-token");
    set("SHELLSTEAD_TOKEN_FILE", "new-token");
    expect(environment_value("SHELLSTEAD_TOKEN_FILE"), "new-token");
    std::cout << "PASS: new and legacy environment precedence\n";
}
