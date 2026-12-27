#include "shellstead/mcp_server.hpp"
#include "shellstead/error_codes.hpp"
#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include "shellstead/raii.hpp"
#include "shellstead/token_registry.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <semaphore>
#include <set>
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

std::optional<std::string> mcp_gate_rejection(const Json& wire, bool allow_peer_join = false) {
    if (!wire.is_object() || !wire.contains("cmd") || !wire.at("cmd").is_string()) {
        return std::nullopt;
    }
    const auto& raw_cmd = wire.at("cmd").get_ref<const std::string&>();
    const std::string resolved = canonical_command_name(raw_cmd);
    const std::string_view cmd = resolved.empty() ? std::string_view(raw_cmd) : std::string_view(resolved);
    if (internal(cmd)) {
        return std::string("internal GUI presentation commands are not allowed via raw_rpc");
    }
    const auto& args = detail::object_or_empty(wire, "args");
    if (!allow_peer_join && cmd == "peer" && args.value("action", std::string{}) == "join") {
        return std::string("peer join returns a secret token and is not allowed via MCP; use --external-peer");
    }
    if (cmd == "batch") {
        if (const auto ops_it = args.find("ops"); ops_it != args.end() && ops_it->is_array()) {
            for (const auto& op : *ops_it) {
                if (!op.is_object() || !op.contains("cmd") || !op.at("cmd").is_string()) continue;
                const auto& nested_raw = op.at("cmd").get_ref<const std::string&>();
                const std::string nested_resolved = canonical_command_name(nested_raw);
                const std::string_view nested_cmd =
                    nested_resolved.empty() ? std::string_view(nested_raw) : std::string_view(nested_resolved);
                if (nested_cmd == "batch") {
                    return std::string("nested batch is not allowed");
                }
                if (auto nested = mcp_gate_rejection(op, allow_peer_join)) {
                    return nested;
                }
            }
        }
    }
    return std::nullopt;
}

void sleep_cancellable(std::chrono::milliseconds delay,
                       std::chrono::steady_clock::time_point deadline,
                       std::stop_token cancel) {
    const auto now = std::chrono::steady_clock::now();
    if (cancel.stop_requested() || now >= deadline) return;
    const auto wake_at = std::min(now + delay, deadline);
    std::mutex mu;
    std::condition_variable_any cv;
    std::unique_lock lock(mu);
    cv.wait_until(lock, cancel, wake_at, [&cancel] { return cancel.stop_requested(); });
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
    if (cmd.starts_with("msg.") || cmd == "peer") return "shellstead_message";
    if (cmd == "session.type" || cmd == "quick.type") return "shellstead_input";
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
    if (cmd == "msg.send" || cmd == "msg.read" || cmd == "msg.ack") return "shellstead_message";
    return {};
}

