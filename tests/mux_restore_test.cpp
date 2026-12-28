#include "shellstead/mux.hpp"
#include "test_support.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>
#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
using shellstead::Json;
using namespace std::chrono_literals;
using shellstead::test::eventually;
using shellstead::test::require;
using shellstead::test::TemporaryDirectory;
void write(const std::filesystem::path& path, const std::string& contents) {
    std::ofstream stream(path, std::ios::binary); stream << contents;
    require(bool(stream), "write fixture");
}
std::string read(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    require(bool(stream), "read fixture: " + shellstead::fs_string(path));
    return {std::istreambuf_iterator<char>(stream), {}};
}
shellstead::MuxOptions options_for(const TemporaryDirectory& temporary) {
    shellstead::MuxOptions options;
    options.cwd = shellstead::fs_string(temporary.path);
    options.layout_file = shellstead::fs_string(temporary.path / "layout.json");
    options.socket = shellstead::fs_string(temporary.path / "unused.sock");
    options.child_endpoint = options.socket;
#ifdef _WIN32
    auto shell = shellstead::environment_value("COMSPEC");
    options.shell = {shell.empty() ? "cmd.exe" : shell, "/D", "/Q"};
#else
    options.shell = {"/bin/sh", "-i"};
#endif
    return options;
}
Json layout(const std::filesystem::path& cwd, int count = 1) {
    Json sessions = Json::array();
    for (int i = 0; i < count; ++i) sessions.push_back({
        {"id", "saved-" + std::to_string(i)}, {"name", "saved shell"},
        {"parent", ""}, {"cwd", shellstead::fs_string(cwd)}});
    return {{"version", 1}, {"restoreMode", "layout"}, {"windows", Json::array({
        {{"name", "restore fixture"}, {"workspaces", Json::array({
            {{"name", "default"}, {"sessions", std::move(sessions)}}
        })}}
    })}};
}
Json& first_session(Json& saved) { return saved["windows"][0]["workspaces"][0]["sessions"][0]; }
Json call(shellstead::MuxState& state, const Json& request, bool ok = true) {
    auto reply = state.dispatch(request);
    Json result;
    if (reply.completion.valid()) {
        require(reply.completion.wait_for(5s) == std::future_status::ready,
                "deferred response deadline: " + request.dump());
        result = reply.completion.get();
    } else result = reply.response;
    require(result.value("ok", false) == ok, "unexpected response: " + result.dump());
    return result;
}
Json persistence(shellstead::MuxState& state) {
    return call(state, {{"cmd", "version"}}).at("result").at("persistence");
}

#ifndef _WIN32
// The shell is our direct child, so waitpid also proves process identity and
// reaping. No global process-name matching or kill(pid, 0) liveness guessing.
struct OwnedChildCleanup {
    pid_t pid = -1;
    OwnedChildCleanup() = default;
    ~OwnedChildCleanup() {
        if (pid <= 0) return;
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == 0) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
    }
    OwnedChildCleanup(const OwnedChildCleanup&) = delete;
    OwnedChildCleanup& operator=(const OwnedChildCleanup&) = delete;
    OwnedChildCleanup(OwnedChildCleanup&&) = delete;
    OwnedChildCleanup& operator=(OwnedChildCleanup&&) = delete;
};
#endif

void late_spawn_rollback() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    const auto path = temporary.path / "layout.json";
    const auto original = layout(temporary.path, 2).dump(2) + "\n";
    write(path, original);
    int attempts = 0;
#ifndef _WIN32
    OwnedChildCleanup child;
    const auto marker = temporary.path / "spawned.pid";
    options.shell = {"/bin/sh", "-c", "printf '%s\\n' \"$$\" > spawned.pid; exec /bin/sh -i"};
