#include "shellstead/layout.hpp"
#include "shellstead/overlay_text.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace shellstead {
namespace {
[[noreturn]] void invalid(std::string_view path, std::string_view detail) {
    throw std::runtime_error("invalid layout: " + std::string(path) + " " + std::string(detail));
}

const Json& field(const Json& object, std::string_view key, std::string_view path) {
    const auto found = object.find(key);
    if (found == object.end()) invalid(std::string(path) + "." + std::string(key), "is required");
    return *found;
}

void object(const Json& value, std::string_view path) {
    if (!value.is_object()) invalid(path, "must be an object");
}

const Json& array_field(const Json& value, std::string_view key, std::string_view path) {
    const auto& result = field(value, key, path);
    if (!result.is_array()) invalid(std::string(path) + "." + std::string(key), "must be an array");
    return result;
}

std::string string_field(const Json& value, std::string_view key, std::string_view path,
                         bool required = false) {
    const auto found = value.find(key);
    if (found == value.end()) {
        if (required) invalid(std::string(path) + "." + std::string(key), "is required");
        return {};
    }
    if (!found->is_string()) invalid(std::string(path) + "." + std::string(key), "must be a string");
    const auto& result = found->get_ref<const std::string&>();
    if (contains_nul(result)) invalid(std::string(path) + "." + std::string(key), "must not contain NUL bytes");
    if (result.size() > max_persisted_string_length) {
        invalid(std::string(path) + "." + std::string(key), "exceeds maximum length");
    }
    return result;
}

void hex_color_field(const Json& value, std::string_view key, std::string_view path) {
    const auto color = string_field(value, key, path);
    if (color.empty()) return;
    if (color.size() != 7 || color.front() != '#' ||
        !std::ranges::all_of(std::string_view(color).substr(1), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        })) {
        invalid(std::string(path) + "." + std::string(key), "must be a #RRGGBB hex color");
    }
}

void name_field(const Json& value, std::string_view path, bool required = false) {
    const auto name = string_field(value, "name", path, required);
    if (!required && !value.contains("name")) return;
    if (name.empty() || name.size() > 256 || contains_control_chars(name)) {
        invalid(std::string(path) + ".name", "must be nonempty, single-line text without control characters (max 256 bytes)");
    }
}

void bool_field(const Json& value, std::string_view key, std::string_view path) {
    const auto found = value.find(key);
    if (found != value.end() && !found->is_boolean()) invalid(std::string(path) + "." + std::string(key), "must be a boolean");
}

std::string index_path(std::string_view path, std::size_t index) {
    return std::string(path) + "[" + std::to_string(index) + "]";
}
} // namespace

