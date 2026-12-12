#include "shellstead/ipc.hpp"
#include "shellstead/mcp_server.hpp"
#include "shellstead/signal_flag.hpp"
#include <CLI/CLI.hpp>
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
        if (!token_path.empty()) {
            with_token = request;
            with_token["token"] = shellstead::read_token(token_path);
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

int print_response(const Options& options, const shellstead::Json& response, const std::string& raw) {
    if (options.json) {
        std::cout << raw << '\n';
    } else if (!response.at("ok").get<bool>()) {
        std::cerr << "error: " << sanitize_terminal_text(response.value("error", "unknown error")) << '\n';
    } else {
        const auto result = response.value("result", shellstead::Json::object());
        if (result.contains("text")) {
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
    std::string command, text, state, after, run;
    std::vector<std::string> kinds;
    bool stdin_text = false, all = false, select = false, one_read = false;
    int lines = 0, limit = 0;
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
    read->add_option("--lines", lines)->check(CLI::PositiveNumber)->excludes(all_flag);
    read->callback([&] { command = "session.text"; });
    auto* status = session->add_subcommand("status");
    options.add(status, true, true);
    status->add_option("state", state)->required()->check(CLI::IsMember({"idle", "active", "blocked", "completed"}));
    status->callback([&] { command = "session.status"; });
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
    std::string mcp_profile = shellstead::environment_value("SHELLSTEAD_MCP_PROFILE");
    if (mcp_profile.empty()) mcp_profile = "full";
    bool mcp_compact_replies = shellstead::environment_value("SHELLSTEAD_MCP_COMPACT_REPLIES") == "1";
    auto* mcp = app.add_subcommand("mcp", "Run Model Context Protocol stdio server");
    options.add(mcp);
    mcp->add_option("--profile", mcp_profile, "Tool catalog profile (full or compact)")->check(CLI::IsMember({"full", "compact"}));
    mcp->add_flag("--compact-replies", mcp_compact_replies, "Avoid duplicating structuredContent JSON in content.text");
    mcp->callback([&] { command = "mcp"; });
    CLI11_PARSE(app, argc, argv);
    try {
        if (command == "mcp") {
            const shellstead::McpOptions mcp_opts{options.socket, options.token_file, mcp_profile, mcp_compact_replies};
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
        }
        if (command == "events.read") {
            if (run.empty() != after.empty()) throw std::runtime_error("events.read requires --run and --after together");
            if (!run.empty()) { args["run"] = run; args["after"] = after; }
            if (!kinds.empty()) args["kinds"] = kinds;
            if (limit) args["limit"] = limit;
        }
        if (!args.empty()) request["args"] = args;
        if (command != "events.read" || one_read) {
            auto [response, raw] = options.send(request);
            return print_response(options, response, raw);
        }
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
                reply = options.send(request, 5, cancel_source.get_token());
            } catch (const std::exception&) {
                if (shellstead::termination_requested()) break;
                throw;
            }
            const auto& [response, raw] = reply;
            if (!response.at("ok").get<bool>()) return print_response(options, response, raw);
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
            request["args"] = args;
            for (int i = 0; i < 4 && !shellstead::termination_requested(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "shellsteadctl: " << error.what() << '\n';
        return 1;
    }
}
