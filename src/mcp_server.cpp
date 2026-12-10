#include "shellstead/mcp_server.hpp"
#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include "shellstead/raii.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <map>
#include <ranges>
#include <thread>
#include <vector>

namespace shellstead {
namespace {
constexpr auto version_key = "io.modelcontextprotocol/protocolVersion";
const Json versions = Json::array({"2026-07-28", "2025-11-25"});

bool internal(std::string_view cmd) {
    return cmd.starts_with("shellstead.") && cmd != "shellstead.shutdown" && cmd != "shellstead.wait" &&
        cmd != "shellstead.cancel" && cmd != "shellstead.overlay.result";
}

std::string family(std::string_view cmd, const Json& spec) {
    if (!spec.at("mutates").get<bool>() && cmd != "session.wait" && cmd != "shellstead.wait" &&
        !cmd.ends_with(".result") && !cmd.starts_with("msg.")) {
        return "shellstead_inspect";
    }
    if (cmd.starts_with("font.") || cmd.starts_with("theme.") || cmd.starts_with("config.") ||
        cmd.starts_with("keymap.") || cmd.starts_with("dashboard.")) {
        return "shellstead_settings";
    }
    if (cmd.starts_with("recent.") || cmd.starts_with("restore.")) return "shellstead_restore";
    if (cmd.starts_with("session.overlay.")) return "shellstead_overlay";
    if (cmd.starts_with("ask.") || cmd.starts_with("pick.")) return "shellstead_dialog";
    if (cmd.starts_with("shellstead.")) return "shellstead_daemon";
    if (cmd == "session.status" || cmd.starts_with("session.hud.")) return "shellstead_status";
    if (cmd.starts_with("msg.")) return "shellstead_message";
    if (cmd == "session.type" || cmd.starts_with("quick.")) return "shellstead_input";
    if (cmd == "session.split" || cmd == "session.split.close" || cmd == "session.scratch" ||
        cmd == "session.focus" || cmd == "session.resize") {
        return "shellstead_surface";
    }
    return "shellstead_" + std::string(cmd.substr(0, cmd.find('.')));
}

std::string compact_family(std::string_view cmd) {
    if (cmd == "version" || cmd == "tree" || cmd == "session.list" || cmd == "session.text" || cmd == "events.read") {
        return "shellstead_inspect";
    }
    if (cmd == "session.new" || cmd == "session.companion.new" || cmd == "session.close" ||
        cmd == "session.wait" || cmd == "session.status") {
        return "shellstead_session";
    }
    if (cmd.starts_with("msg.")) return "shellstead_message";
    return {};
}

Json make_tools(std::string_view profile) {
    const bool compact = profile == "compact";
    std::map<std::string, Json> groups;
    for (auto it = command_registry().at("commands").begin(); it != command_registry().at("commands").end(); ++it) {
        if (internal(it.key())) continue;
        auto name = compact ? compact_family(it.key()) : family(it.key(), it.value());
        if (name.empty()) continue;
        if (!groups.contains(name)) {
            groups[name] = {{"name", name},
                {"description", compact
                    ? ("Shellstead " + name.substr(10) + " ops (pass operation).")
                    : ("Shellstead " + name.substr(10) + " commands. Select operation; pass its command arguments as fields.")},
                {"inputSchema", {{"type", "object"}, {"oneOf", Json::array()}}},
                {"annotations", {{"readOnlyHint", true}, {"destructiveHint", false}, {"openWorldHint", false}}}};
        }
        auto schema = command_input_schema(it.value());
        if (compact && schema.contains("properties") && schema["properties"].is_object()) {
            for (auto prop = schema["properties"].begin(); prop != schema["properties"].end(); ++prop) {
                if (prop.value().is_object()) prop.value().erase("description");
            }
        }
        Json op_schema = {{"type", "string"}, {"const", it.key()}};
        if (!compact) op_schema["description"] = it.value().at("description");
        schema["properties"]["operation"] = std::move(op_schema);
        schema["required"].push_back("operation");
        groups[name]["inputSchema"]["oneOf"].push_back(std::move(schema));
        if (it.value().at("mutates").get<bool>()) groups[name]["annotations"]["readOnlyHint"] = false;
        if (it.value().value("destructive", false)) groups[name]["annotations"]["destructiveHint"] = true;
    }
    Json tools = Json::array();
    for (auto& [name, tool] : groups) tools.push_back(std::move(tool));
    tools.push_back({{"name", "raw_rpc"},
        {"description", compact ? "Run any validated Shellstead command." : "Send a validated non-internal Shellstead wire command."},
        {"inputSchema", {{"type", "object"}, {"properties", {{"cmd", {{"type", "string"}}}, {"target", {{"type", "string"}}}, {"args", {{"type", "object"}}}}}, {"required", {"cmd"}}, {"additionalProperties", false}}},
        {"annotations", {{"readOnlyHint", false}, {"destructiveHint", true}, {"openWorldHint", false}}}});
    tools.push_back({{"name", "send_and_read"},
        {"description", compact
            ? "Send text to pane and wait for status or settled output."
            : "Send text to a pane and read output after a requested session status or changing output settles. Settling does not prove command completion."},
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

std::size_t estimate_json_bytes(const Json& root, std::size_t cap) {
    std::vector<const Json*> stack{&root};
    std::size_t total = 0;
    std::size_t visited = 0;
    while (!stack.empty() && total < cap) {
        if (++visited > 1'000'000UZ) return cap;
        const Json* node = stack.back();
        stack.pop_back();
        if (node->is_string()) {
            total += node->get_ref<const std::string&>().size() + 2;
        } else if (node->is_array()) {
            total += 2 + node->size();
            for (const auto& item : *node) stack.push_back(&item);
        } else if (node->is_object()) {
            total += 2 + node->size();
            for (auto it = node->begin(); it != node->end(); ++it) {
                total += it.key().size() + 4;
                if (total >= cap) return cap;
                stack.push_back(&it.value());
            }
        } else {
            total += 24;
        }
    }
    return std::min(total, cap);
}

std::string compact_result_text(const Json& response, bool is_error) {
    if (is_error) {
        return "error: " + response.value("error", std::string("failed"));
    }
    const auto res_it = response.find("result");
    if (res_it == response.end() || !res_it->is_object()) return "ok";
    const auto& res = *res_it;
    if (res.value("unchanged", false)) return "ok: unchanged";
    if (res.contains("messages") && res.at("messages").is_array()) {
        return "ok: " + std::to_string(res.at("messages").size()) + " message(s)";
    }
    if (res.contains("text") && res.at("text").is_string()) {
        return "ok: " + std::to_string(res.at("text").get_ref<const std::string&>().size()) + " bytes";
    }
    if (res.contains("id") && res.at("id").is_string()) {
        return "ok: " + res.at("id").get_ref<const std::string&>();
    }
    return "ok";
}

Json tool_result(Json response, bool compact_text, std::atomic<std::size_t>& inflight_bytes, std::size_t& reserved_cost) {
    reserved_cost = 0;
    const bool is_error = !response.value("ok", false);
    constexpr std::size_t max_inflight_bytes = 128UZ * 1024UZ * 1024UZ;
    const std::size_t rep_multiplier = compact_text ? 2UZ : 3UZ; // Account for text (when duplicated), structuredContent, and wire dump.
    const std::size_t max_single_bytes = max_inflight_bytes / rep_multiplier;
    auto budget_error = [&]() -> Json {
        Json overflow = failure("MCP response memory budget exceeded");
        std::string fallback_text = overflow.dump(-1, ' ', false, Json::error_handler_t::replace);
        return {{"content", Json::array({{{"type", "text"}, {"text", std::move(fallback_text)}}})},
            {"structuredContent", std::move(overflow)}, {"isError", true}};
    };
    auto try_reserve = [&](std::size_t amount) noexcept {
        if (amount == 0) return true;
        std::size_t current = inflight_bytes.load(std::memory_order_relaxed);
        while (amount <= max_inflight_bytes && current <= max_inflight_bytes - amount) {
            if (inflight_bytes.compare_exchange_weak(current, current + amount, std::memory_order_relaxed)) {
                return true;
            }
        }
        return false;
    };
    const std::size_t estimated = estimate_json_bytes(response, max_single_bytes + 1);
    if (estimated > max_single_bytes) return budget_error();
    const std::size_t est_cost = estimated * rep_multiplier;
    if (!try_reserve(est_cost)) return budget_error();
    reserved_cost = est_cost;

    if (compact_text) {
        return {{"content", Json::array({{{"type", "text"}, {"text", compact_result_text(response, is_error)}}})},
            {"structuredContent", std::move(response)}, {"isError", is_error}};
    }

    std::string text = response.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (text.size() > max_single_bytes) {
        inflight_bytes.fetch_sub(reserved_cost, std::memory_order_relaxed);
        reserved_cost = 0;
        return budget_error();
    }
    const std::size_t actual_cost = text.size() * rep_multiplier;
    if (actual_cost > reserved_cost) {
        if (!try_reserve(actual_cost - reserved_cost)) {
            inflight_bytes.fetch_sub(reserved_cost, std::memory_order_relaxed);
            reserved_cost = 0;
            return budget_error();
        }
    } else if (actual_cost < reserved_cost) {
        inflight_bytes.fetch_sub(reserved_cost - actual_cost, std::memory_order_relaxed);
    }
    reserved_cost = actual_cost;
    return {{"content", Json::array({{{"type", "text"}, {"text", std::move(text)}}})},
        {"structuredContent", std::move(response)}, {"isError", is_error}};
}

enum class ReadLineStatus : std::uint8_t { Ok, Eof, Overflow };

ReadLineStatus read_bounded_line(std::istream& in, std::string& line, std::size_t limit) {
    line.clear();
    char ch = '\0';
    bool read_any = false;
    while (in.get(ch)) {
        read_any = true;
        if (ch == '\n') return ReadLineStatus::Ok;
        if (line.size() >= limit) return ReadLineStatus::Overflow;
        line.push_back(ch);
    }
    return read_any ? ReadLineStatus::Ok : ReadLineStatus::Eof;
}
} // namespace

int run_mcp_server(const McpOptions& options) {
    const auto mcp_tools = make_tools(options.profile);
    const auto endpoint = options.socket.empty() ? default_socket() : options.socket;
    auto token_path = options.token_file;
    if (token_path.empty() && endpoint.starts_with("tcp://")) token_path = environment_value("SHELLSTEAD_TOKEN_FILE");
    std::mutex output_mutex;
    std::atomic<std::size_t> inflight_reply_bytes{0};

    auto emit = [&](Json response) {
        std::scoped_lock lock(output_mutex);
        if (!std::cout.good()) return;
        std::cout << response.dump(-1, ' ', false, Json::error_handler_t::replace) << '\n' << std::flush;
    };
    auto error = [&](const Json& id, int code, std::string_view message, Json data = nullptr) {
        Json detail = {{"code", code}, {"message", message}};
        if (!data.is_null()) detail["data"] = std::move(data);
        emit({{"jsonrpc", "2.0"}, {"id", id}, {"error", std::move(detail)}});
    };
    auto send = [&](Json wire, std::stop_token cancel = {}) -> Json {
        const auto valid = validate_request(wire);
        if (!valid) {
            auto response = failure(valid.error().message);
            response["code"] = valid.error().code;
            return response;
        }
        try {
            if (cancel.stop_requested()) return failure("request cancelled");
            if (!token_path.empty()) wire["token"] = read_token(token_path);
            const auto& args = detail::object_or_empty(wire, "args");
            const auto& cmd = wire.at("cmd").get_ref<const std::string&>();
            const bool blocking = args.value("block", false) || cmd == "session.wait" ||
                cmd == "shellstead.wait" || cmd == "msg.wait";
            return parse_json_bounded(rpc(endpoint, wire, blocking ? 0 : 10, cancel));
        } catch (const std::exception& e) {
            return failure(e.what());
        }
    };
    auto invoke = [&](std::string_view name, Json args, std::stop_token cancel) -> Json {
        if (name == "raw_rpc") {
            if (args.contains("cmd") && args.at("cmd").is_string() && internal(args.at("cmd").get_ref<const std::string&>())) {
                return failure("internal GUI presentation commands are not allowed via raw_rpc");
            }
            return send(std::move(args), cancel);
        }
        if (name != "send_and_read") {
            auto cmd = args.at("operation").get<std::string>();
            args.erase("operation");
            Json wire = {{"cmd", std::move(cmd)}};
            if (args.contains("target")) {
                wire["target"] = std::move(args.at("target"));
                args.erase("target");
            }
            if (!args.empty()) wire["args"] = std::move(args);
            return send(std::move(wire), cancel);
        }
        const auto target = args.value("target", std::string("active"));
        Json read_args = Json::object();
        for (const auto* key : {"pane", "paneID", "lines"}) {
            if (args.contains(key)) read_args[key] = args.at(key);
        }
        auto before = send({{"cmd", "session.text"}, {"target", target}, {"args", read_args}}, cancel);
        if (!before.value("ok", false)) return before;
        // Pin active to the resolved ID so a concurrent UI selection cannot redirect the input.
        const auto pinned = before.at("result").at("id");
        read_args.erase("pane");
        read_args["paneID"] = before.at("result").at("paneID");
        Json type_args = read_args;
        type_args.erase("lines");
        auto text = args.at("text").get<std::string>();
        if (args.value("submit", true)) text += '\r';
        type_args["text"] = std::move(text);
        if (args.contains("status") && args.at("status") != "idle") {
            send({{"cmd", "session.status"}, {"target", pinned}, {"args", {{"paneID", read_args.at("paneID")}, {"status", "idle"}}}}, cancel);
        }
        auto written = send({{"cmd", "session.type"}, {"target", pinned}, {"args", std::move(type_args)}}, cancel);
        if (!written.value("ok", false)) return written;
        if (args.contains("status")) {
            auto waited = send({{"cmd", "session.wait"}, {"target", pinned},
                {"args", {{"paneID", read_args.at("paneID")}, {"status", args.at("status")}, {"timeoutMs", args.value("timeoutMs", 30000)}}}}, cancel);
            if (!waited.value("ok", false)) return waited;
            return send({{"cmd", "session.text"}, {"target", pinned}, {"args", std::move(read_args)}}, cancel);
        }
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::milliseconds(args.value("timeoutMs", 30000));
        auto changed = Clock::now();
        auto previous = before.at("result").at("text");
        auto last_revision = before.at("result").value("revision", std::uint64_t{0});
        bool seen_change = false;
        while (Clock::now() < deadline && !cancel.stop_requested()) {
            Json poll_args = read_args;
            if (last_revision > 0) poll_args["afterRevision"] = last_revision;
            auto current = send({{"cmd", "session.text"}, {"target", pinned}, {"args", std::move(poll_args)}}, cancel);
            if (!current.value("ok", false)) return current;
            auto& cur_res = current.at("result");
            if (!cur_res.value("unchanged", false)) {
                last_revision = cur_res.value("revision", last_revision);
                const auto& output = cur_res.at("text");
                if (output != previous) {
                    previous = output;
                    changed = Clock::now();
                    seen_change = true;
                }
            }
            if (seen_change && Clock::now() - changed >= std::chrono::milliseconds(args.value("settleMs", 300))) {
                if (cur_res.value("unchanged", false)) {
                    cur_res["text"] = previous;
                    cur_res["unchanged"] = false;
                }
                cur_res["settled"] = true;
                return current;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        return failure(cancel.stop_requested() ? "request cancelled" : "output did not settle before timeout");
    };

    struct Call {
        std::stop_source stop;
        std::atomic<bool> done{false};
        std::jthread worker;
    };
    struct ActiveCalls {
        std::mutex mutex;
        std::map<std::string, std::unique_ptr<Call>, std::less<>> map;
        ActiveCalls() = default;
        ~ActiveCalls() noexcept {
            std::vector<std::unique_ptr<Call>> remaining;
            {
                std::scoped_lock lock(mutex);
                remaining.reserve(map.size());
                for (auto& [key, call] : map) {
                    call->stop.request_stop();
                    remaining.push_back(std::move(call));
                }
                map.clear();
            }
            remaining.clear(); // jthread destructors join on this thread while emit/send/invoke remain alive.
        }
        ActiveCalls(const ActiveCalls&) = delete;
        ActiveCalls& operator=(const ActiveCalls&) = delete;
        ActiveCalls(ActiveCalls&&) = delete;
        ActiveCalls& operator=(ActiveCalls&&) = delete;
    } active_calls;

    bool initialized = false, ready = false;
    std::string line;
    for (;;) {
        const auto line_status = read_bounded_line(std::cin, line, request_limit);
        if (line_status == ReadLineStatus::Eof) break;
        {
            std::scoped_lock lock(active_calls.mutex);
            std::erase_if(active_calls.map, [](auto& entry) {
                if (!entry.second->done.load()) return false;
                if (entry.second->worker.joinable()) entry.second->worker.join();
                return true;
            });
        }
        if (line_status == ReadLineStatus::Overflow) {
            error(nullptr, -32600, "Request too large");
            break;
        }
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        Json req;
        try { req = parse_json_bounded(line); } catch (...) { error(nullptr, -32700, "Parse error"); continue; }
        if (!req.is_object() || req.value("jsonrpc", Json()) != "2.0" || !req.contains("method") || !req["method"].is_string() ||
            (req.contains("id") && !req["id"].is_string() && !req["id"].is_number_integer())) {
            error(nullptr, -32600, "Invalid Request");
            continue;
        }
        const bool has_id = req.contains("id");
        const auto id = req.value("id", Json());
        const auto& method = req.at("method").get_ref<const std::string&>();
        try {
            const auto params = req.value("params", Json::object());
            if (!params.is_object()) { if (has_id) error(id, -32602, "params must be an object"); continue; }
            if (!has_id) {
                if (method == "notifications/initialized" && initialized) ready = true;
                if (method == "notifications/cancelled" && params.contains("requestId")) {
                    std::scoped_lock lock(active_calls.mutex);
                    if (const auto found = active_calls.map.find(params["requestId"].dump()); found != active_calls.map.end()) {
                        found->second->stop.request_stop();
                    }
                }
                continue; // Notifications never trigger a reply or a tool execution.
            }
            const auto& meta = detail::object_or_empty(params, "_meta");
            if (params.contains("_meta") && !params.at("_meta").is_object()) {
                error(id, -32602, "_meta must be an object");
                continue;
            }
            if (!meta.contains(version_key) &&
                (meta.contains("io.modelcontextprotocol/clientCapabilities") || meta.contains("io.modelcontextprotocol/clientInfo"))) {
                error(id, -32602, "Per-request protocolVersion metadata is required");
                continue;
            }
            const auto declared = meta.value(version_key, std::string{});
            const bool modern = !declared.empty();
            if (modern && declared != "2026-07-28") {
                error(id, -32022, "Unsupported protocol version", {{"supported", versions}, {"requested", declared}});
                continue;
            }
            if (modern && (!meta.contains("io.modelcontextprotocol/clientCapabilities") ||
                           !meta.at("io.modelcontextprotocol/clientCapabilities").is_object())) {
                error(id, -32602, "Per-request clientCapabilities metadata is required");
                continue;
            }
            auto result = [&](Json value) {
                if (modern) value["resultType"] = "complete";
                emit({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}});
            };
            if (method == "initialize") {
                if (modern) { error(id, -32601, "initialize is only supported for 2025-11-25"); continue; }
                if (!params.contains("protocolVersion") || !params.at("protocolVersion").is_string() ||
                    !params.contains("capabilities") || !params.at("capabilities").is_object() ||
                    !params.contains("clientInfo") || !params.at("clientInfo").is_object()) {
                    error(id, -32602, "initialize requires protocolVersion, capabilities and clientInfo");
                    continue;
                }
                initialized = true;
                ready = false;
                result({{"protocolVersion", "2025-11-25"}, {"capabilities", {{"tools", {{"listChanged", false}}}}},
                    {"serverInfo", {{"name", "shellstead"}, {"version", SHELLSTEAD_VERSION}}}});
            } else if (method == "server/discover") {
                if (!modern) { error(id, -32602, "server/discover requires per-request protocol metadata"); continue; }
                result({{"supportedVersions", versions}, {"capabilities", {{"tools", {{"listChanged", false}}}}},
                    {"_meta", {{"io.modelcontextprotocol/serverInfo", {{"name", "shellstead"}, {"version", SHELLSTEAD_VERSION}}}}},
                    {"ttlMs", 0}, {"cacheScope", "private"}});
            } else if (method == "ping") {
                result(Json::object());
            } else if (!modern && !ready) {
                error(id, -32600, "initialize and notifications/initialized are required");
            } else if (method == "tools/list") {
                if (params.contains("cursor")) { error(id, -32602, "Invalid cursor"); continue; }
                Json listing = {{"tools", mcp_tools}};
                if (modern) { listing["ttlMs"] = 0; listing["cacheScope"] = "private"; }
                result(std::move(listing));
            } else if (method == "tools/call") {
                if (!params.contains("name") || !params.at("name").is_string()) { error(id, -32602, "name must be a string"); continue; }
                const auto& name = params.at("name").get_ref<const std::string&>();
                const auto tool = std::ranges::find_if(mcp_tools, [&](const auto& item) {
                    return item.at("name").template get_ref<const std::string&>() == name;
                });
                if (tool == mcp_tools.end()) { error(id, -32602, "Unknown tool: " + name); continue; }
                auto args = params.value("arguments", Json::object());
                if (!schema_matches(args, tool->at("inputSchema"))) { error(id, -32602, "Invalid tool arguments: " + name); continue; }
                std::scoped_lock lock(active_calls.mutex);
                const auto call_key = id.dump();
                if (active_calls.map.contains(call_key)) { error(id, -32600, "Duplicate in-flight request ID"); continue; }
                if (active_calls.map.size() >= 16) { error(id, -32000, "Too many in-flight requests"); continue; }
                auto call = std::make_unique<Call>();
                Call* raw_call = call.get();
                active_calls.map.emplace(call_key, std::move(call));
                try {
                    raw_call->worker = std::jthread([&, raw_call, name, args = std::move(args), id, modern] {
                        const ScopeExit done_guard([raw_call]() noexcept { raw_call->done.store(true); });
                        auto send_reply = [&](Json payload) {
                            std::size_t reserved_cost = 0;
                            const ScopeExit release_budget([&inflight_reply_bytes, &reserved_cost]() noexcept {
                                if (reserved_cost > 0) {
                                    inflight_reply_bytes.fetch_sub(reserved_cost, std::memory_order_relaxed);
                                }
                            });
                            Json value = tool_result(std::move(payload), modern || options.compact_replies,
                                                     inflight_reply_bytes, reserved_cost);
                            if (modern) value["resultType"] = "complete";
                            if (!raw_call->stop.stop_requested()) emit({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}});
                        };
                        try {
                            send_reply(invoke(name, args, raw_call->stop.get_token()));
                        } catch (const std::exception& e) {
                            try { send_reply(failure(e.what())); } catch (...) {}
                        } catch (...) {
                            try { send_reply(failure("unknown tool execution error")); } catch (...) {}
                        }
                    });
                } catch (const std::exception&) {
                    active_calls.map.erase(call_key);
                    error(id, -32603, "Internal error: failed to start tool worker");
                    continue;
                }
            } else {
                error(id, -32601, "Method not found: " + method);
            }
        } catch (const std::exception&) {
            if (has_id) error(id, -32602, "Invalid params");
        }
    }
    return 0;
}
} // namespace shellstead
