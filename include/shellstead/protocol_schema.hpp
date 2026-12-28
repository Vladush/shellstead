#pragma once
#include "shellstead/protocol_registry.hpp"
#include <algorithm>
#include <cmath>
#include <compare>
#include <cstdint>
#include <deque>
#include <expected>
#include <variant>
#include <mutex>
#include <ranges>
#include <regex>
#include <string_view>
#include <utility>

namespace shellstead {

struct ValidationError {
    std::string message;
    int code = -32602;
};

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
using ValidationResult = std::expected<std::string, ValidationError>;

namespace detail {
[[nodiscard]] inline ValidationResult validation_error(std::string message, int code) {
    return std::unexpected(ValidationError{std::move(message), code});
}
} // namespace detail
#else
class ValidationResult {
public:
    explicit ValidationResult(std::string value) : data_(std::move(value)) {}
    explicit ValidationResult(ValidationError error) : data_(std::move(error)) {}

    [[nodiscard]] bool has_value() const noexcept { return std::holds_alternative<std::string>(data_); }
    [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
    [[nodiscard]] const std::string& operator*() const { return std::get<std::string>(data_); }
    [[nodiscard]] const std::string& value() const { return std::get<std::string>(data_); }
    [[nodiscard]] const ValidationError& error() const { return std::get<ValidationError>(data_); }

private:
    std::variant<std::string, ValidationError> data_;
};

namespace detail {
[[nodiscard]] inline ValidationResult validation_error(std::string message, int code) {
    return ValidationResult(ValidationError{std::move(message), code});
}
} // namespace detail
#endif

namespace detail {
inline const Json& empty_json_object() {
    static const Json empty = Json::object();
    return empty;
}

inline const Json& empty_json_array() {
    static const Json empty = Json::array();
    return empty;
}

inline const Json& object_or_empty(const Json& obj, std::string_view key) {
    if (const auto it = obj.find(key); it != obj.end() && it->is_object()) return *it;
    return empty_json_object();
}

inline const Json& array_or_empty(const Json& obj, std::string_view key) {
    if (const auto it = obj.find(key); it != obj.end() && it->is_array()) return *it;
    return empty_json_array();
}

inline bool bool_or_false(const Json& obj, std::string_view key) {
    if (const auto it = obj.find(key); it != obj.end() && it->is_boolean()) return it->get<bool>();
    return false;
}

inline std::string_view string_or_default(const Json& obj, std::string_view key, std::string_view fallback) {
    if (const auto it = obj.find(key); it != obj.end() && it->is_string()) {
        return it->get_ref<const std::string&>();
    }
    return fallback;
}
} // namespace detail

// The registry uses a deliberately small, recursively checked JSON Schema subset.
[[nodiscard]] inline bool schema_pattern_matches(std::string_view text, std::string_view pattern) {
    if (pattern == "^[^\\r\\n\\t]+$") {
        return !text.empty() && !contains_nul(text) && text.find_first_of("\r\n\t") == std::string_view::npos;
    }
    if (pattern == "^[^\\x00-\\x1f\\x7f]+$") {
        return !text.empty() && std::ranges::none_of(text, [](unsigned char c) { return c < 0x20U || c == 0x7fU; });
    }
    if (pattern == "^(#[0-9a-fA-F]{6})?$") {
        if (text.empty()) return true;
        if (text.size() != 7 || text.front() != '#') return false;
        return std::ranges::all_of(text.substr(1), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        });
    }
    if (pattern == "^[0-9]+$") {
        return !text.empty() && std::ranges::all_of(text, [](unsigned char c) {
            return c >= '0' && c <= '9';
        });
    }

    static std::mutex cache_mutex;
    static std::deque<std::pair<std::string, std::regex>> regex_cache;

