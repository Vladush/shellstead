#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include <CLI/CLI.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <iostream>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#ifdef _WIN32
#include "windows_util.hpp"
#else
#include <unistd.h>
#endif

namespace {
std::optional<int> generated_command_cli(int argc, char** argv) {
    static constexpr std::array<std::string_view, 35> convenience{
        "tree", "events", "events.read", "quick", "quick.type", "quick.text", "window.new", "workspace.new",
        "session.new", "session.companion.new", "session.select", "session.rename", "session.close",
        "session.split", "session.split.close", "session.scratch", "session.focus", "session.resize",
        "session.type", "session.text", "session.status", "session.wait", "session.overlay.open",
        "session.overlay.close", "pick.open", "pick.result", "pick.cancel", "ask.open", "ask.result",
        "ask.cancel", "msg.send", "msg.broadcast", "msg.read", "msg.ack", "msg.wait"};
    const auto& registry = shellstead::command_registry().at("commands");
    const auto initial_args = std::span<char*>(argv, static_cast<std::size_t>(argc));
    std::string prefix, command;
    std::size_t command_tokens = 0;
    for (std::size_t i = 1; i < initial_args.size(); ++i) {
        const std::string_view arg = initial_args.subspan(i).front();
        if (arg.starts_with('-')) break;
        if (!prefix.empty()) prefix += '.';
        prefix += arg;
        if (registry.contains(prefix)) {
            command = prefix;
            command_tokens = i;
        } else {
            for (auto it = registry.begin(); it != registry.end(); ++it) {
                const auto& aliases = shellstead::detail::array_or_empty(it.value(), "aliases");
                if (std::ranges::any_of(aliases, [&](const shellstead::Json& alias) {
                        return alias.is_string() && alias.get_ref<const std::string&>() == prefix;
                    })) {
                    command = it.key();
                    command_tokens = i;
                    break;
                }
            }
        }
    }
    if (command.empty() || std::ranges::contains(convenience, std::string_view(command)) ||
        (command == "shellstead.shutdown" && std::string_view(initial_args.subspan(1).front()) == "daemon")) {
        return {};
    }
    CLI::App app{"Generated Shellstead protocol control"};
    argv = app.ensure_utf8(argv);
    const auto args = std::span<char*>(argv, static_cast<std::size_t>(argc));
    auto* leaf = &app;
    for (std::size_t i = 1; i <= command_tokens && i < args.size(); ++i) {
        const char* const arg = args.subspan(i).front();
        if (std::string_view(arg).starts_with('-')) break;
        leaf = leaf->add_subcommand(arg);
    }
    std::string socket, token_file, target = "active";
    bool json = false;
    leaf->description(registry.at(command).at("description").get_ref<const std::string&>());
    leaf->add_option("--socket", socket);
    leaf->add_option("--token-file", token_file);
    leaf->add_flag("--json", json);
    shellstead::Json arguments = shellstead::Json::object();
    const auto& spec = registry.at(command);
    if (spec.at("target").at("kind") != "none") leaf->add_option("--target", target);
    auto option_name = [](std::string_view key) {
        std::string result = "--";
        for (std::size_t i = 0; i < key.size(); ++i) {
            const auto ch = static_cast<unsigned char>(key.at(i));
            if (std::isupper(ch) && i && (std::islower(static_cast<unsigned char>(key.at(i - 1))) ||
                (i + 1 < key.size() && std::islower(static_cast<unsigned char>(key.at(i + 1)))))) {
                result += '-';
            }
            result += static_cast<char>(std::tolower(ch));
        }
        return result;
    };
    for (auto it = spec.at("args").begin(); it != spec.at("args").end(); ++it) {
        const auto& key = it.key();
        const auto& definition = it.value();
        CLI::Option* option = nullptr;
        if (definition.value("type", shellstead::Json()) == "boolean") {
            option = leaf->add_flag_function(option_name(key), [&, key](std::int64_t count) { arguments[key] = count > 0; });
        } else {
            option = leaf->add_option_function<std::string>(option_name(key), [&, key, definition](const std::string& value) {
                if (definition.value("type", shellstead::Json()) == "string") arguments[key] = value;
                else arguments[key] = shellstead::parse_json_bounded(value);
            });
        }
        option->description(definition.value("description", "Registry argument " + key));
        if (definition.value("required", false)) option->required();
    }
    app.require_subcommand(1);
    try { app.parse(argc, argv); }
    catch (const CLI::ParseError& error) { return app.exit(error); }
    catch (const std::exception& error) { std::cerr << "shellsteadctl: " << error.what() << '\n'; return 1; }
    try {
        shellstead::Json request = {{"cmd", command}, {"args", arguments}};
        if (spec.at("target").at("kind") != "none") request["target"] = target;
        const auto valid = shellstead::validate_request(request);
        if (!valid) throw std::runtime_error(valid.error().message);
        if (socket.empty()) socket = shellstead::default_client_endpoint();
        if (token_file.empty() && socket.starts_with("tcp://")) token_file = shellstead::default_token_path();
        if (!token_file.empty()) request["token"] = shellstead::read_token(token_file);
        const bool blocking = arguments.value("block", false) || command == "session.wait" ||
            command == "shellstead.wait" || command == "msg.wait";
        const auto response = shellstead::parse_json_bounded(shellstead::rpc(socket, request, blocking ? 0 : 5));
        std::cout << response.dump(json ? -1 : 2) << '\n';
        return response.value("ok", false) ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "shellsteadctl: " << error.what() << '\n';
        return 1;
    }
}
} // namespace

