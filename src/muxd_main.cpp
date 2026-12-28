#include "shellstead/mux.hpp"
#include "shellstead/raii.hpp"
#include "shellstead/signal_flag.hpp"
#include <CLI/CLI.hpp>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <thread>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

int main(int argc, char** argv) {
    CLI::App app{"shellstead detached PTY and VT owner"};
    argv = app.ensure_utf8(argv);
    shellstead::MuxOptions options;
    shellstead::ServerOptions server_options;
    std::string ready_file;
    std::string strict_ancestry = "off";
    bool tcp_only = false;
    int tcp_port = -1;
    app.add_option("--socket", options.socket);
    app.add_option("--token-file", options.token_file);
    app.add_option("--tcp-port", tcp_port)->check(CLI::Range(0, 65535));
    app.add_flag("--tcp-only", tcp_only);
    app.add_option("--ready-file", ready_file);
    app.add_option("--cwd", options.cwd);
    app.add_option("--layout-file", options.layout_file);
    auto* restore_option = app.add_option("--restore-mode", options.restore_mode)->check(CLI::IsMember({"layout", "commands"}));
    app.add_flag("--compat-legacy-env", options.compat_legacy_env,
                 "Accept legacy tokenless env identity for known live panes");
    app.add_option("--strict-ancestry", strict_ancestry,
                   "Require OS process ancestry verification for pane-authenticated RPCs (off|writes|all)")
        ->check(CLI::IsMember({"off", "writes", "all"}));
    app.add_option("shell", options.shell)->expected(-1);
    CLI11_PARSE(app, argc, argv);
    options.restore_mode_explicit = restore_option->count() != 0;
    if (strict_ancestry == "writes") options.strict_ancestry = shellstead::StrictAncestryMode::writes;
    else if (strict_ancestry == "all") options.strict_ancestry = shellstead::StrictAncestryMode::all;
    try {
        if (options.socket.empty()) options.socket = shellstead::default_socket();
        if (options.cwd.empty()) options.cwd = shellstead::fs_string(std::filesystem::current_path());
        if (options.shell.empty()) {
#ifdef _WIN32
            auto shell = shellstead::environment_value("COMSPEC");
            options.shell = {shell.empty() ? "cmd.exe" : shell, "/D", "/Q"};
#else
            auto shell = shellstead::environment_value("SHELL");
            options.shell = {shell.empty() ? "/bin/sh" : shell, "-i"};
#endif
        }
        if (tcp_only && tcp_port < 0) throw std::runtime_error("TCP-only mode requires --tcp-port");
        options.child_endpoint = options.socket;
        server_options.socket_path = options.socket;
        server_options.unix_enabled = !tcp_only;
        if (tcp_port >= 0) {
            server_options.tcp_port = static_cast<std::uint16_t>(tcp_port);
            if (options.token_file.empty()) {
                options.token_file = shellstead::fs_string(shellstead::fs_path(options.socket).parent_path() / "shellstead.token");
            }
            server_options.token_path = options.token_file;
        }
        std::unique_ptr<shellstead::MuxState> state;
        std::atomic<bool> ready{false};
        shellstead::ControlServer server(server_options,
            [&](const shellstead::Json& request, const shellstead::PeerCredentials& peer) -> shellstead::ControlReply {
                if (!ready) return shellstead::failure("daemon is starting");
                auto reply = state->dispatch(request, peer);
                if (request.value("cmd", shellstead::Json{}) == "version" && !reply.completion.valid() && reply.response.value("ok", false)) {
                    reply.response["result"]["transport"] = {
                        {"deferred", server.deferred_requests()},
                        {"deferredLimit", server_options.max_deferred_requests}};
                }
                return reply;
            });
        shellstead::install_termination_handlers();
#ifndef _WIN32
        std::signal(SIGHUP, SIG_IGN);
        std::signal(SIGPIPE, SIG_IGN);
#endif
        if (!ready_file.empty()) {
            std::error_code rm_ec;
            std::filesystem::remove(shellstead::fs_path(ready_file), rm_ec);
        }
        const shellstead::ScopeExit cleanup_ready([&ready_file]() noexcept {
            if (!ready_file.empty()) {
                std::error_code rm_ec;
                std::filesystem::remove(shellstead::fs_path(ready_file), rm_ec);
            }
        });
        server.start();
        if (tcp_only) options.child_endpoint = "tcp://127.0.0.1:" + std::to_string(server.tcp_port());
        state = std::make_unique<shellstead::MuxState>(options);
        state->start();
        ready = true;
#ifdef _WIN32
        const auto self_pid = static_cast<std::int64_t>(_getpid());
#else
        const auto self_pid = static_cast<std::int64_t>(::getpid());
#endif
        shellstead::Json info = {{"ready", true}, {"socket", options.child_endpoint},
            {"tcp_port", server.tcp_port()}, {"protocol", 1},
            {"pid", self_pid}, {"run", state->run_id()}};
        if (!ready_file.empty()) shellstead::write_private_file(ready_file, info.dump() + "\n");
        std::cout << info.dump() << '\n' << std::flush;
        int exit_code = 0;
        while (!shellstead::termination_requested() && !state->should_stop()) {
            try {
                state->tick();
            } catch (const std::exception& error) {
                std::cerr << "shellstead-muxd: tick failed: " << error.what() << '\n';
                exit_code = 1;
                break;
            }
            state->wait_for_tick(std::chrono::milliseconds(20));
        }
        server.stop();
        const auto persistence = state->shutdown();
        if (!persistence.value("error", std::string{}).empty()) {
            std::cerr << "shellstead-muxd: final layout persistence failed: "
                      << persistence.at("error").get_ref<const std::string&>() << '\n';
        }
        state.reset();
        return exit_code;
    } catch (const std::exception& error) {
        std::cerr << "shellstead-muxd: " << error.what() << '\n';
        return 1;
    }
}