    std::regex compiled;
    {
        std::scoped_lock lock(cache_mutex);
        const auto it = std::ranges::find_if(regex_cache, [&](const auto& pair) {
            return pair.first == pattern;
        });
        if (it != regex_cache.end()) {
            compiled = it->second;
        } else {
            try {
                compiled = std::regex(std::string(pattern));
                if (regex_cache.size() >= 16) regex_cache.pop_front();
                regex_cache.emplace_back(std::string(pattern), compiled);
            } catch (...) {
                return false;
            }
        }
    }
    try {
        return std::regex_search(text.begin(), text.end(), compiled);
    } catch (...) {
        return false;
    }
}

namespace detail {
inline std::partial_ordering json_number_cmp_uint_double(std::uint64_t u, double d) noexcept {
    if (std::isnan(d)) return std::partial_ordering::unordered;
    if (d < 0.0) return std::partial_ordering::greater;
    if (d >= 18446744073709551616.0) return std::partial_ordering::less;
    const double trunc_d = std::trunc(d);
    const auto int_part = static_cast<std::uint64_t>(trunc_d);
    if (u != int_part) return u <=> int_part;
    return d == trunc_d ? std::partial_ordering::equivalent : std::partial_ordering::less;
}

inline std::partial_ordering json_number_cmp_int_double(std::int64_t s, double d) noexcept {
    if (std::isnan(d)) return std::partial_ordering::unordered;
    if (d < -9223372036854775808.0) return std::partial_ordering::greater;
    if (d >= 9223372036854775808.0) return std::partial_ordering::less;
    const double floor_d = std::floor(d);
    const auto int_part = static_cast<std::int64_t>(floor_d);
    if (s != int_part) return s <=> int_part;
    return d == floor_d ? std::partial_ordering::equivalent : std::partial_ordering::less;
}

inline std::partial_ordering json_number_cmp(const Json& a, const Json& b) noexcept {
    if (a.is_number_float() || b.is_number_float()) {
        if (a.is_number_unsigned()) return json_number_cmp_uint_double(a.get<std::uint64_t>(), b.get<double>());
        if (b.is_number_unsigned()) {
            const auto ord = json_number_cmp_uint_double(b.get<std::uint64_t>(), a.get<double>());
            return ord == std::partial_ordering::less ? std::partial_ordering::greater
                 : ord == std::partial_ordering::greater ? std::partial_ordering::less : ord;
        }
        if (a.is_number_integer()) return json_number_cmp_int_double(a.get<std::int64_t>(), b.get<double>());
        if (b.is_number_integer()) {
            const auto ord = json_number_cmp_int_double(b.get<std::int64_t>(), a.get<double>());
            return ord == std::partial_ordering::less ? std::partial_ordering::greater
                 : ord == std::partial_ordering::greater ? std::partial_ordering::less : ord;
        }
        return a.get<double>() <=> b.get<double>();
    }
    if (a.is_number_unsigned() && b.is_number_unsigned()) return a.get<std::uint64_t>() <=> b.get<std::uint64_t>();
    if (a.is_number_unsigned()) {
        const auto au = a.get<std::uint64_t>();
        const auto bs = b.get<std::int64_t>();
        return std::cmp_less(au, bs) ? std::partial_ordering::less
             : std::cmp_greater(au, bs) ? std::partial_ordering::greater : std::partial_ordering::equivalent;
    }
    if (b.is_number_unsigned()) {
        const auto as = a.get<std::int64_t>();
        const auto bu = b.get<std::uint64_t>();
        return std::cmp_less(as, bu) ? std::partial_ordering::less
             : std::cmp_greater(as, bu) ? std::partial_ordering::greater : std::partial_ordering::equivalent;
    }
    return a.get<std::int64_t>() <=> b.get<std::int64_t>();
}

inline bool json_values_equal(const Json& a, const Json& b) noexcept {
    if (a.is_number() && b.is_number()) return json_number_cmp(a, b) == std::partial_ordering::equivalent;
    return a == b;
}

inline bool schema_matches_impl(const Json& value, const Json& schema, int depth, bool& depth_exceeded) {
    if (depth > max_json_depth) {
        depth_exceeded = true;
        return false;
    }
    if (schema.is_boolean()) return schema.get<bool>();
    if (const auto it = schema.find("not"); it != schema.end()) {
        const bool matched = schema_matches_impl(value, *it, depth + 1, depth_exceeded);
        if (depth_exceeded || matched) return false;
    }
    if (const auto it = schema.find("allOf"); it != schema.end()) {
        if (!std::ranges::all_of(*it, [&](const Json& branch) {
                return schema_matches_impl(value, branch, depth + 1, depth_exceeded);
            }) || depth_exceeded) {
            return false;
        }
    }
    if (const auto it = schema.find("anyOf"); it != schema.end()) {
        if (!std::ranges::any_of(*it, [&](const Json& branch) {
                return schema_matches_impl(value, branch, depth + 1, depth_exceeded);
            }) || depth_exceeded) {
            return false;
        }
    }
    if (const auto it = schema.find("oneOf"); it != schema.end()) {
        if (std::ranges::count_if(*it, [&](const Json& branch) {
                return schema_matches_impl(value, branch, depth + 1, depth_exceeded);
            }) != 1 || depth_exceeded) {
            return false;
        }
    }
    auto matches_type = [&](std::string_view type) {
        if (type == "string") return value.is_string();
        if (type == "integer") return value.is_number_integer();
        if (type == "number") return value.is_number() && std::isfinite(value.get<double>());
        if (type == "boolean") return value.is_boolean();
        if (type == "array") return value.is_array();
        if (type == "object") return value.is_object();
        if (type == "null") return value.is_null();
        return false;
    };
    if (const auto it = schema.find("type"); it != schema.end()) {
        if (it->is_string() && !matches_type(it->get_ref<const std::string&>())) return false;
        if (it->is_array() && std::ranges::none_of(*it, [&](const Json& t) { return matches_type(t.get_ref<const std::string&>()); })) {
            return false;
        }
    }
    if (const auto it = schema.find("enum"); it != schema.end()) {
        if (std::ranges::none_of(*it, [&](const Json& entry) { return json_values_equal(value, entry); })) {
            return false;
        }
    }
    if (const auto it = schema.find("const"); it != schema.end() && !json_values_equal(value, *it)) return false;
    if (value.is_number()) {
        if (const auto it = schema.find("minimum"); it != schema.end()) {
            const auto ord = json_number_cmp(value, *it);
            if (ord == std::partial_ordering::less || ord == std::partial_ordering::unordered) return false;
        }
        if (const auto it = schema.find("maximum"); it != schema.end()) {
            const auto ord = json_number_cmp(value, *it);
            if (ord == std::partial_ordering::greater || ord == std::partial_ordering::unordered) return false;
        }
    }
    if (value.is_string()) {
        const auto& text = value.get_ref<const std::string&>();
        if (const auto it = schema.find("minLength"); it != schema.end() && text.size() < it->get<std::size_t>()) return false;
        if (const auto it = schema.find("maxLength"); it != schema.end() && text.size() > it->get<std::size_t>()) return false;
        if (const auto it = schema.find("pattern"); it != schema.end() && !schema_pattern_matches(text, it->get_ref<const std::string&>())) {
            return false;
        }
    }
    if (value.is_array()) {
        if (const auto it = schema.find("minItems"); it != schema.end() && value.size() < it->get<std::size_t>()) return false;
        if (const auto it = schema.find("maxItems"); it != schema.end() && value.size() > it->get<std::size_t>()) return false;
        if (const auto items_it = schema.find("items"); items_it != schema.end()) {
            if (!std::ranges::all_of(value, [&](const Json& item) {
                    return schema_matches_impl(item, *items_it, depth + 1, depth_exceeded);
                }) || depth_exceeded) {
                return false;
            }
        }
    }
    if (value.is_object()) {
        if (const auto dep_it = schema.find("dependentRequired"); dep_it != schema.end()) {
            for (auto it = dep_it->begin(); it != dep_it->end(); ++it) {
                if (value.contains(it.key())) {
                    if (!std::ranges::all_of(it.value(), [&](const Json& key) {
                        return value.contains(key.get_ref<const std::string&>());
                    })) {
                        return false;
                    }
                }
            }
        }
        if (const auto req_it = schema.find("required"); req_it != schema.end() && req_it->is_array()) {
            if (!std::ranges::all_of(*req_it, [&](const Json& key) {
                return value.contains(key.get_ref<const std::string&>());
            })) {
                return false;
            }
        }
        const Json& properties = detail::object_or_empty(schema, "properties");
        const auto add_it = schema.find("additionalProperties");
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (const auto prop_it = properties.find(it.key()); prop_it != properties.end()) {
                if (!schema_matches_impl(it.value(), *prop_it, depth + 1, depth_exceeded) || depth_exceeded) return false;
            } else if (add_it != schema.end()) {
                if (*add_it == false || (add_it->is_object() &&
                    (!schema_matches_impl(it.value(), *add_it, depth + 1, depth_exceeded) || depth_exceeded))) {
                    return false;
                }
            }
        }
    }
    return true;
}
} // namespace detail