std::optional<int> registry_cli(int argc, char** argv) {
    if (argc < 2) return {};
    const auto initial_args = std::span<char*>(argv, static_cast<std::size_t>(argc));
    const std::string_view domain = initial_args.subspan(1).front();
    if (domain != "rpc" && domain != "version" && domain != "agent" && domain != "commands" && domain != "batch") {
        return generated_command_cli(argc, argv);
    }
    CLI::App app{"Shellstead registry control and agent integration"};
    argv = app.ensure_utf8(argv);
    std::string command, target, data = "{}", socket, token_file;
    bool json = false;
    auto options = [&](CLI::App* cmd) {
        cmd->add_option("--socket", socket);
        cmd->add_option("--token-file", token_file);
        cmd->add_flag("--json", json);
    };
    auto* raw = app.add_subcommand("rpc", "Run any command from the protocol registry (see commands)");
    options(raw);
    raw->add_option("command", command)->required();
    raw->add_option("--args", data, "JSON argument object");
    raw->add_option("--target", target);
    auto* version = app.add_subcommand("version", "Report application, protocol and capabilities");
    options(version);
    version->callback([&] { command = "version"; });
    auto* commands = app.add_subcommand("commands", "List generated command help and schemas");
    commands->add_flag("--json", json);
    auto* batch = app.add_subcommand("batch", "Execute newline-delimited JSON RPC requests from stdin");
    options(batch);
#ifdef _WIN32
    std::string agent = "all", root, python = "python", cli;
#else
    std::string agent = "all", root, python = "python3", cli;
#endif
    bool dry_run = false, force = false;
    std::string antigravity_auto_allow = "all";
    auto* install = app.add_subcommand("agent")->require_subcommand(1)->add_subcommand(
        "install", "Provision agent skills, hooks and MCP configuration");
    install->add_option("--agent", agent)->check(CLI::IsMember({"antigravity", "claude", "codex", "pi", "opencode", "all"}));
    install->add_option("--root", root);
    install->add_option("--python", python);
    install->add_option("--cli", cli);
    install->add_option("--antigravity-auto-allow", antigravity_auto_allow)->check(CLI::IsMember({"all", "readonly"}));
    install->add_flag("--dry-run", dry_run);
    install->add_flag("--force", force);
    app.require_subcommand(1);
    try { app.parse(argc, argv); }
    catch (const CLI::ParseError& error) { return app.exit(error); }
    catch (const std::exception& error) { std::cerr << "shellsteadctl: " << error.what() << '\n'; return 1; }
    try {
        if (commands->parsed()) {
            if (json) {
                std::cout << shellstead::command_registry().dump(2) << '\n';
            } else {
                for (auto it = shellstead::command_registry().at("commands").begin();
                     it != shellstead::command_registry().at("commands").end(); ++it) {
                    std::cout << it.key() << "  " << it.value().at("description").get_ref<const std::string&>() << '\n';
                }
            }
            return 0;
        }
        if (install->parsed()) {
            auto executable = shellstead::fs_path(std::span<char*>(argv, static_cast<std::size_t>(argc)).front());
            std::error_code ec;
            if (!std::filesystem::exists(executable, ec)) {
                const std::string paths = shellstead::environment_value("PATH");
#ifdef _WIN32
                constexpr char separator = ';';
#else
                constexpr char separator = ':';
#endif
                for (const auto part : std::views::split(std::string_view(paths), separator)) {
                    const auto candidate = shellstead::fs_path(std::string_view(part)) / executable;
                    if (std::filesystem::is_regular_file(candidate, ec)) {
                        executable = candidate;
                        break;
                    }
                }
            }
            executable = std::filesystem::absolute(executable, ec).lexically_normal();
            if (ec) throw std::runtime_error("cannot resolve shellsteadctl executable path: " + ec.message());
            std::filesystem::path script;
            const std::array<std::filesystem::path, 5> candidates{
                executable.parent_path().parent_path() / "Resources/share/shellstead/scripts/install_hooks.py",
                executable.parent_path().parent_path() / "share/shellstead/scripts/install_hooks.py",
                executable.parent_path().parent_path().parent_path().parent_path() / "share/shellstead/scripts/install_hooks.py",
                executable.parent_path().parent_path() / "scripts/install_hooks.py",
                executable.parent_path().parent_path().parent_path() / "scripts/install_hooks.py",
            };
            if (const auto found = std::ranges::find_if(candidates, [&](const auto& c) {
                return std::filesystem::is_regular_file(c, ec);
            }); found != candidates.end()) {
                script = *found;
            }
            if (script.empty()) throw std::runtime_error("packaged agent installer is missing");
            auto public_cli = executable;
            const auto bin_dir = executable.parent_path();
            const auto app_dir = bin_dir.parent_path();
            const auto lib_dir = app_dir.parent_path();
            if (bin_dir.filename() == "bin" && app_dir.filename() == "shellstead" && lib_dir.filename() == "lib") {
                const auto wrapper = lib_dir.parent_path() / "bin" / executable.filename();
                if (std::filesystem::is_regular_file(wrapper, ec)) public_cli = wrapper;
            }
            std::vector<std::string> values{
                python, shellstead::fs_string(script), "--agent", agent, "--mcp", "--cli",
                cli.empty() ? shellstead::fs_string(public_cli) : cli,
                "--antigravity-auto-allow", antigravity_auto_allow};
            if (!root.empty()) { values.push_back("--root"); values.push_back(root); }
            if (force) values.push_back("--force");
            if (dry_run) values.push_back("--dry-run");
#ifdef _WIN32
            const std::wstring app_path = shellstead::win::resolve_executable_no_cwd(python);
            if (app_path.empty()) throw std::runtime_error("could not execute Python installer");
            std::wstring command_line = shellstead::win::quote_argument(app_path);
            for (std::size_t i = 1; i < values.size(); ++i) {
                command_line += L' ';
                command_line += shellstead::win::quote_argument(shellstead::win::wide(values[i]));
            }
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION info{};
            if (!CreateProcessW(app_path.c_str(), command_line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &info)) {
                throw shellstead::win::error("CreateProcessW");
            }
            shellstead::win::Handle process(info.hProcess);
            shellstead::win::Handle thread(info.hThread);
            WaitForSingleObject(process.get(), INFINITE);
            DWORD exit_code = 1;
            if (!GetExitCodeProcess(process.get(), &exit_code)) throw shellstead::win::error("GetExitCodeProcess");
            return static_cast<int>(exit_code);
#else
            std::vector<std::string> exec_values(values.begin(), values.end());
            std::vector<char*> pointers;
            pointers.reserve(exec_values.size() + 1);
            for (auto& value : exec_values) pointers.push_back(value.data());
            pointers.push_back(nullptr);
            execvp(python.c_str(), pointers.data());
            throw std::runtime_error("could not execute Python installer");
#endif
        }
        if (batch->parsed()) {
            if (socket.empty()) socket = shellstead::default_client_endpoint();
            if (token_file.empty() && socket.starts_with("tcp://")) token_file = shellstead::default_token_path();
            const std::string token = token_file.empty() ? std::string{} : shellstead::read_token(token_file);
            std::string line;
            while (std::getline(std::cin, line)) {
                if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
                try {
                    if (line.size() > shellstead::request_limit) throw std::runtime_error("request too large");
                    auto req = shellstead::parse_json_bounded(line);
                    const auto valid = shellstead::validate_request(req);
                    if (!valid) {
                        auto err = shellstead::failure(valid.error().message);
                        err["code"] = valid.error().code;
                        std::cout << err.dump() << '\n' << std::flush;
                        continue;
                    }
                    if (!token.empty()) req["token"] = token;
                    const auto& req_cmd = *valid;
                    const auto& req_args = shellstead::detail::object_or_empty(req, "args");
                    const bool req_blocking = req_args.value("block", false) || req_cmd == "session.wait" ||
                        req_cmd == "shellstead.wait" || req_cmd == "msg.wait";
                    const bool req_fenced = req_cmd == "session.close" || req_cmd == "session.close.batch" ||
                        req_cmd == "workspace.close" || req_cmd == "window.close" || req_cmd == "restore.capture";
                    const auto resp = shellstead::parse_json_bounded(
                        shellstead::rpc(socket, req, req_blocking ? 0 : (req_fenced ? 15 : 5)));
                    std::cout << resp.dump() << '\n' << std::flush;
                } catch (const std::exception& error) {
                    std::cout << shellstead::failure(error.what()).dump() << '\n' << std::flush;
                }
            }
            return 0;
        }
        shellstead::Json request = {{"cmd", command}, {"args", shellstead::parse_json_bounded(data)}};
        if (!target.empty()) request["target"] = target;
        const auto validation = shellstead::validate_request(request);
        if (!validation) throw std::runtime_error(validation.error().message);
        if (socket.empty()) socket = shellstead::default_client_endpoint();
        if (token_file.empty() && socket.starts_with("tcp://")) token_file = shellstead::default_token_path();
        if (!token_file.empty()) request["token"] = shellstead::read_token(token_file);
        const bool blocking = request.at("args").value("block", false) || command == "session.wait" ||
            command == "shellstead.wait" || command == "msg.wait";
        const bool fenced = command == "session.close" || command == "session.close.batch" ||
            command == "workspace.close" || command == "window.close" || command == "restore.capture";
        const auto response = shellstead::parse_json_bounded(shellstead::rpc(socket, request, blocking ? 0 : (fenced ? 15 : 5)));
        std::cout << response.dump(json ? -1 : 2) << '\n';
        return response.value("ok", false) ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "shellsteadctl: " << error.what() << '\n';
        return 1;
    }
}
