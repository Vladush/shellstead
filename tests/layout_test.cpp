#include "shellstead/layout.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using shellstead::Json;
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Operation> void rejects(Operation operation, const std::string& diagnostic) {
    try { operation(); }
    catch (const std::runtime_error& error) {
        require(std::string(error.what()).find(diagnostic) != std::string::npos,
            "expected diagnostic '" + diagnostic + "', got: " + error.what());
        return;
    }
    throw std::runtime_error("expected rejection: " + diagnostic);
}
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("shellstead-layout-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TemporaryDirectory() { require(std::filesystem::create_directory(path), "create fixture directory"); }
    ~TemporaryDirectory() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;
};
Json& sessions(Json& layout) { return layout["windows"][0]["workspaces"][0]["sessions"]; }
Json sample(const std::filesystem::path& cwd) {
    return {{"version", 1}, {"restoreMode", "layout"}, {"windows", Json::array({
        {{"name", "test window"}, {"workspaces", Json::array({
            {{"name", "default"}, {"sessions", Json::array({
                {{"id", "root"}, {"name", "shell"}, {"cwd", shellstead::fs_string(cwd)},
                    {"parent", ""}, {"command", "printf ready"}, {"split", true}, {"splitVisible", false},
                    {"splitCommand", "printf split"}, {"axis", "horizontal"}, {"ratio", .5},
                    {"scratch", true}, {"scratchCommand", "printf scratch"}},
                {{"id", "companion"}, {"parent", "root"}, {"cwd", shellstead::fs_string(cwd)}}
            })}}
        })}}
    })}};
}
void write(const std::filesystem::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary); stream << text;
    require(bool(stream), "write fixture");
}
void schema_tests(const std::filesystem::path& cwd) {
    auto good = sample(cwd);
    shellstead::validate_layout(good);
    auto copy = good;
    shellstead::validate_layout(copy);
    require(copy == good, "validation must not mutate the document");
    auto bad = [&](auto mutate, const std::string& diagnostic) {
        auto layout = good; mutate(layout);
        rejects([&] { shellstead::validate_layout(layout); }, diagnostic);
    };
    bad([](auto& j) { j = Json::array(); }, "layout must be an object");
    bad([](auto& j) { j.erase("version"); }, "layout.version is required");
    for (auto version : {Json(0), Json(2), Json(1.0), Json("1"), Json(true), Json(nullptr)})
        bad([&](auto& j) { j["version"] = version; }, "layout.version");
    bad([](auto& j) { j.erase("windows"); }, "layout.windows is required");
    bad([](auto& j) { j["windows"] = Json::object(); }, "layout.windows must be an array");
    bad([](auto& j) { j["windows"][0] = 3; }, "windows[0] must be an object");
    bad([](auto& j) { j["windows"][0].erase("workspaces"); }, "workspaces is required");
    bad([](auto& j) { j["windows"][0]["workspaces"] = "wrong"; }, "workspaces must be an array");
    bad([](auto& j) { j["windows"][0]["workspaces"][0] = nullptr; }, "workspaces[0] must be an object");
    bad([](auto& j) { j["windows"][0]["workspaces"][0].erase("name"); }, "name is required");
    bad([](auto& j) { j["windows"][0]["workspaces"][0].erase("sessions"); }, "sessions is required");
    bad([](auto& j) { sessions(j) = "wrong"; }, "sessions must be an array");
    bad([](auto& j) { sessions(j)[1] = false; }, "sessions[1] must be an object");
    bad([](auto& j) { sessions(j)[1].erase("id"); }, "sessions[1].id is required");
    bad([](auto& j) { sessions(j)[1]["id"] = ""; }, "id must not be empty");
    bad([](auto& j) { sessions(j)[1]["id"] = "root"; }, "duplicates another session ID");
    bad([](auto& j) { sessions(j)[1]["id"] = 7; }, "id must be a string");
    bad([](auto& j) { sessions(j)[1]["parent"] = "missing"; }, "parent must reference a session in the same workspace");
    bad([](auto& j) { sessions(j)[1]["parent"] = "companion"; }, "must reference a root session");
    bad([](auto& j) { sessions(j)[0]["parent"] = "companion"; }, "must reference a root session");
    bad([](auto& j) { sessions(j).push_back({{"id", "grandchild"}, {"parent", "companion"}}); }, "must reference a root session");
    bad([](auto& j) { j["windows"][0]["workspaces"].push_back({{"name", "other"}, {"sessions", Json::array({{{"id", "elsewhere"}, {"parent", "root"}}})}}); }, "same workspace");
    bad([](auto& j) { j["windows"][0]["workspaces"].push_back({{"name", "other"}, {"sessions", Json::array({{{"id", "root"}}})}}); }, "duplicates another session ID");
    bad([&](auto& j) { sessions(j)[1]["cwd"] = shellstead::fs_string(cwd / "missing"); }, "sessions[1].cwd must name an existing directory");
    bad([](auto& j) { sessions(j)[1]["cwd"] = ""; }, "cwd must name an existing directory");
    for (const std::string& key : std::vector<std::string>{"name", "cwd", "parent", "command", "splitCommand", "scratchCommand", "axis", "tint", "context", "info"})
        bad([&](Json& j) { sessions(j)[1][key] = Json::array(); }, key + " must be a string");
    for (const std::string& key : std::vector<std::string>{"split", "splitVisible", "scratch", "noSelect", "flagged"})
        bad([&](Json& j) { sessions(j)[1][key] = 1; }, key + " must be a boolean");
    for (const std::string& key : std::vector<std::string>{"tint", "context", "info"})
        bad([&](Json& j) { j["windows"][0]["workspaces"][0][key] = 42; }, key + " must be a string");
    for (const std::string& key : std::vector<std::string>{"flagged", "collapsed"})
        bad([&](Json& j) { j["windows"][0]["workspaces"][0][key] = "yes"; }, key + " must be a boolean");
    for (const std::string& name : std::vector<std::string>{"", "line\nbreak", "line\rbreak", "tab\tbreak", std::string(257, 'x')})
        bad([&](auto& j) { sessions(j)[1]["name"] = name; }, "name must be nonempty, single-line");
    bad([](auto& j) { sessions(j)[1]["command"] = std::string("bad\0command", 11); }, "must not contain NUL bytes");
    bad([](auto& j) { sessions(j)[1]["info"] = std::string(shellstead::max_persisted_string_length + 1, 'a'); }, "exceeds maximum length");
    bad([](auto& j) { j["windows"][0]["workspaces"][0]["tint"] = "not-a-color"; }, "must be a #RRGGBB hex color");
    bad([](auto& j) { sessions(j)[1]["tint"] = "#12345z"; }, "must be a #RRGGBB hex color");
    for (auto ratio : {Json("0.5"), Json(nullptr), Json(false), Json(.049), Json(.951),
                       Json(std::numeric_limits<double>::infinity()), Json(std::numeric_limits<double>::quiet_NaN())})
        bad([&](auto& j) { sessions(j)[1]["ratio"] = ratio; }, ".ratio must be");
    bad([](auto& j) { sessions(j)[1]["axis"] = "diagonal"; }, "axis must be vertical or horizontal");
    bad([](auto& j) { j["restoreMode"] = "live"; }, "restoreMode must be layout or commands");
    bad([](auto& j) { j["restoreMode"] = 1; }, "restoreMode must be a string");
    for (auto sw : {Json(-1), Json(1), Json("0"), Json(true), Json(0.5)})
        bad([&](auto& j) { j["selectedWindow"] = sw; }, "layout.selectedWindow");
    bad([](auto& j) { j["windows"][0]["selected"] = 123; }, "windows[0].selected must be a string");
    bad([](auto& j) { j["windows"][0]["selected"] = "missing"; }, "windows[0].selected must reference a session in the same window");
    bad([](auto& j) { j["windows"][0]["ui"] = "dark"; }, "windows[0].ui must be an object");
    for (auto font : {Json(5), Json(73), Json("14"), Json(14.5), Json(false)})
        bad([&](auto& j) { j["windows"][0]["ui"] = {{"fontSize", font}}; }, "windows[0].ui.fontSize");
    for (auto theme : {Json("solarized"), Json(1), Json(false)})
        bad([&](auto& j) { j["windows"][0]["ui"] = {{"theme", theme}}; }, "windows[0].ui.theme");

    // Empty trees and omitted default fields remain valid v1 inputs.
    shellstead::validate_layout({{"version", 1}, {"windows", Json::array()}});
    rejects([] { shellstead::validate_layout({{"version", 1}, {"selectedWindow", 0}, {"windows", Json::array()}}); },
            "layout.selectedWindow");
    shellstead::validate_layout({{"version", 1}, {"windows", Json::array({{{"workspaces", Json::array()}}})}});
    auto minimal = good;
    minimal.erase("restoreMode"); minimal["windows"][0].erase("name");
    sessions(minimal) = Json::array({{{"id", "minimal"}}});
    minimal["futureMetadata"] = {{"accepted", true}};
    shellstead::validate_layout(minimal);
    good["selectedWindow"] = 0;
    good["restoreMode"] = "commands";
    good["windows"][0]["selected"] = "root";
    good["windows"][0]["ui"] = {{"fontSize", 18}, {"theme", "light"}};
    good["windows"][0]["workspaces"][0]["flagged"] = true;
    good["windows"][0]["workspaces"][0]["collapsed"] = true;
    good["windows"][0]["workspaces"][0]["tint"] = "#123456";
    good["windows"][0]["workspaces"][0]["context"] = "review workspace";
    good["windows"][0]["workspaces"][0]["info"] = "extra details";
    sessions(good)[0]["ratio"] = .05;
    sessions(good)[0]["flagged"] = true;
    sessions(good)[0]["tint"] = "#654321";
    sessions(good)[0]["context"] = "review session";
    sessions(good)[0]["info"] = "session details";
    sessions(good)[1]["ratio"] = .95; sessions(good)[1]["name"] = std::string(256, 'x');
    shellstead::validate_layout(good);
}
void limit_tests(const std::filesystem::path& cwd) {
    auto layout = sample(cwd);
    layout["windows"] = Json::array();
    for (int i = 0; i < 8; ++i) layout["windows"].push_back({{"workspaces", Json::array()}});
    shellstead::validate_layout(layout);
    layout["windows"].push_back({{"workspaces", Json::array()}});
    rejects([&] { shellstead::validate_layout(layout); }, "limit of 8 windows");
    layout = sample(cwd); auto& workspaces = layout["windows"][0]["workspaces"];
    workspaces = Json::array();
    for (int i = 0; i < 32; ++i) workspaces.push_back({{"name", "workspace"}, {"sessions", Json::array()}});
    shellstead::validate_layout(layout);
    workspaces.push_back({{"name", "extra"}, {"sessions", Json::array()}});
    rejects([&] { shellstead::validate_layout(layout); }, "limit of 32 workspaces per window");
    layout = sample(cwd); sessions(layout) = Json::array();
    for (int i = 0; i < 128; ++i) sessions(layout).push_back({{"id", std::to_string(i)}});
    shellstead::validate_layout(layout);
    layout["windows"].push_back({{"workspaces", Json::array({{{"name", "last"}, {"sessions", Json::array({{{"id", "129"}}})}}})}});
    rejects([&] { shellstead::validate_layout(layout); }, "total limit of 128 sessions");
}
void file_tests(const std::filesystem::path& directory) {
    const auto path = directory / "layout.json";
    const auto good = sample(directory);
    const auto bytes = good.dump(2) + "\n";
    write(path, bytes);
    require(shellstead::read_layout(path) == good, "read and validate complete v1 file");
    auto invalid = good; sessions(invalid)[1]["cwd"] = shellstead::fs_string(directory / "missing");
    const auto invalid_bytes = invalid.dump(2) + "\n"; write(path, invalid_bytes);
    rejects([&] { shellstead::read_layout(path); }, "sessions[1].cwd");
    std::ifstream unchanged(path, std::ios::binary);
    require(std::string(std::istreambuf_iterator<char>(unchanged), {}) == invalid_bytes, "failed read preserves source bytes");
    write(path, "{\"version\":1,");
    rejects([&] { shellstead::read_layout(path); }, "cannot parse layout file");
    write(path, std::string(66, '[') + std::string(66, ']'));
    rejects([&] { shellstead::read_layout(path); }, "maximum JSON nesting depth");
    write(path, std::string(shellstead::layout_file_limit + 1, ' '));
    rejects([&] { shellstead::read_layout(path); }, "exceeds the 16 MiB limit");
    rejects([&] { shellstead::read_layout(directory); }, "must be a regular file");
    rejects([&] { shellstead::read_layout(directory / "absent"); }, "must be a regular file");
}
}
int main() {
    try {
        TemporaryDirectory temporary;
        schema_tests(temporary.path); limit_tests(temporary.path); file_tests(temporary.path);
        std::cout << "layout: schema, defaults, late failures, references, limits and bounded reads passed\n";
    } catch (const std::exception& error) {
        std::cerr << "layout test: " << error.what() << '\n'; return EXIT_FAILURE;
    }
}