[[nodiscard]] inline bool schema_matches(const Json& value, const Json& schema, int depth = 0) {
    bool depth_exceeded = false;
    return detail::schema_matches_impl(value, schema, depth, depth_exceeded) && !depth_exceeded;
}

[[nodiscard]] inline std::string canonical_command_name(std::string_view raw) {
    const auto& commands = command_registry().at("commands");
    if (commands.contains(std::string(raw))) {
        return std::string(raw);
    }
    for (auto it = commands.begin(); it != commands.end(); ++it) {
        const Json& aliases = detail::array_or_empty(it.value(), "aliases");
        if (std::ranges::any_of(aliases, [&](const Json& alias) {
                return alias.is_string() && alias.get_ref<const std::string&>() == raw;
            })) {
            return it.key();
        }
    }
    return {};
}

[[nodiscard]] inline int command_timeout_seconds(std::string_view canonical_cmd, const Json& args) noexcept {
    if (detail::bool_or_false(args, "block") ||
        canonical_cmd == "session.wait" || canonical_cmd == "shellstead.wait" ||
        canonical_cmd == "msg.wait" ||
        (canonical_cmd == "msg.read" && detail::bool_or_false(args, "wait"))) {
        return 0;
    }
    if (canonical_cmd == "batch") {
        int timeout_ms = 60000;
        if (const auto it = args.find("timeoutMs"); it != args.end() && it->is_number_integer()) {
            timeout_ms = it->get<int>();
        }
        return std::clamp((timeout_ms + 999) / 1000 + 5, 10, 120);
    }
    if (canonical_cmd == "session.close" || canonical_cmd == "session.close.batch" ||
        canonical_cmd == "workspace.close" || canonical_cmd == "window.close" ||
        canonical_cmd == "restore.capture" || canonical_cmd == "shellstead.shutdown") {
        return 15;
    }
    if (const auto it = args.find("waitMs"); it != args.end() && it->is_number_integer()) {
        const int wait_ms = it->get<int>();
        if (wait_ms > 0) {
            return std::clamp((wait_ms + 999) / 1000 + 5, 5, 60);
        }
    }
    return 5;
}