#endif
    options.before_spawn = [&] {
        ++attempts;
        if (attempts != 2) return;
#ifndef _WIN32
        // The second hook runs only after spawn #1 returned successfully. Wait
        // for an observable child action before injecting the later failure.
        eventually([&] {
            if (!std::filesystem::exists(marker)) return false;
            std::ifstream stream(marker);
            long value = -1; stream >> value;
            if (!stream || value <= 0) return false;
            child.pid = static_cast<pid_t>(value); return true;
        }, "first staged shell PID marker");
#endif
        throw std::runtime_error("injected later spawn failure");
    };
    {
        shellstead::MuxState state(options);
        bool rejected = false;
        try { state.start(); }
        catch (const std::runtime_error& error) {
            rejected = std::string(error.what()).find("injected later spawn failure") != std::string::npos;
            require(rejected, "unexpected startup failure: " + std::string(error.what()));
        }
        require(rejected && attempts == 2, "failure must occur after one successful staged spawn");
        require(read(path) == original, "late failure changed saved bytes before state destruction");
#ifndef _WIN32
        int status = 0; errno = 0;
        const auto reaped = ::waitpid(child.pid, &status, WNOHANG);
        require(reaped == -1 && errno == ECHILD,
                "failed start must already terminate and reap its staged shell");
#endif
    }
    require(read(path) == original, "destructor changed saved bytes after failed restoration");
    std::cout << "PASS: later spawn failure rolls back staged owners and preserves bytes\n";
}

void fallback_cwd_validation() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    auto saved = layout(temporary.path);
    first_session(saved).erase("cwd");
    const auto original = saved.dump(2) + "\n";
    write(temporary.path / "layout.json", original);
    options.cwd = shellstead::fs_string(temporary.path / "absent-default");
    int attempts = 0;
    options.before_spawn = [&] { ++attempts; };
    {
        shellstead::MuxState state(options);
        bool rejected = false;
        try { state.start(); }
        catch (const std::runtime_error& error) {
            const std::string diagnostic = error.what();
            rejected = diagnostic.find("directory") != std::string::npos || diagnostic.find("cwd") != std::string::npos;
            require(rejected, "expected cwd diagnostic, got: " + diagnostic);
        }
        require(rejected && attempts == 0, "invalid fallback cwd must fail before spawning");
    }
    require(read(temporary.path / "layout.json") == original, "invalid fallback cwd changed saved bytes");
    std::cout << "PASS: omitted saved cwd validates the fallback before spawning\n";
}

void initial_save_failure() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    const auto path = temporary.path / "layout.json";
    options.before_spawn = [&] {
        require(std::filesystem::create_directory(path), "obstruct initial save after the read phase");
    };
    shellstead::MuxState state(options);
    state.start();
    auto failed = call(state, {{"cmd", "restore.capture"}}, false);
    require(!failed.at("error").get<std::string>().empty(), "initial failure must have a diagnostic");
    auto degraded = persistence(state);
    require(degraded.at("pending").get<bool>() && !degraded.at("error").get<std::string>().empty(),
            "initial save failure must remain pending and diagnostic");
    auto tree = call(state, {{"cmd", "tree"}}).at("result").at("tree");
    const auto sid = tree.at("workspaces")[0].at("sessions")[0].at("id").get<std::string>();
#ifdef _WIN32
    const std::string command = "echo INITIAL_SAVE_ALIVE\r\n";
#else
    const std::string command = "printf 'INITIAL_SAVE_%s\\n' ALIVE\n";
#endif
    call(state, {{"cmd", "session.type"}, {"target", sid}, {"args", {{"text", command}}}});
    eventually([&] {
        const auto text = call(state, {{"cmd", "session.text"}, {"target", sid}})
            .at("result").at("text").get<std::string>();
        return text.find("\nINITIAL_SAVE_ALIVE") != std::string::npos || text.starts_with("INITIAL_SAVE_ALIVE");
    }, "live shell during initial persistence failure");
    require(std::filesystem::remove(path), "repair initial save destination");
    eventually([&] {
        const auto status = persistence(state);
        return !status.at("pending").get<bool>() && status.at("error").get<std::string>().empty() &&
            status.at("generation") == status.at("persistedGeneration") && std::filesystem::is_regular_file(path);
    }, "initial save recovery without daemon restart");
    require(state.shutdown().at("error").get<std::string>().empty(), "clean shutdown after initial save recovery");
    std::cout << "PASS: initial write failure leaves shells alive and retries successfully\n";
}

