#include "shellstead/mcp_server.hpp"
#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include <iostream>
#include <map>
#include <thread>
#include <atomic>

namespace shellstead {
namespace {
constexpr auto version_key = "io.modelcontextprotocol/protocolVersion";
const Json versions = Json::array({"2026-07-28", "2025-11-25"});
bool internal(const std::string& cmd) {
    return cmd.starts_with("shellstead.") && cmd != "shellstead.shutdown" && cmd != "shellstead.wait" &&
        cmd != "shellstead.cancel" && cmd != "shellstead.overlay.result";
}
std::string family(const std::string& cmd, const Json& spec) {
    if (!spec.at("mutates").get<bool>() && cmd != "session.wait" && cmd != "shellstead.wait" && !cmd.ends_with(".result") && !cmd.starts_with("msg.")) return "shellstead_inspect";
    if (cmd.starts_with("font.") || cmd.starts_with("theme.") || cmd.starts_with("config.") || cmd.starts_with("keymap.") || cmd.starts_with("dashboard.")) return "shellstead_settings";
    if (cmd.starts_with("recent.") || cmd.starts_with("restore.")) return "shellstead_restore";
    if (cmd.starts_with("session.overlay.")) return "shellstead_overlay";
    if (cmd.starts_with("ask.") || cmd.starts_with("pick.")) return "shellstead_dialog";
    if (cmd.starts_with("shellstead.")) return "shellstead_daemon";
    if (cmd == "session.status" || cmd.starts_with("session.hud.")) return "shellstead_status";
    if (cmd.starts_with("msg.")) return "shellstead_message";
    if (cmd == "session.type" || cmd.starts_with("quick.")) return "shellstead_input";
    if (cmd == "session.split" || cmd == "session.split.close" || cmd == "session.scratch" || cmd == "session.focus" || cmd == "session.resize") return "shellstead_surface";
    return "shellstead_" + cmd.substr(0, cmd.find('.'));
}
Json make_tools() {
    std::map<std::string, Json> groups;
    for (auto it = command_registry().at("commands").begin(); it != command_registry().at("commands").end(); ++it) {
        if (internal(it.key())) continue;
        auto name = family(it.key(), it.value());
        if (!groups.contains(name)) groups[name] = {{"name", name}, {"description", "Shellstead " + name.substr(10) + " commands. Select operation; pass its command arguments as fields."},
            {"inputSchema", {{"type", "object"}, {"oneOf", Json::array()}}},
            {"annotations", {{"readOnlyHint", true}, {"destructiveHint", false}, {"openWorldHint", false}}}};
        auto schema = command_input_schema(it.value());
        schema["properties"]["operation"] = {{"type", "string"}, {"const", it.key()}, {"description", it.value().at("description")}};
        schema["required"].push_back("operation");
        groups[name]["inputSchema"]["oneOf"].push_back(schema);
        if (it.value().at("mutates").get<bool>()) groups[name]["annotations"]["readOnlyHint"] = false;
        if (it.value().value("destructive", false)) groups[name]["annotations"]["destructiveHint"] = true;
    }
    Json tools = Json::array(); for (auto& [name, tool] : groups) tools.push_back(std::move(tool));
    tools.push_back({{"name", "raw_rpc"}, {"description", "Send a validated Shellstead wire command, including internal presentation commands."},
        {"inputSchema", {{"type", "object"}, {"properties", {{"cmd", {{"type", "string"}}}, {"target", {{"type", "string"}}}, {"args", {{"type", "object"}}}}}, {"required", {"cmd"}}, {"additionalProperties", false}}},
        {"annotations", {{"readOnlyHint", false}, {"destructiveHint", true}, {"openWorldHint", false}}}});
    tools.push_back({{"name", "send_and_read"}, {"description", "Send text to a pane and read output after a requested session status or changing output settles. Settling does not prove command completion."},
        {"inputSchema", {{"type", "object"}, {"properties", {
            {"text", {{"type", "string"}}}, {"target", {{"type", "string"}}},
            {"pane", {{"type", "string"}, {"enum", {"left", "right", "scratch"}}}}, {"paneID", {{"type", "string"}}},
            {"submit", {{"type", "boolean"}, {"default", true}}}, {"lines", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2147483647}}},
            {"status", {{"type", "string"}, {"enum", {"idle", "active", "blocked", "completed"}}}},
            {"timeoutMs", {{"type", "integer"}, {"minimum", 1}, {"maximum", 86400000}, {"default", 30000}}},
            {"settleMs", {{"type", "integer"}, {"minimum", 1}, {"maximum", 60000}, {"default", 300}}}}},
            {"required", {"text"}}, {"additionalProperties", false}}},
        {"annotations", {{"readOnlyHint", false}, {"destructiveHint", false}, {"openWorldHint", false}}}});
    return tools;
}
Json tool_result(Json response) {
    return {{"content", Json::array({{{"type", "text"}, {"text", response.dump(2, ' ', false, Json::error_handler_t::replace)}}})},
        {"structuredContent", response}, {"isError", !response.value("ok", false)}};
}
bool read_bounded_line(std::istream& in, std::string& line, std::size_t limit) {
    line.clear();
    char ch = '\0';
    bool read_any = false;
    bool overflow = false;
    while (in.get(ch)) {
        read_any = true;
        if (ch == '\n') break;
        if (line.size() <= limit) line.push_back(ch);
        else overflow = true;
    }
    if (overflow && line.size() <= limit) line.resize(limit + 1, ' ');
    return read_any;
}
}
int run_mcp_server(const McpOptions& options) {
    const auto mcp_tools = make_tools();
    const auto endpoint = options.socket.empty() ? default_socket() : options.socket;
    auto token_path = options.token_file;
    if (token_path.empty() && endpoint.starts_with("tcp://")) token_path = environment_value("SHELLSTEAD_TOKEN_FILE");
    std::mutex output_mutex, calls_mutex;
    struct Call { std::stop_source stop; std::atomic<bool> done{false}; std::jthread worker; };
    std::map<std::string, std::shared_ptr<Call>> calls;
    auto emit = [&](Json response) {
        std::scoped_lock lock(output_mutex);
        if (!std::cout.good()) return;
        std::cout << response.dump(-1, ' ', false, Json::error_handler_t::replace) << '\n' << std::flush;
    };
    auto error = [&](const Json& id, int code, const std::string& message, Json data = nullptr) {
        Json detail = {{"code", code}, {"message", message}}; if (!data.is_null()) detail["data"] = std::move(data);
        emit({{"jsonrpc", "2.0"}, {"id", id}, {"error", detail}});
    };
    auto send = [&](Json wire, std::stop_token cancel = {}) -> Json {
        auto valid = validate_request(wire);
        if (!valid.ok) { auto response = failure(valid.error); response["code"] = valid.code; return response; }
        try {
            if (cancel.stop_requested()) return failure("request cancelled");
            if (!token_path.empty()) wire["token"] = read_token(token_path);
            const auto args = wire.value("args", Json::object());
            const bool blocking = args.value("block", false) || wire.at("cmd") == "session.wait" || wire.at("cmd") == "shellstead.wait";
            return parse_json_bounded(rpc(endpoint, wire, blocking ? 0 : 10, cancel));
        } catch (const std::exception& e) { return failure(e.what()); }
    };
    auto invoke = [&](const std::string& name, Json args, std::stop_token cancel) -> Json {
        if (name == "raw_rpc") return send(args, cancel);
        if (name != "send_and_read") {
            auto cmd = args.at("operation").get<std::string>(); args.erase("operation");
            Json wire = {{"cmd", cmd}};
            if (args.contains("target")) { wire["target"] = args.at("target"); args.erase("target"); }
            if (!args.empty()) wire["args"] = args;
            return send(wire, cancel);
        }
        const auto target = args.value("target", "active");
        Json read_args = Json::object();
        for (const auto* key : {"pane", "paneID", "lines"}) if (args.contains(key)) read_args[key] = args.at(key);
        auto before = send({{"cmd", "session.text"}, {"target", target}, {"args", read_args}}, cancel);
        if (!before.value("ok", false)) return before;
        // Pin active to the resolved ID so a concurrent UI selection cannot redirect the input.
        const auto pinned = before.at("result").at("id");
        read_args.erase("pane"); read_args["paneID"] = before.at("result").at("paneID");
        Json type_args = read_args; type_args.erase("lines");
        auto text = args.at("text").get<std::string>(); if (args.value("submit", true)) text += '\r'; type_args["text"] = text;
        if (args.contains("status") && args.at("status") != "idle")
            send({{"cmd", "session.status"}, {"target", pinned}, {"args", {{"paneID", read_args.at("paneID")}, {"status", "idle"}}}}, cancel);
        auto written = send({{"cmd", "session.type"}, {"target", pinned}, {"args", type_args}}, cancel);
        if (!written.value("ok", false)) return written;
        if (args.contains("status")) {
            auto waited = send({{"cmd", "session.wait"}, {"target", pinned},
                {"args", {{"paneID", read_args.at("paneID")}, {"status", args.at("status")}, {"timeoutMs", args.value("timeoutMs", 30000)}}}}, cancel);
            if (!waited.value("ok", false)) return waited;
            return send({{"cmd", "session.text"}, {"target", pinned}, {"args", read_args}}, cancel);
        }
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::milliseconds(args.value("timeoutMs", 30000));
        auto changed = Clock::now(); auto previous = before.at("result").at("text"); bool seen_change = false;
        while (Clock::now() < deadline && !cancel.stop_requested()) {
            auto current = send({{"cmd", "session.text"}, {"target", pinned}, {"args", read_args}}, cancel);
            if (!current.value("ok", false)) return current;
            auto output = current.at("result").at("text");
            if (output != previous) { previous = output; changed = Clock::now(); seen_change = true; }
            if (seen_change && Clock::now() - changed >= std::chrono::milliseconds(args.value("settleMs", 300))) {
                current["result"]["settled"] = true; return current;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        return failure(cancel.stop_requested() ? "request cancelled" : "output did not settle before timeout");
    };
    bool initialized = false, ready = false;
    std::string line;
    while (read_bounded_line(std::cin, line, request_limit)) {
        { std::scoped_lock lock(calls_mutex);
          for (auto it = calls.begin(); it != calls.end();) {
              if (it->second->done) {
                  if (it->second->worker.joinable()) it->second->worker.join();
                  it = calls.erase(it);
              } else {
                  ++it;
              }
          } }
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        if (line.size() > request_limit) { error(nullptr, -32600, "Request too large"); continue; }
        Json req;
        try { req = parse_json_bounded(line); } catch (...) { error(nullptr, -32700, "Parse error"); continue; }
        if (!req.is_object() || req.value("jsonrpc", Json()) != "2.0" || !req.contains("method") || !req["method"].is_string() ||
            (req.contains("id") && !req["id"].is_string() && !req["id"].is_number_integer())) {
            error(nullptr, -32600, "Invalid Request"); continue;
        }
        const bool has_id = req.contains("id"); const auto id = req.value("id", Json());
        const auto method = req.at("method").get<std::string>();
        try {
            const auto params = req.value("params", Json::object());
            if (!params.is_object()) { if (has_id) error(id, -32602, "params must be an object"); continue; }
            if (!has_id) {
                if (method == "notifications/initialized" && initialized) ready = true;
                if (method == "notifications/cancelled" && params.contains("requestId")) {
                    std::scoped_lock lock(calls_mutex); auto found = calls.find(params["requestId"].dump());
                    if (found != calls.end()) found->second->stop.request_stop();
                }
                continue; // Notifications never trigger a reply or a tool execution.
            }
            const auto meta = params.value("_meta", Json::object());
            if (!meta.is_object()) { error(id, -32602, "_meta must be an object"); continue; }
            if (!meta.contains(version_key) && (meta.contains("io.modelcontextprotocol/clientCapabilities") || meta.contains("io.modelcontextprotocol/clientInfo"))) {
                error(id, -32602, "Per-request protocolVersion metadata is required"); continue;
            }
            const auto declared = meta.value(version_key, std::string{});
            const bool modern = !declared.empty();
            if (modern && declared != "2026-07-28") {
                error(id, -32022, "Unsupported protocol version", {{"supported", versions}, {"requested", declared}}); continue;
            }
            if (modern && (!meta.contains("io.modelcontextprotocol/clientCapabilities") || !meta.at("io.modelcontextprotocol/clientCapabilities").is_object())) {
                error(id, -32602, "Per-request clientCapabilities metadata is required"); continue;
            }
            auto result = [&](Json value) { if (modern) value["resultType"] = "complete"; emit({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}}); };
            if (method == "initialize") {
                if (modern) { error(id, -32601, "initialize is only supported for 2025-11-25"); continue; }
                if (!params.contains("protocolVersion") || !params.at("protocolVersion").is_string() ||
                    !params.contains("capabilities") || !params.at("capabilities").is_object() || !params.contains("clientInfo") || !params.at("clientInfo").is_object()) {
                    error(id, -32602, "initialize requires protocolVersion, capabilities and clientInfo"); continue;
                }
                initialized = true; ready = false;
                result({{"protocolVersion", "2025-11-25"}, {"capabilities", {{"tools", {{"listChanged", false}}}}}, {"serverInfo", {{"name", "shellstead"}, {"version", SHELLSTEAD_VERSION}}}});
            } else if (method == "server/discover") {
                if (!modern) { error(id, -32602, "server/discover requires per-request protocol metadata"); continue; }
                result({{"supportedVersions", versions}, {"capabilities", {{"tools", {{"listChanged", false}}}}},
                    {"_meta", {{"io.modelcontextprotocol/serverInfo", {{"name", "shellstead"}, {"version", SHELLSTEAD_VERSION}}}}}, {"ttlMs", 0}, {"cacheScope", "private"}});
            } else if (method == "ping") { result(Json::object());
            } else if (!modern && !ready) { error(id, -32600, "initialize and notifications/initialized are required");
            } else if (method == "tools/list") {
                if (params.contains("cursor")) { error(id, -32602, "Invalid cursor"); continue; }
                Json listing = {{"tools", mcp_tools}};
                if (modern) { listing["ttlMs"] = 0; listing["cacheScope"] = "private"; }
                result(std::move(listing));
            } else if (method == "tools/call") {
                if (!params.contains("name") || !params.at("name").is_string()) { error(id, -32602, "name must be a string"); continue; }
                const auto name = params.at("name").get<std::string>();
                auto tool = std::find_if(mcp_tools.begin(), mcp_tools.end(), [&](const auto& item) { return item.at("name") == name; });
                if (tool == mcp_tools.end()) { error(id, -32602, "Unknown tool: " + name); continue; }
                auto args = params.value("arguments", Json::object());
                if (!schema_matches(args, tool->at("inputSchema"))) { error(id, -32602, "Invalid tool arguments: " + name); continue; }
                std::scoped_lock lock(calls_mutex);
                const auto call_key = id.dump();
                if (calls.contains(call_key)) { error(id, -32600, "Duplicate in-flight request ID"); continue; }
                if (calls.size() >= 16) { error(id, -32000, "Too many in-flight requests"); continue; }
                auto call = std::make_shared<Call>();
                calls.emplace(call_key, call);
                try {
                    call->worker = std::jthread([&, call, name, args, id, modern] {
                        struct DoneGuard {
                            std::shared_ptr<Call> owner;
                            explicit DoneGuard(std::shared_ptr<Call> value) noexcept : owner(std::move(value)) {}
                            ~DoneGuard() { owner->done = true; }
                            DoneGuard(const DoneGuard&) = delete;
                            DoneGuard& operator=(const DoneGuard&) = delete;
                            DoneGuard(DoneGuard&&) = delete;
                            DoneGuard& operator=(DoneGuard&&) = delete;
                        } done_guard{call};
                        try {
                            Json value = tool_result(invoke(name, args, call->stop.get_token()));
                            if (modern) value["resultType"] = "complete";
                            if (!call->stop.stop_requested()) emit({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}});
                        } catch (const std::exception& e) {
                            try {
                                Json value = tool_result(failure(e.what()));
                                if (modern) value["resultType"] = "complete";
                                if (!call->stop.stop_requested()) emit({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}});
                            } catch (...) {}
                        } catch (...) {
                            try {
                                Json value = tool_result(failure("unknown tool execution error"));
                                if (modern) value["resultType"] = "complete";
                                if (!call->stop.stop_requested()) emit({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}});
                            } catch (...) {}
                        }
                    });
                } catch (...) {
                    calls.erase(call_key);
                    throw;
                }
            } else error(id, -32601, "Method not found: " + method);
        } catch (const std::exception&) { if (has_id) error(id, -32602, "Invalid params"); }
    }
    for (auto& [id, call] : calls) call->stop.request_stop();
    for (auto& [id, call] : calls) if (call->worker.joinable()) call->worker.join();
    return 0;
}
}