void validate_layout(const Json& layout) {
    constexpr std::string_view root = "layout";
    object(layout, root);
    const auto& version = field(layout, "version", root);
    if (!version.is_number_integer() || version != 1) invalid("layout.version", "must be the supported integer version 1");
    if (layout.contains("restoreMode")) {
        const auto mode = string_field(layout, "restoreMode", root);
        if (mode != "layout" && mode != "commands") invalid("layout.restoreMode", "must be layout or commands");
    }
    if (const auto quick_it = layout.find("quick"); quick_it != layout.end()) {
        constexpr std::string_view quick_path = "layout.quick";
        object(*quick_it, quick_path);
        for (auto entry = quick_it->begin(); entry != quick_it->end(); ++entry) {
            const auto& key = entry.key();
            const auto path = std::string(quick_path) + "." + key;
            if (key == "widthPercent" || key == "heightPercent") {
                if (!entry.value().is_number_integer()) invalid(path, "must be an integer");
                const auto number = entry.value().get<std::int64_t>();
                const auto low = key == "widthPercent" ? 40 : 20;
                const auto high = key == "widthPercent" ? 100 : 90;
                if (number < low || number > high) invalid(path, "is out of range");
            } else if (key == "align") {
                if (!entry.value().is_string()) invalid(path, "must be a string");
                const auto& align = entry.value().get_ref<const std::string&>();
                if (align != "center" && align != "left" && align != "right") {
                    invalid(path, "must be center, left or right");
                }
            } else if (key == "pinned" || key == "autoHideOnBlur" || key == "followCursorScreen" ||
                       key == "closeToTray") {
                if (!entry.value().is_boolean()) invalid(path, "must be a boolean");
            } else if (key == "hotkey") {
                if (!entry.value().is_string()) invalid(path, "must be a string");
                const auto& hotkey = entry.value().get_ref<const std::string&>();
                if (hotkey.empty() || hotkey.size() > 64 || contains_control_chars(hotkey)) {
                    invalid(path, "must be 1..64 printable characters");
                }
            } else {
                invalid(path, "is not a supported quick preference");
            }
        }
    }
    const auto& windows = array_field(layout, "windows", root);
    if (windows.size() > 8) invalid("layout.windows", "exceeds the limit of 8 windows");
    if (const auto selected_window = layout.find("selectedWindow"); selected_window != layout.end()) {
        if (!selected_window->is_number_integer()) {
            invalid("layout.selectedWindow", "must be an integer window index");
        }
        const auto index = selected_window->get<std::int64_t>();
        if (index < 0 || static_cast<std::size_t>(index) >= windows.size()) {
            invalid("layout.selectedWindow", "must index an entry in layout.windows");
        }
    }
    std::set<std::string> all_ids;
    std::size_t session_count = 0;
    for (std::size_t wi = 0; wi < windows.size(); ++wi) {
        const auto& win = windows.at(wi);
        const auto win_path = index_path("layout.windows", wi);
        object(win, win_path);
        name_field(win, win_path);
        if (const auto ui_it = win.find("ui"); ui_it != win.end()) {
            const auto ui_path = win_path + ".ui";
            object(*ui_it, ui_path);
            if (const auto font_it = ui_it->find("fontSize"); font_it != ui_it->end()) {
                if (!font_it->is_number_integer()) invalid(ui_path + ".fontSize", "must be an integer between 6 and 72");
                const auto size = font_it->get<std::int64_t>();
                if (size < 6 || size > 72) invalid(ui_path + ".fontSize", "must be between 6 and 72");
            }
            if (ui_it->contains("theme")) {
                const auto theme = string_field(*ui_it, "theme", ui_path);
                if (theme != "dark" && theme != "light") invalid(ui_path + ".theme", "must be dark or light");
            }
        }
        std::set<std::string> window_ids;
        const auto& workspaces = array_field(win, "workspaces", win_path);
        if (workspaces.size() > 32) invalid(win_path + ".workspaces", "exceeds the limit of 32 workspaces per window");
        for (std::size_t si = 0; si < workspaces.size(); ++si) {
            const auto& space = workspaces.at(si);
            const auto space_path = index_path(win_path + ".workspaces", si);
            object(space, space_path);
            name_field(space, space_path, true);
            for (const char* key : {"flagged", "collapsed"}) bool_field(space, key, space_path);
            hex_color_field(space, "tint", space_path);
            for (const char* key : {"context", "info"}) std::ignore = string_field(space, key, space_path);
            const auto& sessions = array_field(space, "sessions", space_path);
            if (sessions.size() > 128 - session_count) invalid(space_path + ".sessions", "exceeds the total limit of 128 sessions");
            session_count += sessions.size();
            std::map<std::string, std::string, std::less<>> parents;
            for (std::size_t i = 0; i < sessions.size(); ++i) {
                const auto& session = sessions.at(i);
                const auto path = index_path(space_path + ".sessions", i);
                object(session, path);
                name_field(session, path);
                auto id = string_field(session, "id", path, true);
                if (id.empty()) invalid(path + ".id", "must not be empty");
                if (!all_ids.insert(id).second) invalid(path + ".id", "duplicates another session ID");
                window_ids.insert(id);
                parents.emplace(std::move(id), string_field(session, "parent", path));
                if (session.contains("cwd")) {
                    const auto cwd = string_field(session, "cwd", path);
                    std::error_code ec;
                    if (cwd.empty() || !std::filesystem::is_directory(fs_path(cwd), ec)) {
                        invalid(path + ".cwd", "must name an existing directory" + (ec ? ": " + ec.message() : ""));
                    }
                }
                for (const char* key : {"command", "splitCommand", "scratchCommand", "context", "info"}) {
                    std::ignore = string_field(session, key, path);
                }
                hex_color_field(session, "tint", path);
                for (const char* key : {"split", "splitVisible", "scratch", "flagged", "nameLocked"}) bool_field(session, key, path);
                if (session.contains("axis")) {
                    const auto axis = string_field(session, "axis", path);
                    if (axis != "vertical" && axis != "horizontal") invalid(path + ".axis", "must be vertical or horizontal");
                }
                if (session.contains("ratio")) {
                    const auto& ratio = session.at("ratio");
                    if (!ratio.is_number()) invalid(path + ".ratio", "must be a number between 0.05 and 0.95");
                    const double number = ratio.get<double>();
                    if (!std::isfinite(number) || number < .05 || number > .95) {
                        invalid(path + ".ratio", "must be finite and between 0.05 and 0.95");
                    }
                }
                // add_session consumes noSelect even though exported layouts do
                // not emit it; validate it before that shared creation path.
                bool_field(session, "noSelect", path);
            }
            for (std::size_t i = 0; i < sessions.size(); ++i) {
                const auto& session = sessions.at(i);
                const auto& id = session.at("id").get_ref<const std::string&>();
                const auto& parent = parents.at(id);
                if (parent.empty()) continue;
                const auto path = index_path(space_path + ".sessions", i) + ".parent";
                const auto found = parents.find(parent);
                if (found == parents.end()) invalid(path, "must reference a session in the same workspace");
                if (parent == id || !found->second.empty()) {
                    invalid(path, "must reference a root session (cycles and nested companions are not supported)");
                }
            }
        }
        if (win.contains("selected")) {
            const auto selected = string_field(win, "selected", win_path);
            if (!selected.empty() && !window_ids.contains(selected)) {
                invalid(win_path + ".selected", "must reference a session in the same window");
            }
        }
    }
}

Json read_layout(const std::filesystem::path& path) {
    const auto description = "layout file '" + fs_string(path) + "'";
    std::string contents;
    try {
        contents = read_regular_text(path, layout_file_limit);
    } catch (const std::runtime_error& err) {
        const std::string_view msg(err.what());
        if (msg == "overlay file cannot be opened" || msg == "overlay source must be a regular file") {
            throw std::runtime_error(description + " must be a regular file");
        }
        if (msg == "configuration file exceeds size limit") {
            throw std::runtime_error(description + " exceeds the 16 MiB limit");
        }
        throw std::runtime_error("cannot read " + description + ": " + err.what());
    }
    Json layout;
    try {
        layout = parse_json_bounded(contents, 64);
    } catch (const std::exception& error) {
        const std::string_view msg(error.what());
        if (msg.find("nesting depth") != std::string_view::npos) {
            invalid("layout", "exceeds the maximum JSON nesting depth of 64");
        }
        throw std::runtime_error("cannot parse " + description + ": " + error.what());
    }
    validate_layout(layout);
    return layout;
}
} // namespace shellstead
