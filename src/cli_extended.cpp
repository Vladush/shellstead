#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include <CLI/CLI.hpp>
#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace {
// The daemon resolves a relative path against its own working directory. The
// caller of the CLI means its own, so --cwd is made absolute here.
[[nodiscard]] std::string caller_cwd(const std::string& typed) {
#ifdef _WIN32
    // A leading slash names a path of another system: a daemon in WSL that is
    // reached over TCP. It is absolute there and must not get a drive letter.
    if (typed.starts_with('/')) return typed;
#endif
    std::error_code error;
    auto absolute = std::filesystem::absolute(shellstead::fs_path(typed), error);
    if (error) return typed;
    absolute = absolute.lexically_normal();
    // "dir/." normalises to "dir/": drop the empty last element, but keep a root.
    if (absolute.filename().empty() && absolute.has_parent_path() && absolute != absolute.root_path()) {
        absolute = absolute.parent_path();
    }
    return shellstead::fs_string(absolute);
}
} // namespace

std::optional<int> extended_cli(int argc, char** argv) {
    if (argc < 2) return {};
    auto cli_args = std::span<char*>(argv, static_cast<std::size_t>(argc));
    const std::string_view domain = cli_args[1];
    static constexpr std::array<std::string_view, 7> domains{"workspace", "window", "quick", "overlay", "pick", "ask", "daemon"};
    static constexpr std::array<std::string_view, 11> verbs{"new", "select", "rename", "close", "split", "scratch", "focus", "resize", "overlay", "companion", "agent"};
    if (!std::ranges::contains(domains, domain) &&
        !(domain == "session" && argc > 2 && std::ranges::contains(verbs, std::string_view(cli_args[2])))) {
        return {};
    }
    CLI::App app{"shellstead session and interactive control"};
    argv = app.ensure_utf8(argv);
    cli_args = std::span<char*>(argv, static_cast<std::size_t>(argc));
    std::string command, socket, token_file, target = "active", window, name, cwd, launch, workspace, parent;
    std::string mode = "toggle", axis, pane, title, message, input, value, placeholder, prompt, query, id, text;
    std::string text_file, markdown_file, image_file, html, url;
    std::string pane_id, agent_harness, agent_model, agent_effort, agent_role, meta_source;
    bool follow = false;
    int tail = 0;
    std::vector<std::string> buttons;
    bool json = false, no_select = false, no_block = false, block = false, allow_custom = false, all = false;
    bool guard_unread = true, no_guard_unread = false, force = false;
    bool lock_flag = false, unlock_flag = false, pin_flag = false, clear_flag = false;
    int percent = 100;
    double ratio = .5;
    auto common = [&](CLI::App* cmd, bool targeted = false) {
        cmd->add_option("--socket", socket);
        cmd->add_flag("--json", json);
        cmd->add_option("--token-file", token_file);
        cmd->add_option("--window", window);
        if (targeted) cmd->add_option("--target", target);
    };
    auto* session = app.add_subcommand("session")->require_subcommand(1);
    auto add_new = [&](CLI::App* cmd, bool companion) {
        common(cmd, companion);
        cmd->add_option("--name", name);
        cmd->add_option("--cwd", cwd);
        cmd->add_option("--command", launch);
        cmd->add_flag("--no-select", no_select);
        if (!companion) {
            cmd->add_option("--workspace", workspace);
            cmd->add_option("--parent", parent);
        }
        cmd->callback([&, companion] { command = companion ? "session.companion.new" : "session.new"; });
    };
    add_new(session->add_subcommand("new"), false);
    auto* companion = session->add_subcommand("companion")->require_subcommand(1);
    add_new(companion->add_subcommand("new"), true);
    for (const auto* verb : {"select", "close", "rename"}) {
        auto* cmd = session->add_subcommand(verb);
        common(cmd, true);
        if (std::string_view(verb) == "rename") {
            cmd->add_option("name", name)->required();
            cmd->add_option("--source", meta_source)->check(CLI::IsMember({"user", "gui", "agent", "hook"}));
            auto* lock_opt = cmd->add_flag("--lock", lock_flag);
            cmd->add_flag("--unlock", unlock_flag)->excludes(lock_opt);
            cmd->add_flag("--force", force);
        }
        if (std::string_view(verb) == "close") {
            cmd->add_flag("--guard-unread", guard_unread);
            cmd->add_flag("--no-guard-unread", no_guard_unread);
            cmd->add_flag("--force", force);
        }
        cmd->callback([&, verb] { command = "session." + std::string(verb); });
    }
    auto* agent_cmd = session->add_subcommand("agent", "Set or clear per-pane agent metadata");
    common(agent_cmd, true);
    auto* agent_pane = agent_cmd->add_option("--pane", pane);
    agent_cmd->add_option("--pane-id", pane_id)->excludes(agent_pane);
    agent_cmd->add_option("--harness", agent_harness);
    agent_cmd->add_option("--model", agent_model);
    agent_cmd->add_option("--effort", agent_effort);
    agent_cmd->add_option("--role", agent_role);
    agent_cmd->add_option("--source", meta_source)->check(CLI::IsMember({"hook", "user", "mcp"}));
    agent_cmd->add_flag("--pin", pin_flag);
    agent_cmd->add_flag("--clear", clear_flag);
    agent_cmd->add_flag("--force", force);
    agent_cmd->callback([&] { command = "session.agent"; });
    auto* split = session->add_subcommand("split");
    common(split, true);
    split->add_option("mode", mode)->check(CLI::IsMember({"on", "off", "toggle", "close"}));
    split->add_option("--axis", axis)->check(CLI::IsMember({"vertical", "horizontal"}));
    split->callback([&] { command = mode == "close" ? "session.split.close" : "session.split"; });
    auto* scratch = session->add_subcommand("scratch");
    common(scratch, true);
    scratch->add_option("mode", mode)->check(CLI::IsMember({"on", "off", "show", "hide", "toggle"}));
    scratch->add_option("--command", launch);
    scratch->callback([&] { command = "session.scratch"; });
    auto* focus = session->add_subcommand("focus");
    common(focus, true);
    focus->add_option("pane", pane);
    focus->callback([&] { command = "session.focus"; if (pane.empty()) pane = "other"; });
    auto* resize = session->add_subcommand("resize");
    common(resize, true);
    resize->add_option("--split-ratio", ratio)->required()->check(CLI::Range(0., 1.));
    resize->callback([&] { command = "session.resize"; });
    auto overlay_options = [&](CLI::App* cmd, bool shortcut) {
        common(cmd, true);
        cmd->add_option("command", launch);
        cmd->add_option("--cwd", cwd);
        cmd->add_option("--text", text_file, "Text file to display");
        cmd->add_option("--markdown", markdown_file, "Markdown file to display");
        cmd->add_option("--image", image_file);
        cmd->add_option("--html", html);
        cmd->add_option("--url", url);
        cmd->add_flag("--follow", follow);
        cmd->add_option("--tail", tail)->check(CLI::PositiveNumber);
        cmd->add_option("--pane", pane);
        cmd->add_option("--size-percent", percent)->check(CLI::Range(1, 100));
        cmd->add_flag("--block", block);
        cmd->callback([&, shortcut] { command = "session.overlay.open"; if (shortcut && !launch.empty()) block = true; });
    };
    auto* overlay = session->add_subcommand("overlay")->require_subcommand(1);
    overlay_options(overlay->add_subcommand("open"), false);
    auto* close_overlay = overlay->add_subcommand("close");
    common(close_overlay, true);
    close_overlay->add_option("--pane", pane);
    close_overlay->callback([&] { command = "session.overlay.close"; });
    overlay_options(app.add_subcommand("overlay"), true);
    auto* ws = app.add_subcommand("workspace")->require_subcommand(1);
    auto* wsnew = ws->add_subcommand("new");
    common(wsnew);
    wsnew->add_option("name", name)->required();
    wsnew->callback([&] { command = "workspace.new"; });
    auto* win = app.add_subcommand("window")->require_subcommand(1);
    auto* winnew = win->add_subcommand("new");
    common(winnew);
    winnew->add_option("--name", name);
    winnew->callback([&] { command = "window.new"; });
    auto* quick = app.add_subcommand("quick");
    common(quick);
    quick->add_option("mode", mode)->check(CLI::IsMember({"on", "off", "show", "hide", "toggle"}));
    quick->callback([&] { if (command.empty()) command = "quick"; });
    auto* quick_type = quick->add_subcommand("type");
    common(quick_type);
    quick_type->add_option("text", text)->required();
    quick_type->callback([&] { command = "quick.type"; });
    auto* quick_text = quick->add_subcommand("text");
    common(quick_text);
    quick_text->add_flag("--all", all);
    quick_text->callback([&] { command = "quick.text"; });
    auto* quick_close = quick->add_subcommand("close");
    common(quick_close);
    quick_close->callback([&] { command = "quick.close"; });
    auto* quick_promote = quick->add_subcommand("promote");
    common(quick_promote);
    quick_promote->add_option("--name", name);
    quick_promote->add_option("--workspace", workspace);
    quick_promote->add_flag("--no-select", no_select);
    quick_promote->callback([&] { command = "quick.promote"; });
    auto modal_options = [&](CLI::App* cmd, bool pick) {
        common(cmd);
        cmd->add_flag("--no-block", no_block);
        if (pick) {
            cmd->add_option("--prompt", prompt);
            cmd->add_option("--query", query);
            cmd->add_flag("--allow-custom", allow_custom);
        } else {
            cmd->add_option("title", title);
            cmd->add_option("--message", message);
            cmd->add_option("--button", buttons);
            cmd->add_option("--input", input)->check(CLI::IsMember({"line", "multiline"}));
            cmd->add_option("--value", value);
            cmd->add_option("--placeholder", placeholder);
        }
        cmd->callback([&, pick] { if (command.empty()) command = pick ? "pick.open" : "ask.open"; });
    };
    for (bool pick : {true, false}) {
        auto* modal = app.add_subcommand(pick ? "pick" : "ask");
        modal_options(modal, pick);
        modal_options(modal->add_subcommand("open"), pick);
        for (const auto* verb : {"result", "cancel"}) {
            auto* cmd = modal->add_subcommand(verb);
            common(cmd);
            cmd->add_option("id", id)->required();
            cmd->callback([&, pick, verb] { command = std::string(pick ? "pick." : "ask.") + verb; });
        }
    }
    auto* daemon = app.add_subcommand("daemon")->require_subcommand(1);
    auto* stop = daemon->add_subcommand("stop");
    common(stop);
    stop->callback([&] { command = "shellstead.shutdown"; });
    app.require_subcommand(1);
    try { app.parse(argc, argv); } catch (const CLI::ParseError& error) { return app.exit(error); }
    try {
        shellstead::Json args = shellstead::Json::object();
        if (!window.empty()) args["window"] = window;
        if (!name.empty()) args["name"] = name;
        if (!cwd.empty()) args["cwd"] = caller_cwd(cwd);
        if (!launch.empty()) args["command"] = launch;
        if (!workspace.empty()) args["workspace"] = workspace;
        if (!pane.empty()) args["pane"] = pane;
        if (no_select) args["noSelect"] = true;
        if (command == "session.close") {
            if (guard_unread && !no_guard_unread) args["guardUnread"] = true;
            if (force) args["force"] = true;
        }
        if (command == "session.rename") {
            if (!meta_source.empty()) args["source"] = meta_source;
            if (lock_flag) args["lock"] = true;
            else if (unlock_flag) args["lock"] = false;
            if (force) args["force"] = true;
        }
        if (command == "session.agent") {
            if (!pane_id.empty()) args["paneID"] = pane_id;
            if (!agent_harness.empty()) args["harness"] = agent_harness;
            if (!agent_model.empty()) args["model"] = agent_model;
            if (!agent_effort.empty()) args["effort"] = agent_effort;
            if (!agent_role.empty()) args["role"] = agent_role;
            if (!meta_source.empty()) args["source"] = meta_source;
            if (pin_flag) args["pin"] = true;
            if (clear_flag) args["clear"] = true;
            if (force) args["force"] = true;
        }
        if (!parent.empty()) { command = "session.companion.new"; target = parent; }
        if (command == "session.split" || command == "session.scratch" || command == "quick") args["mode"] = mode;
        if (!axis.empty()) args["axis"] = axis;
        if (command == "session.resize") args["splitRatio"] = ratio;
        if (command == "session.overlay.open") {
            if (percent != 100) args["sizePercent"] = percent;
            if (!text_file.empty() && !markdown_file.empty()) throw std::runtime_error("choose --text or --markdown");
            if (!text_file.empty() || !markdown_file.empty()) {
                args["file"] = text_file.empty() ? markdown_file : text_file;
                args["format"] = text_file.empty() ? "markdown" : "text";
            }
            if (!image_file.empty()) args["image"] = image_file;
            if (!html.empty()) args["html"] = html;
            if (!url.empty()) args["url"] = url;
            if (tail) args["tail"] = tail;
            if (follow) args["follow"] = true;
        }
        if (command == "quick.type") args["text"] = text;
        if (command == "quick.text" && all) args["all"] = true;
        if (command == "quick.promote") {
            if (!name.empty()) args["name"] = name;
            if (!workspace.empty()) args["workspace"] = workspace;
            if (no_select) args["noSelect"] = true;
        }
        if (command == "pick.open") {
            const std::string data = shellstead::read_bounded_stream(std::cin, shellstead::request_limit);
            const auto first = data.find_first_not_of(" \t\n\r");
            if (first != std::string::npos && data[first] == '[') {
                args["items"] = shellstead::parse_json_bounded(data);
            } else {
                args["items"] = shellstead::Json::array();
                for (const auto raw_line : std::views::split(std::string_view(data), '\n')) {
                    std::string_view line_view(raw_line);
                    if (!line_view.empty() && line_view.back() == '\r') line_view.remove_suffix(1);
                    if (line_view.find_first_not_of(" \t") != std::string_view::npos) {
                        args["items"].push_back({{"id", line_view}, {"label", line_view}});
                    }
                }
            }
            if (!prompt.empty()) args["prompt"] = prompt;
            if (!query.empty()) args["query"] = query;
            if (allow_custom) args["allowCustom"] = true;
        }
        if (command == "ask.open") {
            if (title.empty()) throw std::runtime_error("ask requires a title");
            args["title"] = title;
            if (!message.empty()) args["message"] = message;
            if (!input.empty()) { args["input"] = input; args["value"] = value; args["placeholder"] = placeholder; }
            if (!buttons.empty()) {
                args["buttons"] = shellstead::Json::array();
                for (const auto& button : buttons) {
                    const auto eq = button.find('=');
                    args["buttons"].push_back({{"id", button.substr(0, eq)},
                        {"label", eq == std::string::npos ? button : button.substr(eq + 1)}});
                }
            }
        }
        if (socket.empty()) socket = shellstead::default_client_endpoint();
        if (token_file.empty() && socket.starts_with("tcp://")) token_file = shellstead::default_token_path();
        const std::string token = token_file.empty() ? std::string{} : shellstead::read_token(token_file);
        auto send = [&](shellstead::Json request, int timeout = 5) {
            if (!token.empty()) request["token"] = token;
            return shellstead::parse_json_bounded(shellstead::rpc(socket, request, timeout));
        };
        shellstead::Json request = {{"cmd", command}};
        if (command.starts_with("session.")) request["target"] = target;
        if (!id.empty()) request["target"] = id;
        if (!args.empty()) request["args"] = std::move(args);
        const bool blocking = (command == "pick.open" || command == "ask.open" ||
            (command == "session.overlay.open" && block)) && !no_block;
        const bool fenced = command == "session.close" || command == "session.close.batch" ||
            command == "workspace.close" || command == "window.close";
        if (blocking) request["args"]["block"] = true;
        const auto response = send(std::move(request), blocking ? 0 : (fenced ? 15 : 5));
        if (json) {
            std::cout << response.dump() << '\n';
        } else if (!response.value("ok", false)) {
            std::cerr << "error: " << response.value("error", "unknown error") << '\n';
        } else {
            const auto& result = shellstead::detail::object_or_empty(response, "result");
            if (result.contains("text")) std::cout << result.at("text").get_ref<const std::string&>() << '\n';
            else if (result.contains("pick")) {
                const auto& picked = result.at("pick");
                if (picked.contains("id")) std::cout << picked.at("id").get_ref<const std::string&>() << '\n';
                else if (picked.contains("query")) std::cout << picked.at("query").get_ref<const std::string&>() << '\n';
            } else if (result.contains("ask")) {
                const auto& answer = result.at("ask");
                if (answer.contains("id")) std::cout << answer.at("id").get_ref<const std::string&>() << '\n';
            } else if (result.contains("id") && (command.ends_with(".new") || no_block)) {
                std::cout << result.at("id").get_ref<const std::string&>() << '\n';
            } else if (!result.contains("overlay")) {
                std::cout << "ok\n";
            }
        }
        if (!response.value("ok", false)) return 1;
        const auto& result = shellstead::detail::object_or_empty(response, "result");
        for (const auto* kind : {"pick", "ask", "overlay"}) {
            if (result.contains(kind)) {
                const auto outcome = result.at(kind).value("result", std::string{});
                if (outcome == "cancelled" || outcome == "escaped") return 130;
                if (std::string_view(kind) == "overlay") return result.at(kind).value("exitCode", 0);
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "shellsteadctl: " << error.what() << '\n';
        return 1;
    }
}