[[nodiscard]] inline bool is_strictly_read_only_request(std::string_view canonical_cmd, const Json& args) {
    const auto& commands = command_registry().at("commands");
    const auto it = commands.find(std::string(canonical_cmd));
    if (it == commands.end()) return false;
    if (detail::bool_or_false(it.value(), "mutates")) return false;
    if (canonical_cmd == "msg.read" && detail::bool_or_false(args, "ack")) return false;
    return true;
}

[[nodiscard]] inline ValidationResult validate_request(const Json& request) {
    if (!request.is_object()) {
        return detail::validation_error("invalid request: expected object with string cmd", -32600);
    }
    const auto cmd_it = request.find("cmd");
    if (cmd_it == request.end() || !cmd_it->is_string()) {
        return detail::validation_error("invalid request: expected object with string cmd", -32600);
    }
    for (auto it = request.begin(); it != request.end(); ++it) {
        if (it.key() != "cmd" && it.key() != "target" && it.key() != "args" &&
            it.key() != "token" && it.key() != "paneToken" && it.key() != "keepAlive") {
            return detail::validation_error("invalid argument: " + it.key(), -32602);
        }
    }
    if (const auto pt = request.find("paneToken"); pt != request.end() && !pt->is_string()) {
        return detail::validation_error("invalid argument: paneToken", -32602);
    }
    if (const auto ka = request.find("keepAlive"); ka != request.end() && !ka->is_boolean()) {
        return detail::validation_error("invalid argument: keepAlive", -32602);
    }
    const std::string& raw = cmd_it->get_ref<const std::string&>();
    const auto& commands = command_registry().at("commands");
    std::string canonical = canonical_command_name(raw);
    if (canonical.empty()) {
        return detail::validation_error("unsupported command: " + raw, -32601);
    }
    auto invalid = [](std::string_view key) -> ValidationResult {
        return detail::validation_error("invalid argument: " + std::string(key), -32602);
    };
    const auto& spec = commands.at(canonical);
    const auto target_it = request.find("target");
    if (target_it != request.end() && (!target_it->is_string() || target_it->get_ref<const std::string&>().empty())) {
        return invalid("target");
    }
    const auto& target_spec = spec.at("target");
    if (detail::string_or_default(target_spec, "kind", "none") == "none" &&
        target_it != request.end() && target_it->get_ref<const std::string&>() != "active") {
        return invalid("target");
    }
    if (detail::bool_or_false(target_spec, "required") && target_it == request.end()) {
        return invalid("target");
    }
    const auto args_it = request.find("args");
    if (args_it != request.end() && !args_it->is_object()) {
        return invalid("args");
    }
    const Json& args = (args_it != request.end()) ? *args_it : detail::empty_json_object();
    const auto& definitions = spec.at("args");
    for (auto it = args.begin(); it != args.end(); ++it) {
        const auto def_it = definitions.find(it.key());
        if (def_it == definitions.end() || !schema_matches(it.value(), *def_it)) return invalid(it.key());
    }
    for (auto it = definitions.begin(); it != definitions.end(); ++it) {
        if (detail::bool_or_false(it.value(), "required") && !args.contains(it.key())) return invalid(it.key());
    }
    auto present_count = [&](const Json& group) {
        return std::ranges::count_if(group, [&](const Json& key) {
            return args.contains(key.get_ref<const std::string&>());
        });
    };
    for (const auto& group : detail::array_or_empty(spec, "exclusive")) {
        if (present_count(group) > 1) return invalid(group[1].get_ref<const std::string&>());
    }
    for (const auto& group : detail::array_or_empty(spec, "together")) {
        const auto count = present_count(group);
        if (count != 0 && std::cmp_not_equal(count, group.size())) return invalid(group[0].get_ref<const std::string&>());
    }
    for (const auto& group : detail::array_or_empty(spec, "exactlyOne")) {
        if (present_count(group) != 1) return invalid(group[0].get_ref<const std::string&>());
    }
    const Json& dependencies = detail::object_or_empty(spec, "requires");
    for (auto it = dependencies.begin(); it != dependencies.end(); ++it) {
        if (args.contains(it.key())) {
            if (!std::ranges::all_of(it.value(), [&](const Json& key) {
                return args.contains(key.get_ref<const std::string&>());
            })) {
                return invalid(it.key());
            }
        }
    }
    return ValidationResult(std::move(canonical));
}