std::string startup_command(const std::string& role) {
#ifdef _WIN32
    return "echo " + role + ">>" + role + ".txt";
#else
    return "printf '" + role + "\\n' >> " + role + ".txt";
#endif
}
void restore_mode_roundtrip() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    auto saved = layout(temporary.path);
    saved["restoreMode"] = "commands";
    auto& workspace = saved.at("windows").at(0).at("workspaces").at(0);
    workspace["flagged"] = true;
    workspace["collapsed"] = true;
    workspace["tint"] = "#224466";
    workspace["context"] = "ws ctx";
    workspace["info"] = "ws info";
    auto& session = first_session(saved);
    session["command"] = startup_command("primary");
    session["split"] = true; session["splitVisible"] = false;
    session["splitCommand"] = startup_command("split");
    session["scratch"] = true; session["scratchCommand"] = startup_command("scratch");
    session["flagged"] = true;
    session["tint"] = "#113355";
    session["context"] = "sess ctx";
    session["info"] = "sess info";
    write(temporary.path / "layout.json", saved.dump(2) + "\n");
    options.restore_mode = "layout"; options.restore_mode_explicit = true;
    {
        shellstead::MuxState state(options); state.start();
        call(state, {{"cmd", "restore.capture"}});
        auto captured = Json::parse(read(temporary.path / "layout.json"));
        const auto& restored_ws = captured.at("windows").at(0).at("workspaces").at(0);
        require(restored_ws.at("flagged") == true, "layout mode lost workspace flagged");
        require(restored_ws.at("collapsed") == true, "layout mode lost workspace collapsed");
        require(restored_ws.at("tint") == "#224466", "layout mode lost workspace tint");
        require(restored_ws.at("context") == "ws ctx", "layout mode lost workspace context");
        require(restored_ws.at("info") == "ws info", "layout mode lost workspace info");
        const auto& restored = first_session(captured);
        for (const auto* key : {"command", "splitCommand", "scratchCommand"})
            require(restored.at(key) == session.at(key), std::string("layout mode lost recorded ") + key);
        require(restored.at("flagged") == true, "layout mode lost session flagged");
        require(restored.at("tint") == "#113355", "layout mode lost session tint");
        require(restored.at("context") == "sess ctx", "layout mode lost session context");
        require(restored.at("info") == "sess info", "layout mode lost session info");
        require(captured.at("restoreMode") == "layout", "explicit layout mode must override saved commands mode");
        for (const auto* role : {"primary", "split", "scratch"})
            require(!std::filesystem::exists(temporary.path / (std::string(role) + ".txt")),
                    "layout mode executed a recorded startup command");
        require(state.shutdown().at("error").get<std::string>().empty(), "layout-mode shutdown");
    }
    options.restore_mode = "commands";
    {
        shellstead::MuxState state(options); state.start();
        for (const auto* role : {"primary", "split", "scratch"}) {
            const auto path = temporary.path / (std::string(role) + ".txt");
            eventually([&] { return std::filesystem::exists(path) && read(path).find(role) != std::string::npos; },
                       std::string("recorded ") + role + " command execution");
        }
        call(state, {{"cmd", "restore.capture"}});
        require(Json::parse(read(temporary.path / "layout.json")).at("restoreMode") == "commands",
                "explicit commands mode must persist");
        require(state.shutdown().at("error").get<std::string>().empty(), "commands-mode shutdown");
    }
    std::cout << "PASS: layout/commands restore preserves all startup commands and explicit overrides\n";
}

