#include "shellstead/ipc.hpp"
#include "shellstead/pty_session.hpp"
#include <CLI/CLI.hpp>
#include <algorithm>
#include <charconv>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <regex>
#include <sstream>

namespace {
volatile std::sig_atomic_t interrupted = 0;
void signal_handler(int) { interrupted = 1; }
using shellstead::Json;
std::uint64_t sequence(const std::string& text) {
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) throw std::runtime_error("invalid event cursor");
    return value;
}
bool valid_uuid(const std::string& s) {
    static const std::regex pattern("[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}");
    return std::regex_match(s, pattern);
}
const std::set<std::string> event_kinds = {"status", "notify", "session.created", "session.closed", "session.selected",
    "tree.changed", "pane.split", "pane.scratch", "pane.focused", "remote.opened", "remote.closed", "app.launched", "message"};
}
int main(int argc, char** argv) {
    CLI::App app{"shellstead Milestone 1: one real headless PTY session"};
    argv = app.ensure_utf8(argv);
    std::string socket, token_file, cwd = shellstead::fs_string(std::filesystem::current_path()), name = "headless";
    int tcp_port = -1, cols = 80, rows = 24;
    bool tcp_only = false;
    std::vector<std::string> program;
    app.add_option("--socket", socket); app.add_option("--tcp-port", tcp_port)->check(CLI::Range(0, 65535));
    app.add_option("--token-file", token_file); app.add_option("--cwd", cwd);
    app.add_flag("--tcp-only", tcp_only, "Explicit authenticated TCP-only mode; AF_UNIX is normally enabled");
    app.add_option("--name", name); app.add_option("--cols", cols)->check(CLI::Range(1, 32767));
    app.add_option("--rows", rows)->check(CLI::Range(1, 32767));
    app.add_option("program", program)->expected(-1);
    CLI11_PARSE(app, argc, argv);
    try {
        if (socket.empty()) socket = shellstead::default_socket();
        if (!std::filesystem::is_directory(shellstead::fs_path(cwd))) throw std::runtime_error("working directory does not exist");
        cwd = shellstead::fs_string(std::filesystem::absolute(shellstead::fs_path(cwd)));
        if (program.empty()) {
#ifdef _WIN32
            auto shell = shellstead::environment_value("COMSPEC"); program = {shell.empty() ? "cmd.exe" : shell};
#else
            auto shell = shellstead::environment_value("SHELL"); program = {shell.empty() ? "/bin/sh" : shell, "-i"};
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
            auto cmd = request.at("cmd").get<std::string>();
            if (cmd.starts_with("agterm-x.")) cmd.replace(0, 9, "shellstead.");
            const auto args = request.value("args", Json::object());
            if (!args.is_object()) return shellstead::failure("invalid request: args must be an object");
            if (cmd == "shellstead.shutdown") { quit = true; return shellstead::success(); }
            if (cmd == "events.read") {
                std::optional<std::pair<std::string, std::uint64_t>> cursor;
                if (args.contains("run") != args.contains("after")) return shellstead::failure("events.read requires --run and --after together");
                if (args.contains("run")) {
                    auto run = args.at("run").get<std::string>();
                    if (!valid_uuid(run)) return shellstead::failure("invalid event run id");
                    std::transform(run.begin(), run.end(), run.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    cursor = std::pair(run, sequence(args.at("after").get<std::string>()));
                }
                std::set<std::string> kinds;
                for (const auto& field : args.value("kinds", std::vector<std::string>{})) {
                    std::size_t begin = 0;
                    do {
                        auto end = field.find(',', begin); if (end == std::string::npos) end = field.size();
                        auto kind = field.substr(begin, end - begin);
                        auto first = kind.find_first_not_of(" \t\n\r"), last = kind.find_last_not_of(" \t\n\r");
                        kind = first == std::string::npos ? "" : kind.substr(first, last - first + 1);
                        if (!event_kinds.contains(kind)) return shellstead::failure("invalid event kind: " + kind);
                        kinds.insert(kind); begin = end + 1;
                    } while (begin <= field.size());
                }
                return events.read(cursor, kinds, args.value("limit", 100));
            }
            auto window = args.value("window", std::string("active"));
            if (window != "active" && (window.empty() || !wid.starts_with(window))) return shellstead::failure("window not found");
            if (cmd == "tree") {
                std::lock_guard lock(state_mutex);
                Json node = {{"id", sid}, {"name", name}, {"cwd", cwd}, {"active", true}, {"split", false},
                    {"overlay", false}, {"scratch", false}, {"flagged", false}, {"status", status},
                    {"surfaces", Json::array({{{"id", sid + ":left"}, {"kind", "primary"}, {"active", true}, {"visible", true}, {"paneID", pane}}})}};
                return shellstead::success({{"tree", {{"workspaces", Json::array({{{"id", workspace}, {"name", "default"},
                    {"active", true}, {"sessions", Json::array({node})}}})}}}});
            }
            if (cmd != "session.type" && cmd != "session.text" && cmd != "session.status" && cmd != "shellstead.resize")
                return shellstead::failure("unsupported command in milestone 1: " + cmd);
            auto target = request.value("target", std::string("active"));
            auto target_pane = std::string("left");
            if (auto sep = target.find(':'); sep != std::string::npos) {
                target_pane = target.substr(sep + 1); target.resize(sep);
            }
            if (target != "active" && (target.empty() || !sid.starts_with(target))) return shellstead::failure("session not found");
            auto requested_pane = args.value("pane", target_pane);
            if (args.contains("paneID")) {
                if (args["paneID"] == pane) requested_pane = "left";
                else if (!args.contains("pane") && cmd != "session.status") return shellstead::failure("pane not found");
            }
            if (requested_pane != "left" && requested_pane != "primary" && requested_pane != "top")
                return shellstead::failure("only the primary pane exists in milestone 1");
            if (cmd == "session.type") {
                if (!args.contains("text")) return shellstead::failure("session.type requires text");
                auto text = args.at("text").get<std::string>();
                if (text.find('\0') != std::string::npos) return shellstead::failure("text must not contain NUL");
                // shellstead types real Return presses: LF becomes CR, not a bracketed paste.
                std::replace(text.begin(), text.end(), '\n', '\r');
                if (exited || !session.write_input(text)) return shellstead::failure("session unavailable or input queue full");
                return shellstead::success({{"id", sid}, {"pane", "left"}});
            }
            if (cmd == "session.text") {
                bool all = args.value("all", false);
                int lines = args.value("lines", 0);
                if (all && args.contains("lines")) return shellstead::failure("use either --all or --lines, not both");
                if (args.contains("lines") && lines <= 0) return shellstead::failure("--lines must be greater than 0");
                auto text = session.dump_text(all || lines > 0);
                if (lines > 0) {
                    std::size_t position = text.size();
                    for (int i = 0; i < lines; ++i) {
                        if (position == 0) break;
                        position = text.rfind('\n', position - 1);
                        if (position == std::string::npos) break;
                    }
                    if (position != std::string::npos && position > 0) text.erase(0, position + 1);
                }
                return shellstead::success({{"id", sid}, {"pane", "left"}, {"text", text}});
            }
            if (cmd == "session.status") {
                const auto value = args.at("status").get<std::string>();
                if (value != "idle" && value != "active" && value != "blocked" && value != "completed")
                    return shellstead::failure("invalid agent status");
                // UI-only status decoration is not silently claimed as implemented.
                for (auto key : {"blink", "autoReset", "sound", "color", "shape"})
                    if (args.contains(key)) return shellstead::failure(std::string(key) + " requires the GUI milestone");
                std::lock_guard lock(state_mutex); status = value;
                events.publish("status", sid, {{"name", name}, {"status", status}, {"pane", "left"}});
                return shellstead::success({{"id", sid}});
            }
            auto width = args.at("cols").get<int>(), height = args.at("rows").get<int>();
            if (width < 1 || width > 32767 || height < 1 || height > 32767) return shellstead::failure("invalid terminal size");
            std::lock_guard lock(state_mutex);
            session.resize(static_cast<std::uint16_t>(width), static_cast<std::uint16_t>(height));
            return shellstead::success();
        });
        shellstead::SpawnOptions options{program, cwd, {{"SHELLSTEAD_SOCKET", socket}, {"SHELLSTEAD_SESSION_ID", sid},
            {"SHELLSTEAD_PANE_ID", pane}, {"SHELLSTEAD_STATE_DIR", shellstead::fs_string(shellstead::fs_path(socket).parent_path())},
            {"TERM", "xterm-256color"}}, static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)};
        // Lock the endpoint before spawning: a second instance must not execute its command.
        server.start();
        if (tcp_only) {
            options.environment["SHELLSTEAD_SOCKET"] = "tcp://127.0.0.1:" + std::to_string(server.tcp_port());
            options.environment["SHELLSTEAD_TOKEN_FILE"] = token_file.empty()
                ? shellstead::fs_string(shellstead::fs_path(socket).parent_path() / "shellstead.token") : token_file;
        }
        for (const auto& [key, value] : options.environment)
            if (key.starts_with("SHELLSTEAD_")) options.environment["AGTERM_" + key.substr(11)] = value;
        events.publish("app.launched", ""); events.publish("session.created", sid, {{"name", name}});
        session.spawn(options, [&](int code) { exit_code = code; exited = true; events.publish("session.closed", sid, {{"name", name}}); });
        started = true;
        std::signal(SIGINT, signal_handler); std::signal(SIGTERM, signal_handler);
        Json ready = {{"ready", true}, {"socket", options.environment["SHELLSTEAD_SOCKET"]}, {"session", sid}, {"paneID", pane}, {"window", wid}, {"workspace", workspace}};
        if (tcp_port >= 0) ready["tcp_port"] = server.tcp_port();
        std::cout << ready.dump() << std::endl;
        while (!quit && !interrupted) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        server.stop(); session.stop(); return 0;
    } catch (const std::exception& error) { std::cerr << "shellstead-headless: " << error.what() << '\n'; return 1; }
}
