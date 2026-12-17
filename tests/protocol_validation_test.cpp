#include "shellstead/protocol_schema.hpp"
#include <atomic>
#include <barrier>
#include <iostream>
#include <regex>
#include <thread>
#include <vector>

namespace {
using shellstead::Json;
bool valid_name(const std::string& name) {
    return shellstead::validate_request({{"cmd", "workspace.new"}, {"args", {{"name", name}}}}).has_value();
}
bool valid_color(const std::string& color) {
    return shellstead::validate_request({{"cmd", "session.status"}, {"target", "active"},
        {"args", {{"status", "active"}, {"color", color}}}}).has_value();
}
}
int main() {
    // Simultaneous first use matters: serial warmup hid the shared locale
    // cache accesses triggered by compiling a regex on each request.
    std::barrier start(8);
    std::atomic<unsigned> failures = 0;
    std::vector<std::jthread> workers;
    for (int worker = 0; worker < 8; ++worker) workers.emplace_back([&] {
        start.arrive_and_wait();
        for (int i = 0; i < 200; ++i) {
            if (!valid_name("valid λ") || valid_name("bad\nname") || valid_name("bad\rname") ||
                valid_name("bad\tname") || valid_name("") || !valid_color("#aB09fF") ||
                !valid_color("") || valid_color("#12345z") || valid_color("prefix#123456")) ++failures;
        }
    });
    workers.clear();
    // Preserve JSON Schema search semantics (not implicit full matching),
    // including schemas beyond the bounded compiled-pattern cache.
    for (int i = 0; i < 40; ++i) {
        const auto pattern = "marker-" + std::to_string(i) + "-end";
        const Json schema = {{"type", "string"}, {"pattern", pattern}};
        if (!shellstead::schema_matches("prefix " + pattern + " suffix", schema) ||
            shellstead::schema_matches("unrelated", schema)) ++failures;
    }
    // Cold compilation, shared hits and eviction must also be safe for future
    // schema patterns that do not use the three registry fast paths.
    for (int worker = 0; worker < 8; ++worker) workers.emplace_back([&, worker] {
        start.arrive_and_wait();
        for (int i = 0; i < 80; ++i) {
            const auto marker = "dynamic-" + std::to_string((i + worker) % 40) + "-end";
            const Json schema = {{"type", "string"}, {"pattern", "(" + marker + ")\\1"}};
            if (!shellstead::schema_matches("prefix " + marker + marker + " suffix", schema) ||
                shellstead::schema_matches(marker, schema)) ++failures;
        }
    });
    workers.clear();
    // Compare the optimized registry predicates with regex semantics across all
    // non-NUL bytes and line terminators; single-line identifiers explicitly forbid NUL.
    for (const auto* pattern : {"^[^\\r\\n\\t]+$", "^(#[0-9a-fA-F]{6})?$", "^[0-9]+$"}) {
        const std::regex original(pattern);
        std::vector<std::string> values = {"", "123", "#aB09fF", "#123456\n", "λ😀", "999\n"};
        for (int byte = 1; byte < 256; ++byte) {
            values.emplace_back(1, static_cast<char>(byte));
            values.push_back("before" + std::string(1, static_cast<char>(byte)) + "after");
        }
        for (const auto& value : values)
            if (shellstead::schema_pattern_matches(value, pattern) != std::regex_search(value, original)) ++failures;
        if (shellstead::schema_pattern_matches(std::string(1, '\0'), pattern)) ++failures;
        if (shellstead::schema_pattern_matches(std::string("before\0after", 12), pattern)) ++failures;
    }
    if (shellstead::schema_pattern_matches("text", "[")) ++failures;
    if (shellstead::validate_request({{"cmd", "session.rename"}, {"target", "active"}, {"args", {{"name", std::string("a\0b", 3)}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "window.new"}, {"args", {{"name", std::string("w\0x", 3)}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "workspace.new"}, {"args", {{"name", std::string("bad\x1b]0;title")}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "workspace.new"}, {"args", {{"name", std::string("bad\x7f")}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "msg.send"}, {"target", "active"},
        {"args", {{"text", "hi"}, {"fromSession", std::string(257, 'x')}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "msg.ack"}, {"target", "active"},
        {"args", {{"upTo", 5}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "msg.ack"}, {"target", "active"},
        {"args", {{"ids", Json::array({"a"})}, {"upTo", 5}, {"expectedGeneration", 1}}}}).has_value()) ++failures;
    if (!shellstead::validate_request({{"cmd", "msg.ack"}, {"target", "active"},
        {"args", {{"upTo", 5}, {"expectedGeneration", 1}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "session.text"}, {"target", "active"},
        {"args", {{"lines", 5}, {"sinceLine", 1}}}}).has_value()) ++failures;
    if (shellstead::validate_request({{"cmd", "workspace.filter"}, {"target", "active"},
        {"args", {{"query", std::string(1025, 'q')}}}}).has_value()) ++failures;
    if (!shellstead::validate_request({{"cmd", "workspace.filter"}, {"target", "active"}, {"args", {{"query", ""}}}}).has_value()) ++failures;
    bool depth_rejected = false;
    try {
        (void)shellstead::parse_json_bounded(std::string(66, '[') + std::string(66, ']'));
    } catch (const std::exception&) {
        depth_rejected = true;
    }
    if (!depth_rejected) ++failures;
    const Json umax = Json::parse("18446744073709551615");
    if (shellstead::schema_matches(umax, Json{{"type", "integer"}, {"minimum", -100}, {"maximum", 100}})) ++failures;
    if (shellstead::schema_matches(umax, Json{{"type", "integer"}, {"const", -1}})) ++failures;
    if (shellstead::schema_matches(umax, Json{{"type", "integer"}, {"enum", {-1}}})) ++failures;
    if (!shellstead::schema_matches(umax, Json{{"type", "integer"}, {"minimum", 0}})) ++failures;
    Json deep_not = false;
    for (int d = 0; d <= shellstead::max_json_depth + 2; ++d) deep_not = Json{{"not", std::move(deep_not)}};
    if (shellstead::schema_matches(1, deep_not)) ++failures;
    if (failures) { std::cerr << failures << " validation failures\n"; return 1; }
    std::cout << "PASS: concurrent cold validation, name/color rejection and pattern search semantics\n";
}