void selection_and_ui_roundtrip() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    const auto layout_path = temporary.path / "layout.json";
    {
        shellstead::MuxState state(options);
        state.start();
        const auto ws2 = call(state, {{"cmd", "workspace.new"}, {"args", {{"name", "ops"}}}}).at("result").at("id").get<std::string>();
        const auto s1 = call(state, {{"cmd", "tree"}}).at("result").at("tree")
            .at("workspaces").at(0).at("sessions").at(0).at("id").get<std::string>();
        call(state, {{"cmd", "session.rename"}, {"target", s1}, {"args", {{"name", "first-shell"}}}});
        const auto s2 = call(state, {{"cmd", "session.new"}, {"args", {{"workspace", ws2}, {"name", "ops-shell"}}}})
            .at("result").at("id").get<std::string>();
        const auto s3 = call(state, {{"cmd", "session.new"}, {"args", {{"workspace", ws2}, {"name", "trailing-shell"}}}})
            .at("result").at("id").get<std::string>();
        require(s3 != s2, "distinct sessions expected");
        // Select a non-last session and customize font/theme; these must persist automatically on tick.
        call(state, {{"cmd", "session.select"}, {"target", s1}});
        call(state, {{"cmd", "font.inc"}});
        call(state, {{"cmd", "font.inc"}});
        call(state, {{"cmd", "theme.set"}, {"args", {{"name", "light"}}}});
        state.tick();
        eventually([&] {
            state.tick();
            const auto status = persistence(state);
            return !status.at("pending").get<bool>() &&
                   status.at("persistedGeneration").get<std::uint64_t>() >= 2 &&
                   status.at("generation") == status.at("persistedGeneration") &&
                   std::filesystem::is_regular_file(layout_path);
        }, "selection and ui persistence");
        const auto persisted = Json::parse(read(layout_path));
        require(persisted.at("selectedWindow") == 0, "persisted selectedWindow mismatch");
        const auto& saved_win = persisted.at("windows").at(0);
        require(saved_win.at("workspaces").size() == 2, "persisted workspaces count mismatch");
        require(saved_win.at("selected") == s1, "persisted selected session mismatch");
        require(saved_win.at("ui").at("fontSize") == 16, "persisted fontSize mismatch");
        require(saved_win.at("ui").at("theme") == "light", "persisted theme mismatch");
        require(state.shutdown().at("error").get<std::string>().empty(), "selection/ui roundtrip first shutdown");
    }
    {
        shellstead::MuxState state(options);
        state.start();
        const auto client = call(state, {{"cmd", "shellstead.attach"}}).at("result").at("client").get<std::string>();
        const auto snap = call(state, {{"cmd", "shellstead.snapshot"}, {"args", {{"client", client}}}}).at("result");
        require(snap.at("ui").at("fontSize") == 16, "restored fontSize mismatch");
        require(snap.at("ui").at("theme") == "light", "restored theme mismatch");
        const auto& ws0 = snap.at("tree").at("workspaces").at(0);
        require(ws0.at("active").get<bool>(), "restored active workspace mismatch");
        require(ws0.at("sessions").at(0).at("active").get<bool>(), "restored selected session mismatch");
        require(ws0.at("sessions").at(0).at("name") == "first-shell", "restored selected session name mismatch");
        require(state.shutdown().at("error").get<std::string>().empty(), "selection/ui roundtrip second shutdown");
    }
    std::cout << "PASS: selected window/session and ui font/theme survive daemon restart\n";
}

void validation_and_restore_clear() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    const auto layout_path = temporary.path / "layout.json";
    shellstead::MuxState state(options);
    state.start();
    const auto sid = call(state, {{"cmd", "tree"}}).at("result").at("tree")
        .at("workspaces").at(0).at("sessions").at(0).at("id").get<std::string>();
    call(state, {{"cmd", "session.rename"}, {"target", sid}, {"args", {{"name", std::string("bad\0name", 8)}}}}, false);
    call(state, {{"cmd", "window.new"}, {"args", {{"name", std::string("bad\0win", 7)}}}}, false);
    call(state, {{"cmd", "session.info"}, {"target", sid}, {"args", {{"text", std::string("bad\0info", 8)}}}}, false);
    call(state, {{"cmd", "session.new"}, {"args", {{"cwd", shellstead::fs_string(temporary.path) + std::string("\0bad", 4)}}}}, false);
    call(state, {{"cmd", "restore.capture"}});
    require(std::filesystem::is_regular_file(layout_path), "restore.capture did not write layout");
    call(state, {{"cmd", "restore.clear"}});
    require(!std::filesystem::exists(layout_path), "restore.clear did not remove layout");
    call(state, {{"cmd", "session.rename"}, {"target", sid}, {"args", {{"name", "after-clear"}}}});
    eventually([&] {
        state.tick();
        const auto status = persistence(state);
        return !status.at("pending").get<bool>() && std::filesystem::is_regular_file(layout_path);
    }, "layout persistence after restore.clear");
    require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after restore.clear");
    std::cout << "PASS: D02 persisted NUL validation and restore.clear recovery verified\n";
}

