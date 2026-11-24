#pragma once
#include "shellstead/protocol_registry.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <regex>
#include <string_view>
#include <utility>

namespace shellstead {
struct ValidationResult {
    bool ok = true;
    std::string canonical_cmd, error;
    int code = 0;
};

// The registry uses a deliberately small, recursively checked JSON Schema subset.
inline bool schema_pattern_matches(std::string_view text, std::string_view pattern) {
    if (pattern == "^[^\\r\\n\\t]+$") {
        return !text.empty() && !contains_nul(text) && text.find_first_of("\r\n\t") == std::string_view::npos;
    }
    if (pattern == "^(#[0-9a-fA-F]{6})?$") {
        if (text.empty()) return true;
        if (text.size() != 7 || text.front() != '#') return false;
        const auto hex = text.substr(1);
        return std::all_of(hex.begin(), hex.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        });
    }
    if (pattern == "^[0-9]+$") {
        return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) {
            return c >= '0' && c <= '9';
        });
    }

    static std::mutex cache_mutex;
    static std::deque<std::pair<std::string, std::regex>> regex_cache;

    std::regex compiled;
    {
        std::scoped_lock lock(cache_mutex);
        auto it = std::find_if(regex_cache.begin(), regex_cache.end(), [&](const auto& pair) {
            return pair.first == pattern;
        });
        if (it != regex_cache.end()) {
            compiled = it->second;
        } else {
            try {
                compiled = std::regex(std::string(pattern));
                if (regex_cache.size() >= 16) {
                    regex_cache.pop_front();
                }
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

inline bool schema_matches(const Json& value, const Json& schema, int depth = 0) {
    if (depth > max_json_depth) return false;
    if (schema.is_boolean()) return schema.get<bool>();
    if (schema.contains("not") && schema_matches(value, schema.at("not"), depth + 1)) return false;
    if (schema.contains("allOf")) for (const auto& branch : schema.at("allOf")) if (!schema_matches(value, branch, depth + 1)) return false;
    for (const auto* keyword : {"anyOf", "oneOf"}) if (schema.contains(keyword)) {
        int matches = 0;
        for (const auto& branch : schema.at(keyword)) matches += schema_matches(value, branch, depth + 1);
        if (std::string_view(keyword) == "oneOf" ? matches != 1 : matches == 0) return false;
    }
    auto matches_type = [&](const std::string& type) {
        if (type == "string") return value.is_string();
        if (type == "integer") return value.is_number_integer();
        if (type == "number") return value.is_number() && std::isfinite(value.get<double>());
        if (type == "boolean") return value.is_boolean();
        if (type == "array") return value.is_array();
        if (type == "object") return value.is_object();
        if (type == "null") return value.is_null();
        return false;
    };
    if (schema.contains("type")) {
        const auto& type = schema.at("type");
        if (type.is_string() && !matches_type(type.get<std::string>())) return false;
        if (type.is_array() && std::none_of(type.begin(), type.end(), [&](const auto& t) { return matches_type(t.template get<std::string>()); })) return false;
    }
    if (schema.contains("enum") && std::find(schema["enum"].begin(), schema["enum"].end(), value) == schema["enum"].end()) return false;
    if (schema.contains("const") && value != schema["const"]) return false;
    if (value.is_number()) {
        if (schema.contains("minimum") && value < schema["minimum"]) return false;
        if (schema.contains("maximum") && value > schema["maximum"]) return false;
    }
    if (value.is_string()) {
        const auto& text = value.get_ref<const std::string&>();
        if (schema.contains("minLength") && text.size() < schema["minLength"].get<std::size_t>()) return false;
        if (schema.contains("maxLength") && text.size() > schema["maxLength"].get<std::size_t>()) return false;
        if (schema.contains("pattern") && !schema_pattern_matches(text, schema["pattern"].get<std::string>())) return false;
    }
    if (value.is_array()) {
        if (schema.contains("minItems") && value.size() < schema["minItems"].get<std::size_t>()) return false;
        if (schema.contains("maxItems") && value.size() > schema["maxItems"].get<std::size_t>()) return false;
        for (const auto& item : value) if (schema.contains("items") && !schema_matches(item, schema["items"], depth + 1)) return false;
    }
    if (value.is_object()) {
        if (schema.contains("dependentRequired")) for (auto it = schema.at("dependentRequired").begin(); it != schema.at("dependentRequired").end(); ++it)
            if (value.contains(it.key())) for (const auto& key : it.value()) if (!value.contains(key.get<std::string>())) return false;
        if (schema.contains("required") && schema["required"].is_array())
            for (const auto& key : schema["required"]) if (!value.contains(key.get<std::string>())) return false;
        const auto properties = schema.value("properties", Json::object());
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (properties.contains(it.key())) {
                if (!schema_matches(it.value(), properties.at(it.key()), depth + 1)) return false;
            } else if (schema.contains("additionalProperties")) {
                const auto& additional = schema["additionalProperties"];
                if (additional == false || (additional.is_object() && !schema_matches(it.value(), additional, depth + 1))) return false;
            }
        }
    }
    return true;
}
inline ValidationResult validate_request(const Json& request) {
    if (!request.is_object() || !request.contains("cmd") || !request["cmd"].is_string())
        return {false, {}, "invalid request: expected object with string cmd", -32600};
    for (auto it = request.begin(); it != request.end(); ++it)
        if (it.key() != "cmd" && it.key() != "target" && it.key() != "args" && it.key() != "token")
            return {false, {}, "invalid argument: " + it.key(), -32602};
    const auto raw = request["cmd"].get<std::string>();
    const auto& commands = command_registry().at("commands");
    auto canonical = commands.contains(raw) ? raw : std::string{};
    if (canonical.empty()) for (auto it = commands.begin(); it != commands.end(); ++it)
        for (const auto& alias : it.value().value("aliases", Json::array())) if (alias == raw) canonical = it.key();
    if (canonical.empty()) return {false, {}, "unsupported command: " + raw, -32601};
    auto invalid = [&](const std::string& key) -> ValidationResult { return {false, canonical, "invalid argument: " + key, -32602}; };
    const auto& spec = commands.at(canonical);
    if (request.contains("target") && (!request["target"].is_string() || request["target"].get_ref<const std::string&>().empty())) return invalid("target");
    if (spec.at("target").value("kind", "none") == "none" && request.contains("target") && request.at("target") != "active") return invalid("target");
    if (spec.at("target").value("required", false) && !request.contains("target")) return invalid("target");
    if (request.contains("args") && !request["args"].is_object()) return invalid("args");
    const auto args = request.value("args", Json::object());
    const auto& definitions = spec.at("args");
    for (auto it = args.begin(); it != args.end(); ++it)
        if (!definitions.contains(it.key()) || !schema_matches(it.value(), definitions.at(it.key()))) return invalid(it.key());
    for (auto it = definitions.begin(); it != definitions.end(); ++it)
        if (it.value().value("required", false) && !args.contains(it.key())) return invalid(it.key());
    for (const auto& group : spec.value("exclusive", Json::array())) {
        int count = 0; for (const auto& key : group) count += args.contains(key.get<std::string>());
        if (count > 1) return invalid(group[1].get<std::string>());
    }
    for (const auto& group : spec.value("together", Json::array())) {
        int count = 0; for (const auto& key : group) count += args.contains(key.get<std::string>());
        if (count != 0 && std::cmp_not_equal(count, group.size())) return invalid(group[0].get<std::string>());
    }
    for (const auto& group : spec.value("exactlyOne", Json::array())) {
        int count = 0; for (const auto& key : group) count += args.contains(key.get<std::string>());
        if (count != 1) return invalid(group[0].get<std::string>());
    }
    const auto dependencies = spec.value("requires", Json::object());
    for (auto it = dependencies.begin(); it != dependencies.end(); ++it) if (args.contains(it.key()))
        for (const auto& key : it.value()) if (!args.contains(key.get<std::string>())) return invalid(it.key());
    return {true, canonical, {}, 0};
}
inline Json command_input_schema(const Json& spec) {
    Json schema = {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}, {"required", Json::array()}};
    for (auto it = spec.at("args").begin(); it != spec.at("args").end(); ++it) {
        auto prop = it.value();
        if (prop.value("required", false)) schema["required"].push_back(it.key());
        prop.erase("required"); schema["properties"][it.key()] = std::move(prop);
    }
    if (spec.at("target").value("kind", "none") != "none") {
        schema["properties"]["target"] = {{"type", "string"}, {"minLength", 1}};
        if (spec.at("target").value("required", false)) schema["required"].push_back("target");
    }
    Json constraints = Json::array();
    for (const auto& group : spec.value("exclusive", Json::array()))
        for (std::size_t i = 0; i < group.size(); ++i) for (std::size_t j = i + 1; j < group.size(); ++j)
            constraints.push_back({{"not", {{"required", Json::array({group[i], group[j]})}}}});
    for (const auto& group : spec.value("exactlyOne", Json::array())) {
        Json choices = Json::array(); for (const auto& key : group) choices.push_back({{"required", Json::array({key})}});
        constraints.push_back({{"oneOf", choices}});
    }
    Json dependencies = spec.value("requires", Json::object());
    for (const auto& group : spec.value("together", Json::array())) for (const auto& key : group) {
        Json others = Json::array(); for (const auto& other : group) if (other != key) others.push_back(other);
        dependencies[key.get<std::string>()] = others;
    }
    if (!constraints.empty()) schema["allOf"] = constraints;
    if (!dependencies.empty()) schema["dependentRequired"] = dependencies;
    return schema;
}
}
