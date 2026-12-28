#include "shellstead/ipc.hpp"
#include "shellstead/mcp_server.hpp"
#include "shellstead/protocol_schema.hpp"
#include "shellstead/signal_flag.hpp"
#include "shellstead/token_registry.hpp"
#include <CLI/CLI.hpp>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <iostream>
#include <optional>
#include <stop_token>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

std::optional<int> registry_cli(int argc, char** argv);
std::optional<int> extended_cli(int argc, char** argv);

namespace {
struct Options {
    std::string socket, target = "active", window, pane, pane_id, token_file;
    bool json = false;
    void add(CLI::App* app, bool targeted = false, bool surface = false) {
        app->add_option("--socket", socket);
        app->add_flag("--json", json);
        app->add_option("--token-file", token_file, "shellstead TCP extension");
        if (targeted) app->add_option("--target", target);
        app->add_option("--window", window);
        if (surface) {
            app->add_option("--pane", pane);
            app->add_option("--pane-id", pane_id);
        }
    }
    [[nodiscard]] shellstead::Json args() const {
        auto args = shellstead::Json::object();
        if (!window.empty()) args["window"] = window;
        if (!pane.empty()) args["pane"] = pane;
        if (!pane_id.empty()) args["paneID"] = pane_id;
        return args;
    }
    [[nodiscard]] std::pair<shellstead::Json, std::string> send(const shellstead::Json& request,
                                                                int timeout_seconds = 5,
                                                                std::stop_token cancel = {}) const {
        auto endpoint = socket.empty() ? shellstead::default_client_endpoint() : socket;
        auto token_path = token_file;
        if (token_path.empty() && endpoint.starts_with("tcp://")) {
            token_path = shellstead::default_token_path();
        }
        const shellstead::Json* wire = &request;
        shellstead::Json with_token;
        const auto pane_token_path = shellstead::environment_value("SHELLSTEAD_PANE_TOKEN_FILE");
        std::string pane_token;
        if (!pane_token_path.empty() && !request.contains("paneToken")) {
            try {
                pane_token = shellstead::read_private_token_file(pane_token_path);
            } catch (const std::exception& e) {
                throw std::runtime_error("pane token file '" + pane_token_path +
                                         "' is set but unreadable (" + e.what() +
                                         "); refusing daemon-identity fallback");
            }
        }
        if (!token_path.empty() || !pane_token.empty()) {
            with_token = request;
            if (!token_path.empty()) with_token["token"] = shellstead::read_token(token_path);
            if (!pane_token.empty()) with_token["paneToken"] = std::move(pane_token);
            wire = &with_token;
        }
        auto raw = shellstead::rpc(endpoint, *wire, timeout_seconds, std::move(cancel));
        auto response = shellstead::parse_json_bounded(raw);
        if (!response.is_object() || !response.contains("ok") || !response["ok"].is_boolean()) {
            throw std::runtime_error("invalid response envelope");
        }
        return {std::move(response), std::move(raw)};
    }
};

namespace {
std::string sanitize_terminal_text(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto c = static_cast<unsigned char>(input[i]);
        if (c < 0x20U || c == 0x7fU) {
            out += '?';
            continue;
        }
        if (c == 0xc2U && i + 1 < input.size()) {
            const auto next = static_cast<unsigned char>(input[i + 1]);
            if (next >= 0x80U && next <= 0x9fU) {
                out += '?';
                ++i;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}
} // namespace

int print_response(const Options& options, const shellstead::Json& response, const std::string& raw,
                   const std::string& command = std::string()) {
    if (options.json) {
        std::cout << raw << '\n';
    } else if (!response.at("ok").get<bool>()) {
        std::cerr << "error: " << sanitize_terminal_text(response.value("error", "unknown error")) << '\n';
    } else {
        const auto result = response.value("result", shellstead::Json::object());
        if (command == "msg.send" && result.contains("id")) {
            std::cout << result.at("id").get_ref<const std::string&>() << '\n';
        } else if (command == "msg.broadcast" || (command == "msg.send" && result.contains("delivered"))) {
            if (result.contains("count")) std::cout << "delivered " << result.at("count").get<int>() << '\n';
            if (result.contains("skipped")) {
                for (const auto& entry : result.at("skipped")) {
                    std::cout << "skipped " << sanitize_terminal_text(entry.value("session", "")) << ": "
                              << sanitize_terminal_text(entry.value("reason", "")) << '\n';
                }
            }
        } else if (command == "msg.ack" && result.contains("acknowledged")) {
            std::cout << "acknowledged " << result.at("acknowledged").get<int>() << '\n';
        } else if ((command == "msg.read" || command == "msg.wait") && result.contains("messages")) {
            for (const auto& message : result.at("messages")) {
                std::cout << sanitize_terminal_text(message.at("id").get_ref<const std::string&>()) << "  "
                          << sanitize_terminal_text(message.value("fromSession", "")) << "/"
                          << sanitize_terminal_text(message.value("fromPane", "")) << ": "
                          << sanitize_terminal_text(message.value("text", "")) << '\n';
            }
            if (result.value("timedOut", false)) std::cout << "timed out\n";
            if (result.contains("acknowledged") && result.at("acknowledged").get<int>() > 0)
                std::cout << "acknowledged " << result.at("acknowledged").get<int>() << '\n';
            if (result.contains("remaining")) std::cout << "remaining " << result.at("remaining").get<int>() << '\n';
        } else if (command == "session.wait" && result.contains("status")) {
            std::cout << result.at("status").get_ref<const std::string&>() << '\n';
        } else if (result.contains("text")) {
            std::cout << result.at("text").get_ref<const std::string&>() << '\n';
        } else if (result.contains("tree")) {
            for (const auto& workspace : result["tree"]["workspaces"]) {
                std::cout << (workspace.value("active", false) ? "* " : "  ")
                          << sanitize_terminal_text(workspace.at("name").get_ref<const std::string&>())
                          << "  [" << sanitize_terminal_text(workspace.at("id").get_ref<const std::string&>()) << "]\n";
                for (const auto& session : workspace.at("sessions")) {
                    std::cout << "  " << (session.value("active", false) ? "* " : "  ")
                              << sanitize_terminal_text(session.at("name").get_ref<const std::string&>())
                              << "  [" << sanitize_terminal_text(session.at("id").get_ref<const std::string&>()) << "]  "
                              << sanitize_terminal_text(session.at("cwd").get_ref<const std::string&>()) << '\n';
                }
            }
        } else if (result.contains("events")) {
            std::cout << result["events"].dump(2) << '\n';
        } else {
            std::cout << "ok\n";
        }
    }
    return response.at("ok").get<bool>() ? 0 : 1; // --json must not hide errors.
}
} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // ConPTY transports UTF-8, but a Win32 console defaults to the OEM code
    // page. Without this, multi-byte names and paths are emitted as mojibake.
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif
    if (auto result = registry_cli(argc, argv)) return *result;
    if (auto result = extended_cli(argc, argv)) return *result;
    CLI::App app{"shellstead control CLI"};
    argv = app.ensure_utf8(argv);
    app.footer("Top-level subcommands: tree, session, workspace, window, quick, overlay, pick, ask, daemon stop, version, events, commands [--json], rpc COMMAND --args JSON, agent install.");
    app.require_subcommand(1);
    Options options;
    std::string command, text, state, after, run, grep_needle;
    std::vector<std::string> kinds;
    bool stdin_text = false, all = false, select = false, one_read = false;
    int lines = 0, limit = 0;
    std::optional<std::uint64_t> since_line;
    // Inter-agent messaging variables
    std::string msg_text, reply_to, scope, from_filter;
    std::vector<std::string> msg_targets, msg_ids;
    bool include_sender = false, exclude_sender = false, msg_ack = false, msg_wait_flag = false, headers_only = false;
    int timeout_ms = 0;
    std::optional<std::uint64_t> msg_after, msg_up_to, expected_gen;
    // Sender identity and own pane default from the environment (auto-filled when omitted).
    const std::string env_session_id = shellstead::environment_value("SHELLSTEAD_SESSION_ID");
    const std::string env_pane_id = shellstead::environment_value("SHELLSTEAD_PANE_ID");
    const std::string env_pane_role = shellstead::environment_value("SHELLSTEAD_PANE");
    std::string from_session = env_session_id;
    std::string from_pane = !env_pane_id.empty() ? env_pane_id : env_pane_role;
    auto* tree = app.add_subcommand("tree");
    options.add(tree);
    tree->callback([&] { command = "tree"; });
    auto* session = app.add_subcommand("session");
    session->require_subcommand(1);
    auto* type = session->add_subcommand("type");
    options.add(type, true, true);
    auto* type_text = type->add_option("text", text);
    type->add_flag("--stdin", stdin_text)->excludes(type_text);
    type->add_flag("--select", select);
    type->callback([&] {
        command = "session.type";
        if (!stdin_text && type_text->count() == 0) throw CLI::ValidationError("provide TEXT or --stdin");
    });
    auto* read = session->add_subcommand("text");
    options.add(read, true, true);
    auto* all_flag = read->add_flag("--all", all);
    auto* lines_opt = read->add_option("--lines", lines)->check(CLI::PositiveNumber)->excludes(all_flag);
    read->add_option("--since-line", since_line)->excludes(lines_opt);
    read->add_option("--grep", grep_needle);
    read->callback([&] { command = "session.text"; });
    auto* status = session->add_subcommand("status");
    options.add(status, true, true);
    status->add_option("state", state)->required()->check(CLI::IsMember({"idle", "active", "blocked", "completed"}));
    status->callback([&] { command = "session.status"; });
    auto* wait = session->add_subcommand("wait");
    options.add(wait, true, true);
    wait->add_option("status", state)->required()->check(CLI::IsMember({"idle", "active", "blocked", "completed"}));
    wait->add_option("--timeout-ms", timeout_ms)->check(CLI::PositiveNumber);
    wait->callback([&] { command = "session.wait"; });
    auto* events = app.add_subcommand("events");
    options.add(events);
    events->add_option("--run", run);
    events->add_option("--after", after);
    events->add_option("--kind", kinds);
    events->add_option("--limit", limit)->check(CLI::Range(1, 1000));
    events->callback([&] { command = "events.read"; });
    // events read is a one-shot event batch read.
    auto* events_read = events->add_subcommand("read", "read one event batch");
    options.add(events_read);
    events_read->add_option("--run", run);
    events_read->add_option("--after", after);
    events_read->add_option("--kind", kinds);
    events_read->add_option("--limit", limit)->check(CLI::Range(1, 1000));
    events_read->callback([&] { command = "events.read"; one_read = true; });
    // ---- msg domain: inter-agent messaging ----
    auto* msg = app.add_subcommand("msg", "Inter-agent messaging (msg.send/msg.read/msg.ack/msg.wait)");
    msg->require_subcommand(1);
    auto* msg_send = msg->add_subcommand("send", "Send a message to one or more pane inboxes");
    options.add(msg_send, true, true);
    auto* msg_send_body = msg_send->add_option("text,--text", msg_text, "Message body");
    msg_send->add_flag("--stdin", stdin_text)->excludes(msg_send_body);
    msg_send->add_option("--scope", scope)->check(CLI::IsMember({"companions", "workspace", "window"}));
    msg_send->add_option("--targets", msg_targets);
    auto* send_inc = msg_send->add_flag("--include-sender", include_sender);
    msg_send->add_flag("--exclude-sender", exclude_sender)->excludes(send_inc);
    msg_send->add_option("--reply-to", reply_to);
    msg_send->callback([&] { command = "msg.send"; });
    auto* msg_broadcast = msg->add_subcommand("broadcast", "Broadcast a message to multiple panes");
    options.add(msg_broadcast, false, false);
    auto* msg_bc_body = msg_broadcast->add_option("text,--text", msg_text, "Message body");
    msg_broadcast->add_flag("--stdin", stdin_text)->excludes(msg_bc_body);
    msg_broadcast->add_option("--scope", scope)->check(CLI::IsMember({"companions", "workspace", "window"}));
    msg_broadcast->add_option("--targets", msg_targets);
    msg_broadcast->add_option("--pane", options.pane);
    msg_broadcast->add_option("--reply-to", reply_to);
    auto* bc_inc = msg_broadcast->add_flag("--include-sender", include_sender);
    msg_broadcast->add_flag("--exclude-sender", exclude_sender)->excludes(bc_inc);
    msg_broadcast->callback([&] { command = "msg.broadcast"; });
    auto* msg_read = msg->add_subcommand("read", "Read unacknowledged messages for a pane");
    options.add(msg_read, true, true);
    msg_read->add_option("--limit", limit)->check(CLI::Range(1, 1000));
    msg_read->add_flag("--ack", msg_ack);
    msg_read->add_flag("--wait", msg_wait_flag);
    msg_read->add_option("--timeout-ms", timeout_ms)->check(CLI::PositiveNumber);
    msg_read->add_option("--after", msg_after);
    msg_read->add_flag("--headers-only", headers_only);
    msg_read->add_option("--from", from_filter);
    msg_read->add_option("--reply-to", reply_to);
    msg_read->callback([&] { command = "msg.read"; });
    auto* msg_ack_cmd = msg->add_subcommand("ack", "Acknowledge and remove messages from a pane inbox");
    options.add(msg_ack_cmd, true, true);
    msg_ack_cmd->add_option("ids", msg_ids);
    msg_ack_cmd->add_option("--up-to", msg_up_to)->check(CLI::PositiveNumber);
    msg_ack_cmd->add_option("--expected-generation", expected_gen)->check(CLI::PositiveNumber);
    msg_ack_cmd->callback([&] { command = "msg.ack"; });
    auto* msg_wait = msg->add_subcommand("wait", "Wait until a matching message is available in a pane inbox");
    options.add(msg_wait, true, true);
    msg_wait->add_option("--limit", limit)->check(CLI::Range(1, 1000));
    msg_wait->add_flag("--ack", msg_ack);
    msg_wait->add_option("--after", msg_after);
    msg_wait->add_flag("--headers-only", headers_only);
    msg_wait->add_option("--from", from_filter);
    msg_wait->add_option("--reply-to", reply_to);
    msg_wait->add_option("--timeout-ms", timeout_ms)->check(CLI::PositiveNumber);
    msg_wait->callback([&] { command = "msg.wait"; });
    std::string mcp_profile = shellstead::environment_value("SHELLSTEAD_MCP_PROFILE");
    if (mcp_profile.empty()) mcp_profile = "full";
    bool mcp_compact_replies = shellstead::environment_value("SHELLSTEAD_MCP_COMPACT_REPLIES") == "1";
    bool mcp_allow_raw_rpc = shellstead::environment_value("SHELLSTEAD_MCP_ALLOW_RAW_RPC") == "1";
    bool mcp_external_peer = shellstead::environment_value("SHELLSTEAD_EXTERNAL_PEER") == "1";
    auto* mcp = app.add_subcommand("mcp", "Run Model Context Protocol stdio server");
    options.add(mcp);
    mcp->add_option("--profile", mcp_profile, "Tool catalog profile (full, compact, or minimal)")
        ->check(CLI::IsMember({"full", "compact", "minimal"}));
    mcp->add_flag("--compact-replies", mcp_compact_replies, "Avoid duplicating structuredContent JSON in content.text");
    mcp->add_flag("--allow-raw-rpc", mcp_allow_raw_rpc, "Expose raw_rpc tool in minimal profile (startup-only)");
    mcp->add_flag("--external-peer", mcp_external_peer, "Opt in as an external peer (ext:<uuid>) with automatic lease renewal when outside a pane");
    mcp->callback([&] { command = "mcp"; });
    CLI11_PARSE(app, argc, argv);
    try {
        if (command == "mcp") {
            const shellstead::McpOptions mcp_opts{
                options.socket, options.token_file, mcp_profile, mcp_compact_replies,
                mcp_allow_raw_rpc, mcp_external_peer};
            return shellstead::run_mcp_server(mcp_opts);
        }
        auto args = options.args();
        shellstead::Json request = {{"cmd", command}};
        if (command.starts_with("session.")) request["target"] = options.target;
        if (command == "session.type") {
            if (stdin_text) text = shellstead::read_bounded_stream(std::cin, shellstead::request_limit);
            args["text"] = text;
            args["select"] = select;
        }
        if (command == "session.status") args["status"] = state;
        if (command == "session.text") {
            if (all) args["all"] = true;
            if (lines) args["lines"] = lines;
            if (since_line.has_value()) args["sinceLine"] = *since_line;
            if (!grep_needle.empty()) args["grep"] = grep_needle;
        }
        if (command == "events.read") {
            if (run.empty() != after.empty()) throw std::runtime_error("events.read requires --run and --after together");
            if (!run.empty()) { args["run"] = run; args["after"] = after; }
            if (!kinds.empty()) args["kinds"] = kinds;
            if (limit) args["limit"] = limit;
        }
        if (command == "session.wait") {
            args["status"] = state;
            if (timeout_ms) args["timeoutMs"] = timeout_ms;
            // Default to the caller's own session when --target is omitted.
            if (options.target == "active" && !env_session_id.empty()) request["target"] = env_session_id;
        }
        if (command == "msg.send") {
            if (stdin_text) msg_text = shellstead::read_bounded_stream(std::cin, shellstead::request_limit);
            if (msg_text.empty()) throw std::runtime_error("msg send requires TEXT or --stdin");
            if (!msg_targets.empty() || !scope.empty()) {
                if (msg_targets.empty() && !env_session_id.empty()) request["target"] = env_session_id;
                else if (options.target != "active") request["target"] = options.target;
                if (!scope.empty()) args["scope"] = scope;
                if (!msg_targets.empty()) args["targets"] = msg_targets;
                if (include_sender) args["excludeSender"] = false;
                else if (exclude_sender) args["excludeSender"] = true;
            } else {
                request["target"] = options.target;
            }
            args["text"] = msg_text;
            if (!from_session.empty()) args["fromSession"] = from_session;
            if (!from_pane.empty()) args["fromPane"] = from_pane;
            if (!reply_to.empty()) args["replyTo"] = reply_to;
        }
        if (command == "msg.broadcast") {
            if (stdin_text) msg_text = shellstead::read_bounded_stream(std::cin, shellstead::request_limit);
            if (msg_text.empty()) throw std::runtime_error("msg broadcast requires TEXT or --stdin");
            // scope=workspace/companions resolves relative to a reference session,
            // so anchor scope-based broadcasts to the caller's own session. Explicit
            // --targets messages need no anchor and stay independent of the caller.
            if (msg_targets.empty() && !env_session_id.empty()) request["target"] = env_session_id;
            args["text"] = msg_text;
            if (!scope.empty()) args["scope"] = scope;
            if (!msg_targets.empty()) args["targets"] = msg_targets;
            if (!from_session.empty()) args["fromSession"] = from_session;
            if (!from_pane.empty()) args["fromPane"] = from_pane;
            if (!reply_to.empty()) args["replyTo"] = reply_to;
            if (include_sender) args["excludeSender"] = false;
            else if (exclude_sender) args["excludeSender"] = true;
        }
        if (command == "msg.read" || command == "msg.ack" || command == "msg.wait") {
            if (limit) args["limit"] = limit;
            if (msg_ack) args["ack"] = true;
            if (msg_wait_flag && command == "msg.read") args["wait"] = true;
            if (msg_after.has_value() && (command == "msg.read" || command == "msg.wait")) args["after"] = *msg_after;
            if (headers_only && (command == "msg.read" || command == "msg.wait")) args["headersOnly"] = true;
            if (!from_filter.empty()) args["fromSession"] = from_filter;
            if (!reply_to.empty()) args["replyTo"] = reply_to;
            if ((command == "msg.wait" || (command == "msg.read" && msg_wait_flag)) && timeout_ms) {
                args["timeoutMs"] = timeout_ms;
            }
            if (command == "msg.ack") {
                if (msg_up_to.has_value()) {
                    if (!expected_gen.has_value()) {
                        throw std::runtime_error("msg ack --up-to requires --expected-generation");
                    }
                    args["upTo"] = *msg_up_to;
                    args["expectedGeneration"] = *expected_gen;
                } else {
                    if (msg_ids.empty()) throw std::runtime_error("msg ack requires message IDs or --up-to");
                    args["ids"] = msg_ids;
                }
            }
            // Default the inbox to the caller's own session/pane when --target/--pane are omitted.
            request["target"] = options.target;
            if (options.target == "active" && !env_session_id.empty()) request["target"] = env_session_id;
            if (!args.contains("pane") && !args.contains("paneID")) {
                if (!env_pane_id.empty()) args["paneID"] = env_pane_id;
                else if (!env_pane_role.empty()) args["pane"] = env_pane_role;
            }
        }
        if (!args.empty()) request["args"] = args;
        const int req_timeout = shellstead::command_timeout_seconds(command, args);
        if (command != "events.read" || one_read) {
            auto [response, raw] = options.send(request, req_timeout);
            return print_response(options, response, raw, command);
        }
        bool long_poll = false;
        try {
            const auto [ver_resp, ver_raw] = options.send({{"cmd", "version"}}, 5);
            if (ver_resp.value("ok", false) && ver_resp.contains("result")) {
                const auto caps = ver_resp.at("result").value("capabilities", shellstead::Json::array());
                long_poll = std::ranges::contains(caps, "long-poll");
            }
        } catch (...) {}
        shellstead::install_termination_handlers();
        std::stop_source cancel_source;
        std::jthread signal_watcher([&](std::stop_token watcher_stop) {
            while (!watcher_stop.stop_requested()) {
                if (shellstead::termination_requested()) {
                    cancel_source.request_stop();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });
        while (!shellstead::termination_requested() && std::cout.good()) {
            std::pair<shellstead::Json, std::string> reply;
            try {
                reply = options.send(request, long_poll ? 8 : 5, cancel_source.get_token());
            } catch (const std::exception&) {
                if (shellstead::termination_requested()) break;
                throw;
            }
            const auto& [response, raw] = reply;
            if (!response.at("ok").get<bool>()) return print_response(options, response, raw, command);
            const auto& batch = response.at("result").at("events");
            for (const auto& event : batch.at("items")) {
                if (!std::cout.good()) return 0;
                if (options.json) {
                    std::cout << event.dump() << '\n' << std::flush;
                } else {
                    std::cout << event.at("seq") << " "
                              << sanitize_terminal_text(event.at("kind").get_ref<const std::string&>()) << " "
                              << sanitize_terminal_text(event.value("session", "")) << '\n' << std::flush;
                }
            }
            args["run"] = batch.at("run");
            args["after"] = std::to_string(batch.at("next").get<std::uint64_t>());
            if (long_poll) args["waitMs"] = 3000;
            request["args"] = args;
            if (!long_poll) {
                for (int i = 0; i < 4 && !shellstead::termination_requested(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "shellsteadctl: " << error.what() << '\n';
        return 1;
    }
}