void missing_saved_cwd_falls_back_per_session() {
    TemporaryDirectory temporary;
    const auto keep_dir = temporary.path / "keep";
    const auto default_dir = temporary.path / "default";
    require(std::filesystem::create_directory(keep_dir), "create keep dir");
    require(std::filesystem::create_directory(default_dir), "create default dir");
    auto saved = layout(keep_dir, 2);
    auto& list = saved.at("windows").at(0).at("workspaces").at(0).at("sessions");
    list.at(1)["cwd"] = shellstead::fs_string(temporary.path / "deleted-worktree");
    const auto original = saved.dump(2) + "\n";
    write(temporary.path / "layout.json", original);

    {
        auto options = options_for(temporary);
        options.cwd = shellstead::fs_string(temporary.path / "absent-default");
        int attempts = 0;
        options.before_spawn = [&] { ++attempts; };
        shellstead::MuxState state(options);
        bool rejected = false;
        try { state.start(); }
        catch (const std::runtime_error& error) {
            rejected = std::string(error.what()).find("directory") != std::string::npos;
        }
        require(rejected && attempts == 0, "missing saved cwd with missing fallback cwd must fail before spawning");
        require(read(temporary.path / "layout.json") == original, "failed start must preserve layout bytes");
    }

    auto options = options_for(temporary);
    options.cwd = shellstead::fs_string(default_dir);
    shellstead::MuxState state(options);
    state.start();
    const auto restored = call(state, {{"cmd", "tree"}}).at("result").at("tree")
        .at("workspaces").at(0).at("sessions");
    require(restored.size() == 2, "both sessions restored");
    require(restored.at(0).at("cwd").get<std::string>() == shellstead::fs_string(keep_dir),
            "existing session cwd preserved");
    require(restored.at(1).at("cwd").get<std::string>() == shellstead::fs_string(default_dir),
            "missing session cwd fell back to default cwd");
    require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after cwd fallback");
    std::cout << "PASS: missing saved cwd falls back per session\n";
}

Json restored_sessions(shellstead::MuxState& state) {
    return call(state, {{"cmd", "tree"}}).at("result").at("tree").at("workspaces").at(0).at("sessions");
}

void fallback_keeps_the_saved_cwd_in_the_layout() {
    TemporaryDirectory temporary;
    const auto default_dir = temporary.path / "default";
    const auto absent_dir = temporary.path / "unmounted-drive";
    require(std::filesystem::create_directory(default_dir), "create default dir");
    write(temporary.path / "layout.json", layout(absent_dir).dump(2) + "\n");
    auto options = options_for(temporary);
    options.cwd = shellstead::fs_string(default_dir);
    {
        shellstead::MuxState state(options);
        state.start();
        require(restored_sessions(state).at(0).at("cwd").get<std::string>() == shellstead::fs_string(default_dir),
                "session without its directory runs in the default cwd");
        require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after cwd fallback");
    }
    // One start without the directory must not replace it in the saved layout.
    auto after_fallback = Json::parse(read(temporary.path / "layout.json"));
    require(first_session(after_fallback).at("cwd").get<std::string>() == shellstead::fs_string(absent_dir),
            "the saved cwd must survive a start that fell back");
    // When the directory is back, the next start uses it again.
    require(std::filesystem::create_directory(absent_dir), "bring the directory back");
    shellstead::MuxState state(options);
    state.start();
    require(restored_sessions(state).at(0).at("cwd").get<std::string>() == shellstead::fs_string(absent_dir),
            "the saved cwd is used again when it exists");
    require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after the directory came back");
    std::cout << "PASS: a cwd fallback keeps the saved directory in the layout\n";
}