Json make_minimal_tools(bool allow_raw_rpc) {
    Json tools = Json::array();
    tools.push_back({
        {"name", "inspect"},
        {"description", "Read daemon state: version, tree (digest/compact/full, delta), text (lines/sinceLine/grep), search, events, or help."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"op", {{"type", "string"}, {"enum", {"version", "tree", "text", "search", "events", "help"}}}},
                {"target", {{"type", "string"}}},
                {"pane", {{"type", "string"}}},
                {"paneID", {{"type", "string"}}},
                {"format", {{"type", "string"}, {"enum", {"full", "compact", "digest"}}}},
                {"delta", {{"type", "boolean"}}},
                {"sinceRevision", {{"type", "integer"}, {"minimum", 0}}},
                {"lines", {{"type", "integer"}, {"minimum", 1}}},
                {"sinceLine", {{"type", "integer"}, {"minimum", 0}}},
                {"grep", {{"type", "string"}, {"minLength", 1}}},
                {"query", {{"type", "string"}, {"minLength", 1}}},
                {"afterRevision", {{"type", "integer"}, {"minimum", 0}}},
                {"run", {{"type", "string"}}},
                {"after", {{"type", "string"}}},
                {"kinds", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}},
                {"topic", {{"type", "string"}}},
            }},
            {"required", {"op"}},
            {"additionalProperties", false},
        }},
        {"annotations", {{"readOnlyHint", true}, {"destructiveHint", false}, {"openWorldHint", false}}},
    });
    tools.push_back({
        {"name", "msg"},
        {"description", "Inter-agent inbox: send (target/targets/scope), read (wait/after/headersOnly/ack; defaults to own session), ack (ids or upTo+expectedGeneration; defaults to own session)."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"op", {{"type", "string"}, {"enum", {"send", "read", "ack"}}}},
                {"target", {{"type", "string"}}},
                {"targets", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                {"scope", {{"type", "string"}, {"enum", {"companions", "workspace", "window"}}}},
                {"pane", {{"type", "string"}}},
                {"paneID", {{"type", "string"}}},
                {"text", {{"type", "string"}}},
                {"replyTo", {{"type", "string"}}},
                {"fromSession", {{"type", "string"}}},
                {"fromPane", {{"type", "string"}}},
                {"excludeSender", {{"type", "boolean"}}},
                {"requireAgent", {{"type", "boolean"}}},
                {"includeExternal", {{"type", "boolean"}}},
                {"wait", {{"type", "boolean"}}},
                {"timeoutMs", {{"type", "integer"}, {"minimum", 1}}},
                {"after", {{"type", "integer"}, {"minimum", 0}}},
                {"headersOnly", {{"type", "boolean"}}},
                {"ack", {{"type", "boolean"}}},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}},
                {"ids", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                {"upTo", {{"type", "integer"}, {"minimum", 1}}},
                {"expectedGeneration", {{"type", "integer"}, {"minimum", 1}}},
            }},
            {"required", {"op"}},
            {"additionalProperties", false},
        }},
        {"annotations", {{"readOnlyHint", false}, {"destructiveHint", false}, {"openWorldHint", false}}},
    });
    tools.push_back({
        {"name", "pane"},
        {"description", "Manage panes/sessions: new, companion, close, rename, status, wait, agent, split, focus."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"op", {{"type", "string"}, {"enum", {"new", "companion", "close", "rename", "status", "wait", "agent", "split", "focus"}}}},
                {"target", {{"type", "string"}}},
                {"pane", {{"type", "string"}}},
                {"paneID", {{"type", "string"}}},
                {"name", {{"type", "string"}}},
                {"cwd", {{"type", "string"}}},
                {"command", {{"type", "string"}}},
                {"workspace", {{"type", "string"}}},
                {"status", {{"type", "string"}, {"enum", {"idle", "active", "blocked", "completed"}}}},
                {"timeoutMs", {{"type", "integer"}, {"minimum", 1}}},
                {"harness", {{"type", "string"}}},
                {"model", {{"type", "string"}}},
                {"effort", {{"type", "string"}}},
                {"role", {{"type", "string"}}},
                {"clear", {{"type", "boolean"}}},
                {"pin", {{"type", "boolean"}}},
                {"guardUnread", {{"type", "boolean"}}},
                {"force", {{"type", "boolean"}}},
                {"noSelect", {{"type", "boolean"}}},
                {"axis", {{"type", "string"}, {"enum", {"vertical", "horizontal"}}}},
                {"mode", {{"type", "string"}}},
            }},
            {"required", {"op"}},
            {"additionalProperties", false},
        }},
        {"annotations", {{"readOnlyHint", false}, {"destructiveHint", true}, {"openWorldHint", false}}},
    });
    tools.push_back({
        {"name", "exec"},
        {"description", "Type into one pane and wait for status/settled text, or wake multiple targets with guardActive."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"text", {{"type", "string"}}},
                {"target", {{"type", "string"}}},
                {"targets", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                {"pane", {{"type", "string"}}},
                {"paneID", {{"type", "string"}}},
                {"submit", {{"type", "boolean"}}},
                {"lines", {{"type", "integer"}, {"minimum", 1}}},
                {"status", {{"type", "string"}, {"enum", {"idle", "active", "blocked", "completed"}}}},
                {"bracketedPaste", {{"type", "boolean"}}},
                {"guardActive", {{"type", "boolean"}}},
                {"timeoutMs", {{"type", "integer"}, {"minimum", 1}}},
                {"settleMs", {{"type", "integer"}, {"minimum", 1}}},
            }},
            {"required", {"text"}},
            {"additionalProperties", false},
        }},
        {"annotations", {{"readOnlyHint", false}, {"destructiveHint", false}, {"openWorldHint", false}}},
    });
    if (allow_raw_rpc) {
        tools.push_back({
            {"name", "raw_rpc"},
            {"description", "Run any validated non-internal Shellstead wire command."},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {{"cmd", {{"type", "string"}}}, {"target", {{"type", "string"}}}, {"args", {{"type", "object"}}}}},
                {"required", {"cmd"}},
                {"additionalProperties", false},
            }},
            {"annotations", {{"readOnlyHint", false}, {"destructiveHint", true}, {"openWorldHint", false}}},
        });
    }
    return tools;
}

