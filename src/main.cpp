#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include "shellstead/pty_session.hpp"
#include "shellstead/signal_flag.hpp"
#include <CLI/CLI.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <ranges>
#include <string_view>

namespace {
using shellstead::Json;

std::uint64_t sequence(std::string_view text) {
    std::uint64_t value = 0;
    if (!shellstead::parse_uint(text, value)) throw std::runtime_error("invalid event cursor");
    return value;
}

constexpr bool valid_uuid(std::string_view s) noexcept {
    if (s.size() != 36) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return false;
            continue;
        }
        const auto ch = static_cast<unsigned char>(s[i]);
        const bool is_hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (!is_hex) return false;
    }
    return true;
}

constexpr std::array<std::string_view, 18> event_kinds{
    "status", "notify", "session.created", "session.closed", "session.selected",
    "tree.changed", "pane.split", "pane.scratch", "pane.focused", "remote.opened", "remote.closed", "app.launched", "message",
    "inbox.discarded", "inbox.drained", "peer.joined", "peer.left", "peer.expired"};
} // namespace

int main(int argc, char** argv) {
    CLI::App app{"shellstead Milestone 1: one real headless PTY session"};
    argv = app.ensure_utf8(argv);
    std::string socket, token_file, cwd, name = "headless";
    int tcp_port = -1, cols = 80, rows = 24;
    bool tcp_only = false;
    std::vector<std::string> program;
    app.add_option("--socket", socket);
    app.add_option("--tcp-port", tcp_port)->check(CLI::Range(0, 65535));
    app.add_option("--token-file", token_file);
    app.add_option("--cwd", cwd);
    app.add_flag("--tcp-only", tcp_only, "Explicit authenticated TCP-only mode; AF_UNIX is normally enabled");
    app.add_option("--name", name);
    app.add_option("--cols", cols)->check(CLI::Range(1, 32767));
    app.add_option("--rows", rows)->check(CLI::Range(1, 32767));
    app.add_option("program", program)->expected(-1);
    CLI11_PARSE(app, argc, argv);
    try {
        if (cwd.empty()) cwd = shellstead::fs_string(std::filesystem::current_path());
        if (socket.empty()) socket = shellstead::default_socket();
        if (!std::filesystem::is_directory(shellstead::fs_path(cwd))) throw std::runtime_error("working directory does not exist");
        cwd = shellstead::fs_string(std::filesystem::absolute(shellstead::fs_path(cwd)));
        if (program.empty()) {
#ifdef _WIN32
            auto shell = shellstead::environment_value("COMSPEC");
            program = {shell.empty() ? "cmd.exe" : shell};
#else
            auto shell = shellstead::environment_value("SHELL");
            program = {shell.empty() ? "/bin/sh" : shell, "-i"};
#endif
        }
        const auto sid = shellstead::uuid(), wid = shellstead::uuid(), workspace = shellstead::uuid(), pane = shellstead::uuid();
        shellstead::EventRingBuffer events;
        std::mutex state_mutex;
        std::string status = "idle";
        std::atomic<bool> quit{false}, exited{false}, started{false};
        std::atomic<int> exit_code{0};
        // State captured by the PTY exit callback must outlive the session on failure too.
        shellstead::PtySession session;
        shellstead::ServerOptions server_options{socket, {}, token_file};
        server_options.unix_enabled = !tcp_only;
        if (tcp_only && tcp_port < 0) throw std::runtime_error("--tcp-only requires --tcp-port");
        if (tcp_port >= 0) server_options.tcp_port = static_cast<std::uint16_t>(tcp_port);
        shellstead::ControlServer server(server_options, [&](const Json& request) -> Json {
            if (!started) return shellstead::failure("session is starting");
            std::optional<Json> normalized;
            if (request.is_object() && request.contains("cmd") && request.at("cmd") == "shellstead.resize" &&
                !request.contains("target")) {
                normalized = request;
                (*normalized)["target"] = "active";
            }
            const auto validation = shellstead::validate_request(normalized ? *normalized : request);
            if (!validation) {
                Json err = shellstead::failure(validation.error().message);
                err["code"] = validation.error().code ? validation.error().code : -32602;
                return err;
            }
            const std::string& cmd = *validation;
            const auto args = request.value("args", Json::object());
            if (cmd == "shellstead.shutdown") { quit = true; return shellstead::success(); }
            if (cmd == "events.read") {
                std::optional<std::pair<std::string, std::uint64_t>> cursor;
                if (args.contains("run") != args.contains("after")) return shellstead::failure("events.read requires --run and --after together");
                if (args.contains("run")) {
                    auto run = args.at("run").get<std::string>();
                    if (!valid_uuid(run)) return shellstead::failure("invalid event run id");
                    std::ranges::transform(run, run.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    cursor = std::pair(std::move(run), sequence(args.at("after").get_ref<const std::string&>()));
                }
                std::set<std::string, std::less<>> kinds;
                for (const auto& field : args.value("kinds", std::vector<std::string>{})) {
                    for (const auto part : std::views::split(std::string_view(field), ',')) {
                        std::string_view kind(part);
                        const auto first = kind.find_first_not_of(" \t\n\r");
                        if (first == std::string_view::npos) kind = {};
                        else {
                            const auto last = kind.find_last_not_of(" \t\n\r");
                            kind = kind.substr(first, last - first + 1);
                        }
                        if (!std::ranges::contains(event_kinds, kind)) return shellstead::failure("invalid event kind: " + std::string(kind));
                        kinds.emplace(kind);
                    }
                }
                const std::int64_t limit = args.value("limit", std::int64_t{100});
                if (limit < 1 || limit > 1000) return shellstead::failure("event limit must be between 1 and 1000");
                return events.read(cursor, kinds, static_cast<std::size_t>(limit));
            }
            const auto window = args.value("window", std::string("active"));
            if (shellstead::contains_nul(window) || (window != "active" && (window.empty() || !wid.starts_with(window)))) {
                return shellstead::failure("window not found");
            }
            if (cmd == "tree") {
                std::scoped_lock lock(state_mutex);
                if (args.value("compact", false)) {
                    Json node = {{"id", sid}, {"name", name}, {"status", status}, {"active", true},
                        {"panes", Json::array({{{"id", pane}, {"role", "left"}}})}};
                    return shellstead::success({{"tree", {{"window", wid},
                        {"workspaces", Json::array({{{"id", workspace}, {"name", "default"},
                            {"active", true}, {"sessions", Json::array({std::move(node)})}}})}}}});
                }
                Json node = {{"id", sid}, {"name", name}, {"cwd", cwd}, {"active", true}, {"split", false},
                    {"overlay", false}, {"scratch", false}, {"flagged", false}, {"status", status},
                    {"surfaces", Json::array({{{"id", sid + ":left"}, {"kind", "primary"}, {"active", true}, {"visible", true}, {"paneID", pane}}})}};
                return shellstead::success({{"tree", {{"workspaces", Json::array({{{"id", workspace}, {"name", "default"},
                    {"active", true}, {"sessions", Json::array({std::move(node)})}}})}}}});
            }
            if (cmd != "session.type" && cmd != "session.text" && cmd != "session.status" && cmd != "shellstead.resize") {
                return shellstead::failure("unsupported command in milestone 1: " + cmd);
            }
            auto target = request.value("target", std::string("active"));
            if (shellstead::contains_nul(target)) return shellstead::failure("target must not contain NUL");
            std::string target_pane = "left";
            if (const auto sep = target.find(':'); sep != std::string::npos) {
                target_pane = target.substr(sep + 1);
                target.resize(sep);
            }
            if (target != "active" && (target.empty() || !sid.starts_with(target))) return shellstead::failure("session not found");
            auto requested_pane = args.value("pane", target_pane);
            if (args.contains("paneID")) {
                if (args["paneID"] == pane) requested_pane = "left";
                else if (!args.contains("pane") && cmd != "session.status") return shellstead::failure("pane not found");
            }
            if (requested_pane != "left" && requested_pane != "primary" && requested_pane != "top") {
                return shellstead::failure("only the primary pane exists in milestone 1");
            }
            if (cmd == "session.type") {
                if (!args.contains("text")) return shellstead::failure("session.type requires text");
                auto text = args.at("text").get<std::string>();
                if (shellstead::contains_nul(text)) return shellstead::failure("text must not contain NUL");
                // shellstead types real Return presses: LF becomes CR, not a bracketed paste.
                std::ranges::replace(text, '\n', '\r');
                if (exited || !session.write_input(text)) return shellstead::failure("session unavailable or input queue full");
                return shellstead::success({{"id", sid}, {"pane", "left"}});
            }
            if (cmd == "session.text") {
                const bool all = args.value("all", false);
                const std::int64_t lines = args.value("lines", std::int64_t{0});
                if (all && args.contains("lines")) return shellstead::failure("use either --all or --lines, not both");
                if (args.contains("lines") && (lines <= 0 || lines > std::numeric_limits<int>::max())) {
                    return shellstead::failure("--lines must be greater than 0");
                }
                const auto rev = session.revision();
                if (args.contains("afterRevision") && args.at("afterRevision").get<std::uint64_t>() == rev) {
                    return shellstead::success({{"id", sid}, {"pane", "left"}, {"paneID", pane},
                        {"revision", rev}, {"unchanged", true}, {"text", ""}});
                }
                auto text = session.dump_text(all || lines > 0);
                if (lines > 0) {
                    if (!text.empty() && text.back() == '\n') text.pop_back();
                    std::size_t pos = text.size();
                    std::size_t cut = 0;
                    for (std::int64_t i = 0; i < lines; ++i) {
                        if (pos == 0) { cut = 0; break; }
                        const auto nl = text.rfind('\n', pos - 1);
                        if (nl == std::string::npos) { cut = 0; break; }
                        cut = nl + 1;
                        pos = nl;
                    }
                    if (cut) text.erase(0, cut);
                }
                return shellstead::success({{"id", sid}, {"pane", "left"}, {"paneID", pane},
                    {"revision", rev}, {"unchanged", false}, {"text", std::move(text)}});
            }
            if (cmd == "session.status") {
                const auto& value = args.at("status").get_ref<const std::string&>();
                if (value != "idle" && value != "active" && value != "blocked" && value != "completed") {
                    return shellstead::failure("invalid agent status");
                }
                // UI-only status decoration is not silently claimed as implemented.
                for (const auto* key : {"blink", "autoReset", "sound", "color", "shape"}) {
                    if (args.contains(key)) return shellstead::failure(std::string(key) + " requires the GUI milestone");
                }
                std::scoped_lock lock(state_mutex);
                status = value;
                events.publish("status", sid, {{"name", name}, {"status", status}, {"pane", "left"}});
                return shellstead::success({{"id", sid}});
            }
            const auto width = args.at("cols").get<std::int64_t>(), height = args.at("rows").get<std::int64_t>();
            if (width < 1 || width > 32767 || height < 1 || height > 32767) return shellstead::failure("invalid terminal size");
            std::scoped_lock lock(state_mutex);
            session.resize(static_cast<std::uint16_t>(width), static_cast<std::uint16_t>(height));
            return shellstead::success();
        });
        shellstead::SpawnOptions options{program, cwd, {{"SHELLSTEAD_SOCKET", socket}, {"SHELLSTEAD_SESSION_ID", sid},
            {"SHELLSTEAD_PANE_ID", pane}, {"SHELLSTEAD_STATE_DIR", shellstead::fs_string(shellstead::fs_path(socket).parent_path())},
            {"TERM", "xterm-256color"}}, static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)};
        // Lock the endpoint before spawning: a second instance must not execute its command.
        server.start();
        if (tcp_port >= 0) {
            options.environment["SHELLSTEAD_TOKEN_FILE"] = token_file.empty()
                ? shellstead::fs_string(shellstead::fs_path(socket).parent_path() / "shellstead.token") : token_file;
        }
        if (tcp_only) {
            options.environment["SHELLSTEAD_SOCKET"] = "tcp://127.0.0.1:" + std::to_string(server.tcp_port());
        }
        events.publish("app.launched", "");
        events.publish("session.created", sid, {{"name", name}});
        session.spawn(options, [&](int code) {
            exit_code = code;
            exited = true;
            events.publish("session.closed", sid, {{"name", name}});
        });
        started = true;
        shellstead::install_termination_handlers();
        Json ready = {{"ready", true}, {"socket", options.environment["SHELLSTEAD_SOCKET"]},
            {"session", sid}, {"paneID", pane}, {"window", wid}, {"workspace", workspace}};
        if (tcp_port >= 0) ready["tcp_port"] = server.tcp_port();
        std::cout << ready.dump() << '\n' << std::flush;
        while (!quit && !shellstead::termination_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        server.stop();
        session.stop();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "shellstead-headless: " << error.what() << '\n';
        return 1;
    }
}
