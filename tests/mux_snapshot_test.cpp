#include "shellstead/mux.hpp"
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("ss-snapshot-" + uuid());
    TemporaryDirectory() { std::filesystem::create_directory(path); }
    ~TemporaryDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;
};
struct Fixture {
    TemporaryDirectory temporary;
    MuxState state;
    std::string client, session, pane;
    [[nodiscard]] MuxOptions options() const {
        MuxOptions value; value.cwd = fs_string(temporary.path); value.socket = fs_string(temporary.path / "unused.sock"); value.child_endpoint = value.socket;
#ifdef _WIN32
        auto shell = environment_value("COMSPEC"); value.shell = {shell.empty() ? "cmd.exe" : shell, "/D", "/Q"};
#else
        value.shell = {"/bin/sh", "-i"};
#endif
        return value;
    }
    Fixture() : state(options()) {
        state.start(); client = call("shellstead.attach").at("client");
        const auto node = snapshot().at("tree").at("workspaces")[0].at("sessions")[0];
        session = node.at("id"); pane = node.at("surfaces")[0].at("paneID");
    }
    Json call(const std::string& cmd, Json args = Json::object(), const std::string& target = "active", bool ok = true) {
        if (args.is_null()) args = Json::object();
        auto reply = state.dispatch({{"cmd", cmd}, {"args", std::move(args)}, {"target", target}});
        if (reply.completion.valid()) require(reply.completion.wait_for(5s) == std::future_status::ready, "snapshot test response deadline");
        auto value = reply.completion.valid() ? reply.completion.get() : reply.response;
        if (value.value("ok", false) != ok) throw std::runtime_error(cmd + ": " + value.dump());
        return ok ? value.at("result") : value;
    }
    Json snapshot(Json since = nullptr, Json frames = Json::array(), std::string viewer = {},
                  std::string frame_format = {}) {
        Json args = {{"client", viewer.empty() ? client : viewer}, {"frames", frames}};
        if (!since.is_null()) args["sinceRevision"] = since;
        if (!frame_format.empty()) args["frameFormat"] = std::move(frame_format);
        return call("shellstead.snapshot", std::move(args));
    }
};
Json decode_runs_row(const Json& row, std::size_t cols, std::uint32_t defaultFg, std::uint32_t defaultBg) {
    std::vector<Json> out(cols, Json::array({"", defaultFg, defaultBg, 0, 0}));
    std::size_t x = 0;
    for (const auto& item : row.at("runs")) {
        if (x >= cols) break;
        if (item.at(0).is_string()) {
            const auto text = item.at(0).get<std::string>();
            if (item.size() == 1 || item.size() == 4) {
                const auto fg = item.size() == 4 ? item.at(1).get<std::uint32_t>() : defaultFg;
                const auto bg = item.size() == 4 ? item.at(2).get<std::uint32_t>() : defaultBg;
                const auto flags = item.size() == 4 ? item.at(3).get<int>() : 0;
                for (const char ch : text) {
                    if (x >= cols) break;
                    out[x++] = Json::array({std::string(1, ch), fg, bg, flags, 0});
                }
            } else if (item.size() >= 5) {
                out[x++] = Json::array({text, item.at(1), item.at(2), item.at(3), item.at(4)});
            }
        } else {
            const auto count = item.at(0).get<std::size_t>();
            std::string text;
            std::uint32_t fg = defaultFg;
            std::uint32_t bg = defaultBg;
            int flags = 0;
            int wide = 0;
            if (item.size() == 2) {
                text = item.at(1).get<std::string>();
            } else if (item.size() >= 5) {
                if (item.at(1).is_string()) {
                    text = item.at(1).get<std::string>();
                    fg = item.at(2).get<std::uint32_t>();
                    bg = item.at(3).get<std::uint32_t>();
                    flags = item.at(4).get<int>();
                    if (item.size() >= 6) wide = item.at(5).get<int>();
                } else {
                    fg = item.at(1).get<std::uint32_t>();
                    bg = item.at(2).get<std::uint32_t>();
                    flags = item.at(3).get<int>();
                    wide = item.at(4).get<int>();
                }
            }
            for (std::size_t i = 0; i < count && x < cols; ++i) {
                out[x++] = Json::array({text, fg, bg, flags, wide});
            }
        }
    }
    return Json(out);
}
void metadata_contract() {
    Fixture f;
    const auto capabilities = f.call("version").at("capabilities");
    require(std::find(capabilities.begin(), capabilities.end(), "snapshot-metadata-cursor") != capabilities.end(), "capability advertised");
    require(std::find(capabilities.begin(), capabilities.end(), "snapshot-frame-runs") != capabilities.end(), "snapshot-frame-runs capability advertised");
    auto legacy = f.snapshot();
    require(legacy.contains("tree") && legacy.contains("dialogs") && !legacy.contains("metadataIncluded"), "legacy shape preserved");
    auto full = f.snapshot(0); const auto revision = full.at("revision");
    require(full.at("metadataIncluded") && full.at("tree") == legacy.at("tree"), "explicit full bootstrap");
    auto unchanged = f.snapshot(revision);
    require(unchanged == Json({{"revision", revision}, {"window", full.at("window")}, {"metadataIncluded", false}, {"frames", Json::array()}}), "unchanged payload contains no metadata");
    require(f.snapshot(1).at("metadataIncluded"), "stale cursor requests full metadata");
    require(f.snapshot(revision.get<std::uint64_t>() + 1000).at("metadataIncluded"), "future cursor requests full metadata");
    auto other = f.call("shellstead.attach").at("client").get<std::string>();
    require(f.snapshot(revision, Json::array(), other).at("metadataIncluded"), "new lease cannot claim an unknown current revision");
    require(!f.snapshot(revision, Json::array(), other).at("metadataIncluded").get<bool>(), "second lease can reuse its own known revision");
    f.call("shellstead.detach", {}, other);
    f.call("shellstead.snapshot", {{"client", other}, {"sinceRevision", revision}}, "active", false);
    require(f.snapshot().contains("tree"), "legacy remains full after cursor opt-in");
    for (const auto& invalid : Json::array({-1, 1.5, "1", true, nullptr}))
        require(f.call("shellstead.snapshot", {{"client", f.client}, {"sinceRevision", invalid}}, "active", false).at("code") == -32602, "invalid metadata cursor rejected");

    auto changed = [&](auto action, auto check) {
        const auto before = f.snapshot(0).at("revision"); action();
        const auto after = f.snapshot(before);
        require(after.at("metadataIncluded") && after.at("revision") > before, "mutation advances metadata revision"); check(after);
        require(!f.snapshot(after.at("revision")).at("metadataIncluded").get<bool>(), "changed metadata is reusable");
    };
    changed([&] { f.call("session.rename", {{"name", "cursor-test"}}, f.session); }, [&](const Json& data) {
        require(data.at("tree").at("workspaces")[0].at("sessions")[0].at("name") == "cursor-test", "renamed metadata retained");
    });
    changed([&] { f.call("font.inc"); }, [&](const Json& data) { require(data.at("ui").at("fontSize") == 15, "UI invalidation"); });
    changed([&] { f.call("notify", {{"title", "fixture"}, {"message", "cursor"}}); }, [&](const Json& data) { require(data.at("notifications").size() == 1, "notification invalidation"); });
    std::string dialog;
    changed([&] { dialog = f.call("ask.open", {{"title", "fixture"}}).at("id"); }, [&](const Json& data) { require(data.at("dialogs").size() == 1, "dialog open invalidation"); });
    changed([&] { f.call("ask.cancel", {}, dialog); }, [&](const Json& data) { require(data.at("dialogs").empty(), "dialog close invalidation"); });
    changed([&] { f.call("session.overlay.open", {{"text", "metadata content"}}, f.session); }, [&](const Json& data) {
        require(data.at("tree").at("workspaces")[0].at("sessions")[0].at("overlays")[0].at("content") == "metadata content", "overlay content invalidation");
    });
    changed([&] { f.call("session.overlay.close", {}, f.session); }, [&](const Json& data) {
        require(data.at("tree").at("workspaces")[0].at("sessions")[0].at("overlays").empty(), "overlay retirement invalidation");
    });
    std::cout << "PASS: legacy, bootstrap, stale/future/unknown lease cursors and metadata invalidation\n";
}
void independent_frames() {
    Fixture f;
    const auto first = f.snapshot(0, Json::array({{{"id", f.pane}}}));
    const auto& metadata = first.at("revision"); auto frame = first.at("frames")[0];
    const auto first_frame = frame.at("revision");
    require(frame.at("full"), "initial frame complete");
    f.call("shellstead.input", {{"text", "echo SNAPSHOT_FRAME_CURSOR\r"}}, f.pane);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    for (;;) {
        auto next = f.snapshot(metadata, Json::array({{{"id", f.pane}, {"since", first_frame}}}));
        require(!next.at("metadataIncluded").get<bool>(), "terminal output does not dirty metadata");
        frame = next.at("frames")[0];
        // Cells encode individual graphemes, so inspect joined text through session.text.
        if (frame.at("revision") > first_frame && f.call("session.text", {}, f.session).at("text").get<std::string>().find("SNAPSHOT_FRAME_CURSOR") != std::string::npos) break;
        require(std::chrono::steady_clock::now() < deadline, "terminal output arrives"); std::this_thread::sleep_for(2ms);
    }
    require(!frame.at("lines").empty(), "metadata omission retains independent frame damage");
    auto other = f.call("shellstead.attach").at("client").get<std::string>();
    const auto viewer = f.snapshot(metadata, Json::array({{{"id", f.pane}}}), other);
    require(viewer.at("metadataIncluded") && viewer.at("frames")[0].at("full"), "second viewer bootstraps both cursors");
    auto original = f.snapshot(metadata, Json::array({{{"id", f.pane}, {"since", first_frame}}}));
    require(!original.at("frames")[0].at("lines").empty(), "second viewer cannot consume first viewer damage");
    f.call("shellstead.resize", {{"cols", 91}, {"rows", 29}}, f.pane);
    auto resized = f.snapshot(metadata, Json::array({{{"id", f.pane}, {"since", frame.at("revision")}}}));
    require(!resized.at("metadataIncluded").get<bool>() && resized.at("frames")[0].at("full"), "resize resets only the frame cursor");
    std::cout << "PASS: frame output, resize and two viewers remain independent of metadata cursors\n";
}
void metadata_measurement() {
    Fixture f;
    for (int i = 0; i < 15; ++i) f.call("session.new", {{"name", "measurement-" + std::to_string(i)}, {"noSelect", true}});
    const auto revision = f.snapshot(0).at("revision");
    std::size_t legacy_bytes = 0, cursor_bytes = 0;
    auto measure = [&](bool cursor, std::size_t& bytes) {
        const auto began = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; ++i) bytes += f.snapshot(cursor ? revision : Json()).dump().size();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    };
    const auto legacy_ms = measure(false, legacy_bytes), cursor_ms = measure(true, cursor_bytes);
    require(cursor_bytes * 10 < legacy_bytes, "unchanged metadata traffic reduced by over 90 percent");
    std::cout << "MEASURE: 16 sessions, 100 no-frame polls: legacy bytes=" << legacy_bytes << " ms=" << legacy_ms
              << "; cursor bytes=" << cursor_bytes << " ms=" << cursor_ms << '\n';
}
void frame_runs_contract() {
    Fixture f;
    for (const auto& invalid : Json::array({1, "bogus", true, Json::object()})) {
        require(f.call("shellstead.snapshot", {{"client", f.client}, {"frameFormat", invalid}}, "active", false).at("code") == -32602,
                "invalid frameFormat rejected");
    }
    f.call("shellstead.resize", {{"cols", 160}, {"rows", 48}}, f.pane);
#ifdef _WIN32
    {
        std::ofstream payload(f.temporary.path / "frame.txt", std::ios::binary);
        payload << "\x1b[2J\x1b[H"
                   "PLAIN_ASCII_SPAN            \x1b[1;31mBOLDRED\x1b[0m\r\n"
                   "\x1b[44m            \x1b[0m  styled spaces and tabs\r\n"
                   "utf8: caf\xc3\xa9 \xe2\x94\x80 \xe4\xb8\xad\xe6\x96\x87 \xf0\x9f\x9a\x80\r\n";
    }
    f.call("shellstead.input", {{"text", "chcp 65001 >nul && type frame.txt\r\n"}}, f.pane);
#else
    f.call("shellstead.input", {{"text",
        "printf '\\033[2J\\033[H"
        "PLAIN_ASCII_SPAN            \\033[1;31mBOLDRED\\033[0m\\n"
        "\\033[44m            \\033[0m  styled spaces and tabs\\n"
        "utf8: caf\\303\\251 \\342\\224\\200 \\344\\270\\255\\346\\226\\207 \\360\\237\\232\\200\\n'\r"}}, f.pane);
#endif
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    for (;;) {
        const auto text = f.call("session.text", {}, f.session).at("text").get<std::string>();
        if (text.find("utf8:") != std::string::npos && text.find("PLAIN_ASCII_SPAN") != std::string::npos) break;
        require(std::chrono::steady_clock::now() < deadline, "frame_runs fixture output");
        std::this_thread::sleep_for(5ms);
    }

    const auto cells_snap = f.snapshot(0, Json::array({{{"id", f.pane}, {"since", 0}}}), {}, "cells");
    const auto runs_snap = f.snapshot(0, Json::array({{{"id", f.pane}, {"since", 0}}}), {}, "runs");
    const auto& cells_frame = cells_snap.at("frames").at(0);
    const auto& runs_frame = runs_snap.at("frames").at(0);
    require(runs_frame.at("frameFormat") == "runs", "runs frameFormat returned");
    const auto cols = runs_frame.at("cols").get<std::size_t>();
    const auto rows = runs_frame.at("rows").get<std::size_t>();
    const auto defaultFg = runs_frame.at("defaultFg").get<std::uint32_t>();
    const auto defaultBg = runs_frame.at("defaultBg").get<std::uint32_t>();
    require(cells_frame.at("lines").size() == rows && runs_frame.at("lines").size() == rows, "full frame row counts match");
    for (std::size_t y = 0; y < rows; ++y) {
        const auto decoded = decode_runs_row(runs_frame.at("lines").at(y), cols, defaultFg, defaultBg);
        require(decoded == cells_frame.at("lines").at(y).at("cells"), "runs row decodes identically to legacy cells row");
    }

    const auto cells_bytes = cells_frame.dump().size();
    const auto runs_bytes = runs_frame.dump().size();
    require(runs_bytes * 5 < cells_bytes, "160x48 frameFormat=runs payload reduced by >80 percent");
    std::cout << "MEASURE: 160x48 frame payload: cells=" << cells_bytes << " bytes, runs=" << runs_bytes << " bytes\n";
    std::cout << "PASS: snapshot frameFormat=runs lossless parity and payload reduction\n";
}
}
int main() {
    try { metadata_contract(); independent_frames(); metadata_measurement(); frame_runs_contract(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