[[nodiscard]] inline Json command_input_schema(const Json& spec) {
    Json schema = {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}, {"required", Json::array()}};
    for (auto it = spec.at("args").begin(); it != spec.at("args").end(); ++it) {
        auto prop = it.value();
        if (prop.value("required", false)) schema["required"].push_back(it.key());
        prop.erase("required");
        schema["properties"][it.key()] = std::move(prop);
    }
    const auto& target_spec = spec.at("target");
    if (detail::string_or_default(target_spec, "kind", "none") != "none") {
        schema["properties"]["target"] = {{"type", "string"}, {"minLength", 1}};
        if (detail::bool_or_false(target_spec, "required")) schema["required"].push_back("target");
    }
    Json constraints = Json::array();
    for (const auto& group : detail::array_or_empty(spec, "exclusive")) {
        for (std::size_t i = 0; i < group.size(); ++i) {
            for (std::size_t j = i + 1; j < group.size(); ++j) {
                constraints.push_back({{"not", {{"required", Json::array({group[i], group[j]})}}}});
            }
        }
    }
    for (const auto& group : detail::array_or_empty(spec, "exactlyOne")) {
        Json choices = Json::array();
        for (const auto& key : group) choices.push_back({{"required", Json::array({key})}});
        constraints.push_back({{"oneOf", std::move(choices)}});
    }
    Json dependencies = detail::object_or_empty(spec, "requires");
    for (const auto& group : detail::array_or_empty(spec, "together")) {
        for (const auto& key : group) {
            Json others = Json::array();
            for (const auto& other : group) {
                if (other != key) others.push_back(other);
            }
            dependencies[key.get_ref<const std::string&>()] = std::move(others);
        }
    }
    if (!constraints.empty()) schema["allOf"] = std::move(constraints);
    if (!dependencies.empty()) schema["dependentRequired"] = std::move(dependencies);
    return schema;
}

} // namespace shellstead