Json make_tools(std::string_view profile, bool allow_raw_rpc) {
    if (profile == "minimal") return make_minimal_tools(allow_raw_rpc);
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
            : "Send text to a pane and read output after a requested session status or changing output settles. Settling does not prove command completion. bracketedPaste wraps the body in ESC[200~..ESC[201~ and submits with a separate CR; guardActive refuses to type into a pane whose status is active."},
        {"inputSchema", {{"type", "object"}, {"properties", {
            {"text", {{"type", "string"}}}, {"target", {{"type", "string"}}},
            {"pane", {{"type", "string"}, {"enum", {"left", "right", "scratch"}}}}, {"paneID", {{"type", "string"}}},
            {"submit", {{"type", "boolean"}, {"default", true}}}, {"lines", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2147483647}}},
            {"status", {{"type", "string"}, {"enum", {"idle", "active", "blocked", "completed"}}}},
            {"bracketedPaste", {{"type", "boolean"}, {"default", false}}},
            {"guardActive", {{"type", "boolean"}, {"default", false}}},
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

std::string_view error_hint_for_code(std::string_view code) noexcept {
    if (code == error_code::stale_pane_token) return "hint: pane exited or daemon restarted; call version to check identity";
    if (code == error_code::pane_exited) return "hint: target pane exited; drain inbox if needed and close";
    if (code == error_code::unread_messages) return "hint: drain inbox with msg.read ack:true or pass force:true";
    if (code == error_code::stale_generation) return "hint: re-read inbox for current lastGeneration before ack";
    if (code == error_code::identity_mismatch) return "hint: pane tokens may only read/ack their own inbox or exited panes";
    if (code == error_code::name_locked) return "hint: name locked by user; omit rename or ask user";
    if (code == error_code::agent_pinned) return "hint: agent metadata is pinned by user override";
    if (code == error_code::inbox_full) return "hint: target inbox full; acknowledge messages first";
    if (code == error_code::external_to_external) return "hint: external peers can message Shellstead panes, not other external peers";
    if (code == error_code::external_unregistered) return "hint: external peer lease expired or left; check tree externalPeers";
    if (code == error_code::rate_limited) return "hint: rate limit exceeded; back off before retrying";
    if (code == error_code::peer_limit_reached) return "hint: maximum external peers (64) reached";
    if (code == "pane_busy") return "hint: target pane is active; wait for completed/idle before typing";
    return {};
}

std::string compact_result_text(const Json& response, bool is_error, std::size_t limit) {
    if (is_error) {
        const auto message = response.value("error", std::string("failed"));
        const auto code = response.find("code");
        if (code != response.end() && code->is_string()) {
            const auto code_str = code->get<std::string>();
            const auto hint = error_hint_for_code(code_str);
            std::string line = "error [" + code_str + "]: " + message;
            if (!hint.empty()) line += " (" + std::string(hint) + ")";
            return line;
        }
        return "error: " + message;
    }
    const auto res_it = response.find("result");
    if (res_it == response.end() || !res_it->is_object()) return "ok";
    const auto& res = *res_it;
    std::string summary;
    if (res.value("unchanged", false)) summary = "ok: unchanged";
    else if (res.contains("messages") && res.at("messages").is_array()) {
        summary = "ok: " + std::to_string(res.at("messages").size()) + " message(s)";
    } else if (res.contains("text") && res.at("text").is_string()) {
        summary = "ok: " + std::to_string(res.at("text").get_ref<const std::string&>().size()) + " bytes";
    } else if (res.contains("id") && res.at("id").is_string()) {
        summary = "ok: " + res.at("id").get_ref<const std::string&>();
    } else {
        summary = "ok";
    }
    if (const auto u = response.find("unread"); u != response.end() && u->is_number_unsigned()) {
        const auto n = u->get<std::uint64_t>();
        if (n > 0) summary += " [unread:" + std::to_string(n) + "]";
    }
    // Keep the historical content[0].text prefix for backward compatibility, but
    // append the compact JSON payload so clients that only surface text still see
    // the data they asked for (messages, tree, session text, ids, ...).
    std::string payload = res.dump(-1, ' ', false, Json::error_handler_t::replace);
    constexpr std::string_view separator = "\n";
    if (summary.size() + separator.size() > limit) return summary;
    // Fall back to the legacy summary-only form when the payload cannot fit the
    // response budget instead of emitting invalid truncated JSON.
    if (payload.size() > limit - summary.size() - separator.size()) return summary;
    return summary + std::string(separator) + std::move(payload);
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
        return {{"content", Json::array({{{"type", "text"}, {"text", compact_result_text(response, is_error, max_single_bytes)}}})},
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
    const auto mcp_tools = make_tools(options.profile, options.allow_raw_rpc);
    const auto endpoint = options.socket.empty() ? default_client_endpoint() : options.socket;
    auto token_path = options.token_file;
    if (token_path.empty() && endpoint.starts_with("tcp://")) token_path = default_token_path();
    const std::string pane_token_path = environment_value("SHELLSTEAD_PANE_TOKEN_FILE");
    std::mutex pane_token_mutex;
    std::string cached_pane_token;
    const ScopeExit zero_cached_pane_token([&]() noexcept {
        std::scoped_lock lock(pane_token_mutex);
        secure_zero(std::as_writable_bytes(std::span<char>(cached_pane_token.data(), cached_pane_token.size())));
        cached_pane_token.clear();
    });
    bool pane_token_broken = false;
    if (!pane_token_path.empty()) {
        try {
            cached_pane_token = read_private_token_file(pane_token_path);
        } catch (const std::exception&) {
            pane_token_broken = true;
        }
    }
    std::mutex output_mutex;
    std::atomic<std::size_t> inflight_reply_bytes{0};
    std::atomic<std::int64_t> last_peer_activity_ms{0};
    KeepAliveClient fast_client(endpoint);
    std::counting_semaphore<16> blocking_lane_slots{16};
    auto steady_now_ms = []() noexcept {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    };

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
    auto send = [&](Json wire, std::stop_token cancel = {}, bool allow_peer_join = false) -> Json {
        if (auto reason = mcp_gate_rejection(wire, allow_peer_join)) {
            return failure(*reason);
        }
        const auto valid = validate_request(wire);
        if (!valid) {
            auto response = failure(valid.error().message);
            response["code"] = valid.error().code;
            return response;
        }
        try {
            if (cancel.stop_requested()) return failure("request cancelled");
            if (pane_token_broken && !wire.contains("paneToken")) {
                return failure("pane token file '" + pane_token_path +
                                   "' is set but unreadable; refusing daemon-identity fallback",
                               error_code::stale_pane_token);
            }
            if (!token_path.empty()) wire["token"] = read_token(token_path);
            std::string sent_pane_token;
            const ScopeExit zero_sent_token([&]() noexcept {
                secure_zero(std::as_writable_bytes(std::span<char>(sent_pane_token.data(), sent_pane_token.size())));
            });
            if (!wire.contains("paneToken")) {
                std::scoped_lock lock(pane_token_mutex);
                if (!cached_pane_token.empty()) {
                    sent_pane_token = cached_pane_token;
                    wire["paneToken"] = sent_pane_token;
                }
            }
            const auto& args = detail::object_or_empty(wire, "args");
            const std::string& cmd = *valid;
            const int computed_timeout = command_timeout_seconds(cmd, args);
            const bool blocking = computed_timeout == 0 || cmd == "batch";
            auto invoke_transport = [&](const Json& req) -> Json {
                if (blocking) {
                    if (!blocking_lane_slots.try_acquire_for(std::chrono::seconds(5))) {
                        return failure("blocking wait concurrency limit reached", "waiter_limit");
                    }
                    const ScopeExit release_slot([&blocking_lane_slots]() noexcept {
                        blocking_lane_slots.release();
                    });
                    return parse_json_bounded(rpc(endpoint, req, computed_timeout, cancel));
                }
                const bool read_only = is_strictly_read_only_request(cmd, args);
                return parse_json_bounded(fast_client.rpc(req, std::max(10, computed_timeout), cancel, read_only));
            };
            auto reply = invoke_transport(wire);
            // IMP-1: generation-gated single retry when the pane token file rotated on respawn.
            // Only fires when we attached our own cached pane token (never a caller-supplied one),
            // and only after confirming with the daemon that the token is stale because the pane
            // respawned into a strictly newer generation (identity check against a stale-allowed
            // version probe), so an arbitrary stale token cannot pivot into a rotated-token read.
            if (!reply.value("ok", false) &&
                reply.value("code", std::string{}) == error_code::stale_pane_token &&
                !sent_pane_token.empty() && !pane_token_path.empty() && !cancel.stop_requested()) {
                bool respawned_newer = false;
                try {
                    Json probe = {{"cmd", "version"}, {"paneToken", sent_pane_token}};
                    if (!token_path.empty()) probe["token"] = read_token(token_path);
                    const auto ident = invoke_transport(probe);
                    if (ident.value("ok", false)) {
                        const auto identity = ident.at("result").value("identity", Json::object());
                        respawned_newer =
                            identity.value("staleReason", std::string{}) == "respawned" &&
                            identity.value("currentGeneration", std::uint64_t{0}) >
                                identity.value("ownGeneration", std::uint64_t{0});
                    }
                } catch (const std::exception&) {
                }
                if (respawned_newer) {
                    std::string fresh_token;
                    try { fresh_token = read_private_token_file(pane_token_path); } catch (const std::exception&) {}
                    if (!fresh_token.empty() && fresh_token != sent_pane_token) {
                    {
                        std::scoped_lock lock(pane_token_mutex);
                        cached_pane_token = fresh_token;
                    }
                    wire["paneToken"] = std::move(fresh_token);
                    reply = invoke_transport(wire);
                }
                }
            }
            if (reply.value("ok", false) && !sent_pane_token.empty()) {
                last_peer_activity_ms.store(steady_now_ms(), std::memory_order_relaxed);
            }
            return reply;
        } catch (const std::exception& e) {
            return failure(e.what());
        }
    };
    // Daemon capabilities are immutable for the lifetime of this MCP process;
    // read them once, lazily, and prefer wire-level guards/paste when offered.
    std::mutex capabilities_mutex;
    std::optional<std::set<std::string>> capabilities_cache;
    auto daemon_capabilities = [&]() -> std::set<std::string> {
        std::scoped_lock lock(capabilities_mutex);
        if (capabilities_cache) return *capabilities_cache;
        std::set<std::string> capabilities;
        auto version = send({{"cmd", "version"}});
        if (version.value("ok", false)) {
            const auto& result = version.at("result");
            if (result.contains("capabilities") && result.at("capabilities").is_array()) {
                for (const auto& capability : result.at("capabilities")) {
                    if (capability.is_string()) capabilities.insert(capability.get<std::string>());
                }
            }
        }
        capabilities_cache = capabilities;
        return capabilities;
    };
    std::mutex tree_cursor_mutex;
    std::string last_tree_run;
    std::uint64_t last_tree_revision = 0;
    std::mutex client_info_mutex;
    Json client_info = Json::object();

    auto invoke = [&](std::string_view name, Json args, std::stop_token cancel) -> Json {
        if (name == "inspect") {
            const auto op = args.at("op").get<std::string>();
            args.erase("op");
            if (op == "help") {
                Json ci;
                {
                    std::scoped_lock lock(client_info_mutex);
                    ci = client_info;
                }
                return success({
                    {"profile", options.profile},
                    {"clientInfo", std::move(ci)},
                    {"tools", {
                        {"inspect", "version | tree (format=digest|compact|full, delta=true) | text (lines/sinceLine/grep) | search | events | help"},
                        {"msg", "send (target/targets/scope, requireAgent) | read (wait/after/headersOnly/ack; target defaults to own session) | ack (ids or upTo+expectedGeneration; target defaults to own session)"},
                        {"pane", "new | companion | close (guardUnread/force) | rename | status | wait | agent | split | focus"},
                        {"exec", "single-target send_and_read OR multi-target guarded wake (targets=[...], guardActive=true)"},
                    }},
                });
            }
            if (op == "version") return send({{"cmd", "version"}}, cancel);
            if (op == "tree") {
                Json wire_args = Json::object();
                if (args.contains("format")) wire_args["format"] = args.at("format");
                else wire_args["format"] = "digest";
                const bool use_delta = args.value("delta", false);
                if (args.contains("sinceRevision")) {
                    wire_args["sinceRevision"] = args.at("sinceRevision");
                } else if (use_delta) {
                    std::scoped_lock lock(tree_cursor_mutex);
                    if (last_tree_revision > 0) wire_args["sinceRevision"] = last_tree_revision;
                    if (!last_tree_run.empty()) wire_args["sinceRun"] = last_tree_run;
                }
                auto resp = send({{"cmd", "tree"}, {"args", std::move(wire_args)}}, cancel);
                if (resp.value("ok", false)) {
                    const auto& res = resp.at("result");
                    const auto run = res.value("run", std::string{});
                    const auto rev = res.value("revision", std::uint64_t{0});
                    std::scoped_lock lock(tree_cursor_mutex);
                    if (!run.empty() && run != last_tree_run) {
                        last_tree_run = run;
                        last_tree_revision = rev;
                    } else if (rev > 0) {
                        last_tree_revision = rev;
                    }
                }
                return resp;
            }
            std::string cmd = op == "text" ? "session.text"
                            : op == "search" ? "session.search"
                            : "events.read";
            Json wire = {{"cmd", std::move(cmd)}};
            if (args.contains("target")) {
                wire["target"] = std::move(args.at("target"));
                args.erase("target");
            }
            args.erase("topic");
            args.erase("delta");
            if (!args.empty()) wire["args"] = std::move(args);
            return send(std::move(wire), cancel);
        }
        if (name == "msg") {
            const auto op = args.at("op").get<std::string>();
            args.erase("op");
            Json wire = {{"cmd", "msg." + op}};
            if (args.contains("target")) {
                wire["target"] = std::move(args.at("target"));
                args.erase("target");
            } else if ((op == "read" || op == "ack") && !args.contains("paneID")) {
                // msg.read/msg.ack require a target; default to this MCP host's own session
                // (SHELLSTEAD_SESSION_ID) so in-pane callers do not have to repeat it.
                const auto self_session = environment_value("SHELLSTEAD_SESSION_ID");
                if (!self_session.empty()) wire["target"] = self_session;
            }
            if (!args.empty()) wire["args"] = std::move(args);
            return send(std::move(wire), cancel);
        }
        if (name == "pane") {
            const auto op = args.at("op").get<std::string>();
            args.erase("op");
            const std::string cmd = (op == "companion") ? "session.companion.new" : ("session." + op);
            Json wire = {{"cmd", cmd}};
            if (args.contains("target")) {
                wire["target"] = std::move(args.at("target"));
                args.erase("target");
            }
            if (!args.empty()) wire["args"] = std::move(args);
            return send(std::move(wire), cancel);
        }
        if (name == "exec" && args.contains("targets")) {
            for (const char* key : {"status", "settleMs", "timeoutMs"}) {
                if (args.contains(key)) {
                    return failure(std::string("'") + key +
                                   "' only applies to single-target exec (status/settled-text wait); "
                                   "drop it or pass a single 'target'");
                }
            }
            const auto& text_val = args.at("text").get_ref<const std::string&>();
            const bool bracketed = args.value("bracketedPaste", true);
            const bool guard = args.value("guardActive", true);
            const bool submit_flag = args.value("submit", true);
            std::string payload = text_val;
            if (submit_flag && (payload.empty() || (payload.back() != '\r' && payload.back() != '\n'))) {
                payload.push_back('\n');
            }
            Json woken = Json::array();
            Json skipped = Json::array();
            for (const auto& t : args.at("targets")) {
                if (!t.is_string()) continue;
                const auto& tid = t.get_ref<const std::string&>();
                Json type_args = {{"text", payload}, {"bracketed", bracketed}, {"guardActive", guard}};
                if (args.contains("pane")) type_args["pane"] = args.at("pane");
                auto res = send({{"cmd", "session.type"}, {"target", tid}, {"args", std::move(type_args)}}, cancel);
                if (res.value("ok", false)) {
                    woken.push_back(tid);
                } else {
                    skipped.push_back({{"target", tid}, {"code", res.value("code", std::string("error"))},
                                       {"error", res.value("error", std::string("failed"))}});
                }
            }
            return success({{"woken", std::move(woken)}, {"skipped", std::move(skipped)}});
        }
        if (name == "raw_rpc") {
            return send(std::move(args), cancel);
        }
        if (name != "send_and_read" && name != "exec") {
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
        const auto pinned_pane = before.at("result").at("paneID");
        const auto& pinned_id = pinned.get_ref<const std::string&>();
        const auto& pinned_pane_id = pinned_pane.get_ref<const std::string&>();
        read_args.erase("pane");
        read_args["paneID"] = pinned_pane;
        // guardActive refuses to type into a pane that is already working. New
        // daemons enforce this atomically inside session.type; older daemons need a
        // pre-check here (with the small TOCTOU window that implies).
        const bool guard_active = args.value("guardActive", false);
        const bool bracketed_paste = args.value("bracketedPaste", false);
        const bool submit = args.value("submit", true);
        const bool wants_status = args.contains("status");
        const std::string requested_status = args.value("status", std::string{});
        const std::set<std::string> capabilities = daemon_capabilities();
        const bool long_poll = capabilities.contains("long-poll");
        const bool wire_guards = capabilities.contains("session-type-guards");
        if (guard_active && !wire_guards) {
            std::string status = before.at("result").value("status", std::string{});
            if (status.empty()) {
                auto tree = send({{"cmd", "tree"}}, cancel);
                if (tree.value("ok", false)) {
                    auto surface_status = [&](const Json& session) -> std::string {
                        if (session.contains("surfaces") && session.at("surfaces").is_array()) {
                            for (const auto& surface : session.at("surfaces")) {
                                if (surface.value("paneID", std::string{}) == pinned_pane_id) {
                                    return surface.value("status", std::string{});
                                }
                            }
                        }
                        return session.value("status", std::string{});
                    };
                    const auto& spaces = tree.at("result").at("tree").at("workspaces");
                    for (const auto& space : spaces) {
                        if (status.empty() && space.contains("sessions")) {
                            for (const auto& session : space.at("sessions")) {
                                if (session.value("id", std::string{}) == pinned_id) {
                                    status = surface_status(session);
                                } else if (session.contains("companions")) {
                                    for (const auto& companion : session.at("companions")) {
                                        if (companion.value("id", std::string{}) == pinned_id) {
                                            status = surface_status(companion);
                                        }
                                    }
                                }
                                if (!status.empty()) break;
                            }
                        }
                    }
                }
            }
            if (status == "active") {
                auto busy = failure("pane_busy");
                busy["code"] = "pane_busy";
                return busy;
            }
        }
        Json type_args = read_args;
        type_args.erase("lines");
        // Only the status-reset path can lie about a pane's real state; remember the
        // prior status so a failed wait can put it back if nothing else changed it.
        const std::string prior_status = before.at("result").value("status", std::string{});
        const bool reset_idle = wants_status && requested_status != "idle" && !guard_active;
        auto restore_prior_status = [&] {
            if (!reset_idle || prior_status.empty()) return;
            auto current = send({{"cmd", "session.text"}, {"target", pinned},
                {"args", {{"paneID", read_args.at("paneID")}, {"lines", 1}}}}, cancel);
            if (!current.value("ok", false)) return;
            if (current.at("result").value("status", std::string{}) != "idle") return;
            send({{"cmd", "session.status"}, {"target", pinned},
                {"args", {{"paneID", read_args.at("paneID")}, {"status", prior_status}}}}, cancel);
        };
        auto text = args.at("text").get<std::string>();
        if (bracketed_paste) {
            if (wire_guards) {
                // The daemon owns paste framing: it knows the live DECSET 2004 state
                // and can preserve embedded newlines via paste_input().
                type_args["text"] = text;
                type_args["bracketed"] = true;
            } else {
                // Explicit paste framing: applications treat the body as data, so the
                // CR that submits stays outside the ESC[200~..ESC[201~ guard and is
                // sent as its own write. Refuse a body that closes the guard early.
                if (text.find("\x1b[201~") != std::string::npos) {
                    return failure("text must not contain the bracketed paste terminator");
                }
                type_args["text"] = std::string("\x1b[200~") + text + "\x1b[201~";
            }
        } else {
            if (submit) text += '\r';
            type_args["text"] = std::move(text);
        }
        if (guard_active && wire_guards) type_args["guardActive"] = true;
        if (reset_idle) {
            send({{"cmd", "session.status"}, {"target", pinned}, {"args", {{"paneID", read_args.at("paneID")}, {"status", "idle"}}}}, cancel);
        }
        auto written = send({{"cmd", "session.type"}, {"target", pinned}, {"args", std::move(type_args)}}, cancel);
        if (!written.value("ok", false)) {
            restore_prior_status();
            return written;
        }
        // From here on the text is typed. A request that the rate limit of a pane
        // token refuses must not fail the call: a caller that got this error would
        // type the text a second time. A refused request was not carried out, so
        // it is sent again, until the time limit of the call.
        using Clock = std::chrono::steady_clock;
        // Each poll counts for the rate limit (a burst of 60, then 30 a second).
        // At this pace the settle loop stays below the refill rate.
        constexpr auto settle_poll_interval = std::chrono::milliseconds(50);
        const auto deadline = Clock::now() + std::chrono::milliseconds(args.value("timeoutMs", 30000));
        const auto rate_limited = [](const Json& reply) {
            const auto code_it = reply.find("code");
            return code_it != reply.end() && code_it->is_string() &&
                   code_it->get_ref<const std::string&>() == error_code::rate_limited;
        };
        const auto send_after_typing = [&](const Json& request) -> Json {
            for (;;) {
                auto reply = send(request, cancel);
                if (!rate_limited(reply) || cancel.stop_requested() || Clock::now() >= deadline) return reply;
                sleep_cancellable(settle_poll_interval * 4, deadline, cancel);
            }
        };
        // Still refused at the time limit: the answer must not be the rate limit,
        // because that one tells the caller to send the whole call again.
        const auto failed_after_typing = [&](Json reply) -> Json {
            if (!rate_limited(reply)) return reply;
            return failure(cancel.stop_requested() ? "request cancelled"
                                                   : "text was typed, but the pane rate limit held until the timeout");
        };
        if (bracketed_paste && submit) {
            auto submitted = send_after_typing({{"cmd", "session.type"}, {"target", pinned},
                {"args", {{"paneID", read_args.at("paneID")}, {"text", "\r"}}}});
            if (!submitted.value("ok", false)) {
                restore_prior_status();
                return failed_after_typing(std::move(submitted));
            }
        }
        if (wants_status) {
            // The wait gets the time that is left of the call. A wait that is sent
            // again after a refusal must not start the whole time limit anew.
            Json waited;
            for (;;) {
                const auto left_ms = std::max<std::int64_t>(
                    1, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count());
                waited = send({{"cmd", "session.wait"}, {"target", pinned},
                    {"args", {{"paneID", read_args.at("paneID")}, {"status", requested_status}, {"timeoutMs", left_ms}}}}, cancel);
                if (!rate_limited(waited) || cancel.stop_requested() || Clock::now() >= deadline) break;
                sleep_cancellable(settle_poll_interval * 4, deadline, cancel);
            }
            if (!waited.value("ok", false)) {
                restore_prior_status();
                return failed_after_typing(std::move(waited));
            }
            return failed_after_typing(
                send_after_typing({{"cmd", "session.text"}, {"target", pinned}, {"args", std::move(read_args)}}));
        }
        auto changed = Clock::now();
        auto previous = before.at("result").at("text");
        auto last_revision = before.at("result").value("revision", std::uint64_t{0});
        bool seen_change = false;
        while (Clock::now() < deadline && !cancel.stop_requested()) {
            Json poll_args = read_args;
            if (last_revision > 0) poll_args["afterRevision"] = last_revision;
            const auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (long_poll && last_revision > 0 && remaining_ms > 0) {
                poll_args["waitMs"] = std::clamp<std::int64_t>(args.value("settleMs", 300), 50, std::min<std::int64_t>(remaining_ms, 5000));
            }
            auto current = send_after_typing({{"cmd", "session.text"}, {"target", pinned}, {"args", std::move(poll_args)}});
            if (!current.value("ok", false)) {
                // Still refused at the time limit: report the timeout below, not
                // the rate limit.
                if (rate_limited(current)) break;
                return current;
            }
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
            if (!long_poll || last_revision == 0) {
                sleep_cancellable(settle_poll_interval, deadline, cancel);
            }
        }
        return failure(cancel.stop_requested() ? "request cancelled" : "output did not settle before timeout");
    };

    struct ExternalPeerSession {
        std::string peer_id;
        int ttl_ms = 60000;
        std::mutex hb_mutex;
        std::condition_variable_any hb_cv;
        std::jthread heartbeat;
        std::function<void(const std::string&)> on_leave;

        ExternalPeerSession() = default;
        ~ExternalPeerSession() noexcept {
            if (heartbeat.joinable()) {
                heartbeat.request_stop();
                hb_cv.notify_all();
                heartbeat.join();
            }
            if (!peer_id.empty() && on_leave) {
                try { on_leave(peer_id); } catch (...) {}
            }
        }
        ExternalPeerSession(const ExternalPeerSession&) = delete;
        ExternalPeerSession& operator=(const ExternalPeerSession&) = delete;
        ExternalPeerSession(ExternalPeerSession&&) = delete;
        ExternalPeerSession& operator=(ExternalPeerSession&&) = delete;
    } external_peer_session;

    if (options.external_peer && pane_token_path.empty()) {
        std::string peer_name = environment_value("SHELLSTEAD_EXTERNAL_NAME");
        if (peer_name.empty()) peer_name = "external-mcp";
        auto joined = send({{"cmd", "peer"}, {"args", {{"action", "join"}, {"name", peer_name}}}}, {}, true);
        if (joined.value("ok", false)) {
            const auto& res = joined.at("result");
            external_peer_session.peer_id = res.value("peerID", std::string{});
            external_peer_session.ttl_ms = res.value("ttlMs", 60000);
            std::string ext_token = res.value("token", std::string{});
            if (!external_peer_session.peer_id.empty() && !ext_token.empty()) {
                {
                    std::scoped_lock lock(pane_token_mutex);
                    cached_pane_token = std::move(ext_token);
                }
                last_peer_activity_ms.store(steady_now_ms(), std::memory_order_relaxed);
                external_peer_session.on_leave = [&](const std::string& id) {
                    (void)send({{"cmd", "peer"}, {"args", {{"action", "leave"}, {"peerID", id}}}});
                };
                const auto interval_ms = std::clamp(external_peer_session.ttl_ms / 2, 500, 30000);
                external_peer_session.heartbeat = std::jthread([&, interval_ms](std::stop_token stop) {
                    while (!stop.stop_requested()) {
                        std::unique_lock lock(external_peer_session.hb_mutex);
                        external_peer_session.hb_cv.wait_for(
                            lock, stop, std::chrono::milliseconds(interval_ms), [] { return false; });
                        lock.unlock();
                        if (stop.stop_requested()) break;
                        const auto idle_for = steady_now_ms() - last_peer_activity_ms.load(std::memory_order_relaxed);
                        if (idle_for >= interval_ms) {
                            (void)send({{"cmd", "peer"},
                                {"args", {{"action", "heartbeat"}, {"peerID", external_peer_session.peer_id}}}}, stop);
                        }
                    }
                });
            }
        } else {
            std::cerr << "shellstead-mcp: --external-peer join failed: "
                      << joined.value("error", std::string("unknown error")) << '\n';
            return 1;
        }
    }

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
            if (modern && meta.contains("io.modelcontextprotocol/clientInfo") &&
                meta.at("io.modelcontextprotocol/clientInfo").is_object()) {
                std::scoped_lock lock(client_info_mutex);
                client_info = meta.at("io.modelcontextprotocol/clientInfo");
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
                {
                    std::scoped_lock lock(client_info_mutex);
                    client_info = params.at("clientInfo");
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