void fallback_does_not_run_the_saved_command() {
    TemporaryDirectory temporary;
    const auto keep_dir = temporary.path / "keep";
    const auto default_dir = temporary.path / "default";
    require(std::filesystem::create_directory(keep_dir), "create keep dir");
    require(std::filesystem::create_directory(default_dir), "create default dir");
    auto saved = layout(keep_dir, 2);
    saved["restoreMode"] = "commands";
    auto& list = saved.at("windows").at(0).at("workspaces").at(0).at("sessions");
    // The same text works in /bin/sh and in cmd.exe; the file lands in the cwd.
    list.at(0)["command"] = "echo ran>marker";
    list.at(1)["command"] = "echo ran>marker";
    list.at(1)["cwd"] = shellstead::fs_string(temporary.path / "deleted-worktree");
    write(temporary.path / "layout.json", saved.dump(2) + "\n");
    auto options = options_for(temporary);
    options.cwd = shellstead::fs_string(default_dir);
    shellstead::MuxState state(options);
    state.start();
    // The control: the command of the session whose directory exists does run.
    eventually([&] { return std::filesystem::exists(keep_dir / "marker"); },
               "the saved command runs in its own directory");
    // The other one was saved for a directory that is gone. It must not run in
    // the default directory instead.
    std::this_thread::sleep_for(300ms);
    require(!std::filesystem::exists(default_dir / "marker"),
            "a saved command must not run in the fallback directory");
    require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after the command test");
    std::cout << "PASS: a cwd fallback starts a plain shell, not the saved command\n";
}

#ifndef _WIN32
void saved_cwd_that_cannot_be_entered_falls_back() {
    if (::geteuid() == 0) {
        std::cout << "SKIP: root can enter any directory\n";
        return;
    }
    TemporaryDirectory temporary;
    const auto locked_dir = temporary.path / "locked";
    const auto default_dir = temporary.path / "default";
    require(std::filesystem::create_directory(locked_dir), "create locked dir");
    require(std::filesystem::create_directory(default_dir), "create default dir");
    std::filesystem::permissions(locked_dir, std::filesystem::perms::none);
    const shellstead::ScopeExit unlock([&]() noexcept {
        std::error_code ec;
        std::filesystem::permissions(locked_dir, std::filesystem::perms::owner_all, ec);
    });
    write(temporary.path / "layout.json", layout(locked_dir).dump(2) + "\n");
    auto options = options_for(temporary);
    options.cwd = shellstead::fs_string(default_dir);
    {
        // The directory exists, so only the child notices that it cannot enter
        // it. Before, this stopped the daemon on every start.
        shellstead::MuxState state(options);
        state.start();
        require(restored_sessions(state).at(0).at("cwd").get<std::string>() == shellstead::fs_string(default_dir),
                "session that cannot enter its cwd runs in the default cwd");
        require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after the locked cwd");
    }
    auto after_fallback = Json::parse(read(temporary.path / "layout.json"));
    require(first_session(after_fallback).at("cwd").get<std::string>() == shellstead::fs_string(locked_dir),
            "the saved cwd must survive a start that could not enter it");
    std::cout << "PASS: a saved cwd that cannot be entered falls back per session\n";
}
#endif

void relative_cwd_stored_as_absolute() {
    TemporaryDirectory temporary;
    auto options = options_for(temporary);
    shellstead::MuxState state(options);
    state.start();
    const auto created = call(state, {{"cmd", "session.new"}, {"args", {{"cwd", "."}}}}).at("result");
    const auto sid = created.at("id").get<std::string>();
    const auto sessions_json = call(state, {{"cmd", "tree"}}).at("result").at("tree")
        .at("workspaces").at(0).at("sessions");
    bool found = false;
    for (const auto& s : sessions_json) {
        if (s.at("id").get<std::string>() == sid) {
            const auto cwd = s.at("cwd").get<std::string>();
            require(shellstead::fs_path(cwd).is_absolute(), "relative cwd must be stored as absolute: " + cwd);
            found = true;
        }
    }
    require(found, "new session present in tree");
    require(state.shutdown().at("error").get<std::string>().empty(), "shutdown after relative cwd test");
    std::cout << "PASS: relative cwd stored as absolute path\n";
}
}

int main() {
    std::cout << std::unitbuf;
    try {
        late_spawn_rollback();
        fallback_cwd_validation();
        missing_saved_cwd_falls_back_per_session();
        fallback_keeps_the_saved_cwd_in_the_layout();
        fallback_does_not_run_the_saved_command();
#ifndef _WIN32
        saved_cwd_that_cannot_be_entered_falls_back();
#endif
        relative_cwd_stored_as_absolute();
        initial_save_failure();
        restore_mode_roundtrip();
        selection_and_ui_roundtrip();
        validation_and_restore_clear();
    } catch (const std::exception& error) {
        std::cerr << "mux restore test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
