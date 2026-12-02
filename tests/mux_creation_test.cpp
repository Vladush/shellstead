#include "shellstead/mux.hpp"
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <thread>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void eventually(F check, const char* message) {
    auto end = std::chrono::steady_clock::now() + 5s;
    while (!check()) { require(std::chrono::steady_clock::now() < end, message); std::this_thread::sleep_for(2ms); }
}
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("ss-creation-" + uuid());
    TemporaryDirectory() { std::filesystem::create_directory(path); }
    ~TemporaryDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;
};
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    int attempts = 0, entered = 0, block_from = 1, fail_at = 0;
    bool armed = false, released = true;
    void arm(int block = 1, int fail = 0) {
        std::scoped_lock lock(mutex); attempts = entered = 0; block_from = block; fail_at = fail;
        armed = true; released = false;
    }
    void before() {
        std::unique_lock lock(mutex);
        if (!armed) return;
        const int attempt = ++attempts;
        if (!released && attempt >= block_from) {
            ++entered; changed.notify_all(); changed.wait(lock, [&] { return released; });
        }
        if (attempt == fail_at) throw std::runtime_error("injected runtime spawn failure");
    }
    void wait(int count = 1) {
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock, 5s, [&] { return entered >= count; }), "spawn gate entered");
    }
    void release() { std::scoped_lock lock(mutex); released = true; changed.notify_all(); }
    void disarm() { std::scoped_lock lock(mutex); armed = false; released = true; changed.notify_all(); }
};
struct Release {
    std::shared_ptr<Gate> gate;
    explicit Release(std::shared_ptr<Gate> value) noexcept : gate(std::move(value)) {}
    ~Release() { gate->release(); }
    Release(const Release&) = delete;
    Release& operator=(const Release&) = delete;
    Release(Release&&) = delete;
    Release& operator=(Release&&) = delete;
};
Json request(const std::string& cmd, Json args = Json::object(), const std::string& target = "active") {
    if (args.is_null()) args = Json::object();
    return {{"cmd", cmd}, {"args", std::move(args)}, {"target", target}};
}
Json resolve(ControlReply reply, bool ok = true, const char* label = "creation") {
    Json result;
    if (reply.completion.valid()) {
        if (reply.completion.wait_for(15s) != std::future_status::ready)
            throw std::runtime_error(std::string("creation response deadline: ") + label);
        result = reply.completion.get();
    } else result = reply.response;
    if (result.value("ok", false) != ok) throw std::runtime_error(std::string(label) + ": unexpected response: " + result.dump());
    return ok ? result.at("result") : result;
}
void pending(const ControlReply& reply) {
    require(reply.completion.valid() && reply.completion.wait_for(0ms) != std::future_status::ready,
        "response must wait for pending creation cleanup");
}
struct Fixture {
    TemporaryDirectory temporary;
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    std::shared_ptr<Gate> file_gate = std::make_shared<Gate>();
    MuxState state;
    std::string root;
    [[nodiscard]] MuxOptions options() const {
        MuxOptions value; value.cwd = fs_string(temporary.path); value.socket = fs_string(temporary.path / "unused.sock"); value.child_endpoint = value.socket;
#ifdef _WIN32
        auto shell = environment_value("COMSPEC"); value.shell = {shell.empty() ? "cmd.exe" : shell, "/D", "/Q"};
#else
        value.shell = {"/bin/sh", "-i"};
#endif
        value.before_spawn = [g = gate] { g->before(); };
        value.before_file_operation = [g = file_gate](const auto&, const auto&) { g->before(); }; return value;
    }
    Fixture() : state(options()) { state.start(); root = call("session.list").at("sessions")[0].at("id"); }
    ~Fixture() { gate->release(); file_gate->release(); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;
    ControlReply begin(const std::string& cmd, Json args = Json::object(), const std::string& target = "active") {
        return state.dispatch(request(cmd, std::move(args), target));
    }
    Json call(const std::string& cmd, Json args = Json::object(), const std::string& target = "active", bool ok = true) {
        return resolve(begin(cmd, std::move(args), target), ok, cmd.c_str());
    }
    Json sessions(Json args = Json::object()) { return call("session.list", std::move(args)).at("sessions"); }
    Json windows() { return call("window.list").at("windows"); }
    void responsive() {
        auto start = std::chrono::steady_clock::now();
        call("version"); call("tree"); state.tick();
        require(std::chrono::steady_clock::now() - start < 1s, "metadata and tick stay responsive during creation");
    }
    void cleaned(std::size_t owners) {
        eventually([&] {
            auto status = call("version");
            return status.at("creations").at("outstanding") == 0 && status.at("fileOperations").at("outstanding") == 0 && status.at("lifecycle").at("outstanding") == 0 &&
                status.at("lifecycle").at("admitted") == owners;
        }, "all failed/cancelled candidate owners retired");
    }
};

void close_and_move() {
    Fixture f;
    auto workspace = f.call("workspace.new", {{"name", "closing"}}).at("id").get<std::string>();
    f.gate->arm(); auto create = f.begin("session.new", {{"workspace", workspace}}); f.gate->wait();
    require(f.sessions().size() == 1, "pending session stays hidden");
    f.call("session.text", {}, f.root); f.responsive();
    auto close = f.begin("workspace.close", {}, workspace); pending(close); f.responsive();
    f.gate->release(); resolve(std::move(create), false); resolve(std::move(close)); f.cleaned(1);
    require(f.sessions().size() == 1, "late completion cannot resurrect closed workspace");

    auto window = f.call("window.new").at("id").get<std::string>();
    f.gate->arm(); create = f.begin("session.new", {{"window", window}}); f.gate->wait();
    close = f.begin("window.close", {}, window); pending(close); require(f.windows().size() == 1, "window detaches before cleanup");
    f.responsive(); f.gate->release(); resolve(std::move(create), false); resolve(std::move(close)); f.cleaned(1);

    workspace = f.call("workspace.new", {{"name", "move-to"}}).at("id");
    f.gate->arm(); create = f.begin("session.companion.new", {}, f.root); f.gate->wait();
    auto move = f.begin("session.move", {{"workspace", workspace}}, f.root); pending(move);
    f.responsive(); f.gate->release(); resolve(std::move(create), false); resolve(std::move(move)); f.cleaned(1);
    require(f.sessions({{"workspace", workspace}}).size() == 1, "moved parent receives no stale companion");

    window = f.call("window.new").at("id");
    f.gate->arm(); create = f.begin("session.new", {{"workspace", workspace}}); f.gate->wait();
    move = f.begin("workspace.move", {{"destinationWindow", window}}, workspace); pending(move);
    f.gate->release(); resolve(std::move(create), false); resolve(std::move(move)); f.cleaned(2);
    require(f.sessions({{"window", window}, {"workspace", workspace}}).size() == 1, "moved workspace receives no stale session");

    f.gate->arm(); create = f.begin("session.companion.new", {{"window", window}}, f.root); f.gate->wait();
    close = f.begin("session.close", {{"window", window}}, f.root); pending(close); f.responsive();
    f.gate->release(); resolve(std::move(create), false); resolve(std::move(close)); f.cleaned(1);
    std::cout << "PASS: close and move fence hidden creations without retaining mutable destinations\n";
}

void rollback_recent_and_window() {
    Fixture f;
    const auto source = f.call("session.new", {{"name", "group"}}).at("id").get<std::string>();
    f.call("session.split", {}, source); f.call("session.scratch", {{"mode", "show"}}, source);
    f.call("session.companion.new", {{"name", "child"}}, source); f.call("session.close", {}, source); f.cleaned(1);
    const auto saved = f.call("recent.list").at("sessions")[0];
    const auto id = saved.at("id").get<std::string>();
    // Two actual PTYs have started when the third hook blocks and fails.
    f.gate->arm(3, 3); auto reopen = f.begin("recent.open", {{"id", id}}); f.gate->wait();
    require(f.sessions().size() == 1, "recent group remains wholly hidden during staging");
    f.call("recent.open", {{"id", id}}, "active", false); f.responsive();
    f.gate->release(); resolve(std::move(reopen), false); f.cleaned(1);
    require(f.sessions().size() == 1 && f.call("recent.list").at("sessions")[0] == saved,
        "late spawn failure preserves recent source and publishes no partial sessions");
    f.gate->disarm();
    const auto opened = f.call("recent.open", {{"id", id}}).at("id").get<std::string>();
    require(f.sessions().size() == 3, "retry publishes parent and companion together");
    require(f.call("recent.list").at("sessions").empty(), "successful retry consumes source once");
    auto tree = f.call("tree").at("tree");
    require(tree.dump().find("scratch") != std::string::npos, "recent pane metadata restored");
    f.call("session.close", {}, opened); f.cleaned(1);
    f.gate->arm(1, 1); auto create = f.begin("window.new"); f.gate->wait();
    require(f.windows().size() == 1, "window remains hidden until its shell exists");
    f.gate->release(); resolve(std::move(create), false); f.cleaned(1);
    require(f.windows().size() == 1, "failed window spawn leaves no empty window");
    std::cout << "PASS: late multi-pane rollback preserves recent source; failed windows stay unpublished\n";
}

void capacity_cancellation_and_generation() {
    Fixture f;
    f.gate->arm(); std::vector<ControlReply> requests;
    for (int i = 0; i < 16; ++i) requests.push_back(f.begin("session.new", {{"noSelect", true}}));
    f.gate->wait(2);
    auto status = f.call("version").at("creations");
    require(status.at("active") == 2 && status.at("queued") == 14, "bounded creation workers and queue");
    f.call("session.new", {}, "active", false); f.responsive();
    for (auto& reply : requests) { require(bool(reply.cancel), "creation exposes disconnect cancellation"); reply.cancel(); }
    f.gate->release(); for (auto& reply : requests) resolve(std::move(reply), false); requests.clear(); f.cleaned(1);
    require(f.sessions().size() == 1, "cancelled reservations do not publish");
    require(f.gate->attempts == 2, "queued cancellation skips spawn entirely");

    f.gate->arm();
    for (int i = 0; i < 7; ++i) requests.push_back(f.begin("window.new"));
    f.gate->wait(2); f.call("window.new", {}, "active", false);
    require(f.windows().size() == 1, "pending windows count toward eight-window limit");
    for (auto& reply : requests) reply.cancel();
    f.gate->release(); for (auto& reply : requests) resolve(std::move(reply), false); requests.clear(); f.cleaned(1);

    f.gate->arm(); auto create = f.begin("session.new"); f.gate->wait();
    f.call("theme.set", {{"name", "light"}}); f.call("theme.set", {{"name", "dark"}});
    f.gate->release(); resolve(std::move(create), false); f.cleaned(1);
    require(f.sessions().size() == 1, "theme generation rejects even a change-and-change-back");
    f.gate->disarm(); auto created = f.call("session.new", {{"noSelect", true}}).at("id").get<std::string>();
    f.call("session.close", {}, created); f.cleaned(1);
    std::cout << "PASS: saturation, queued disconnect, pending capacity and stale theme generation recover\n";
}

void queued_close_and_shutdown() {
    Fixture f;
    auto workspace = f.call("workspace.new", {{"name", "queued-close"}}).at("id").get<std::string>();
    f.gate->arm(); auto first = f.begin("session.new"); auto second = f.begin("session.new"); f.gate->wait(2);
    auto queued = f.begin("session.new", {{"workspace", workspace}});
    auto close = f.begin("workspace.close", {}, workspace); pending(close); f.responsive();
    first.cancel(); second.cancel(); f.gate->release();
    resolve(std::move(first), false); resolve(std::move(second), false); resolve(std::move(queued), false); resolve(std::move(close)); f.cleaned(1);

    f.gate->arm(); first = f.begin("session.new"); f.gate->wait();
    queued = f.begin("session.new");
    auto shutdown = std::async(std::launch::async, [&] { return f.state.shutdown(); });
    Release release{f.gate};
    eventually([&] { return f.call("version").at("creations").at("stopping").get<bool>(); }, "creation shutdown started");
    pending(first); require(shutdown.wait_for(0ms) != std::future_status::ready, "shutdown joins active creation outside model lock");
    f.call("session.new", {}, "active", false); f.responsive();
    f.gate->release();
    resolve(std::move(first), false); resolve(std::move(queued), false);
    require(shutdown.wait_for(5s) == std::future_status::ready, "shutdown drains all reservations"); shutdown.get(); f.cleaned(1);
    std::cout << "PASS: close fences an unstarted reservation; shutdown settles all candidates\n";
}

void child_requests_before_publication() {
    Fixture f;
    const auto marker = f.temporary.path / "pending-id";
#ifdef _WIN32
    const std::string command = "echo %SHELLSTEAD_SESSION_ID%>pending-id & ping -n 60 127.0.0.1 >NUL";
#else
    const std::string command = "printf '%s\\n' \"$SHELLSTEAD_SESSION_ID\" > pending-id; sleep 60";
#endif
    auto source = f.call("session.new", {{"command", command}}).at("id").get<std::string>();
    f.call("session.split", {}, source); f.call("session.close", {}, source); f.cleaned(1);
    std::filesystem::remove(marker);
    auto saved = f.call("recent.list").at("sessions")[0].at("id").get<std::string>();
    auto stage = [&] {
        f.gate->arm(2); auto creation = f.begin("recent.open", {{"id", saved}, {"runCommands", true}}); f.gate->wait();
        return creation;
    };
    auto creation = stage(); std::string sid;
    eventually([&] { std::ifstream input(marker); input >> sid; return sid.size() == 36; }, "staged child exposes its actual session ID");
    // A real shell can send these before the rest of its group has spawned.
    auto status = f.begin("session.status", {{"status", "active"}}, sid);
    auto text = f.begin("session.text", {}, sid);
    auto wait = f.begin("session.wait", {{"status", "active"}}, sid);
    auto cancelled_wait = f.begin("session.wait", {{"status", "blocked"}}, sid);
    pending(status); pending(text); pending(wait);
    std::vector<ControlReply> cancelled;
    for (int i = 0; i < 60; ++i) cancelled.push_back(f.begin("msg.read", {}, sid));
    f.call("msg.read", {}, sid, false);
    for (auto& reply : cancelled) reply.cancel();
    f.state.tick(); for (auto& reply : cancelled) resolve(std::move(reply), false);
    f.responsive(); f.gate->release(); resolve(std::move(creation));
    require(status.completion.wait_for(0ms) == std::future_status::ready, "startup status replay is part of publication");
    f.call("session.status", {{"status", "completed"}}, sid);
    eventually([&] {
        f.state.tick();
        return status.completion.wait_for(0ms) == std::future_status::ready && text.completion.wait_for(0ms) == std::future_status::ready &&
            wait.completion.wait_for(0ms) == std::future_status::ready;
    }, "startup requests replay after publication, including deferred terminal and wait replies");
    resolve(std::move(status)); resolve(std::move(text)); resolve(std::move(wait));
    for (const auto& session : f.sessions()) if (session.at("id") == sid)
        require(session.at("status") == "completed", "startup replay cannot overwrite a later status update");
    pending(cancelled_wait); cancelled_wait.cancel(); f.state.tick(); resolve(std::move(cancelled_wait), false);
    f.call("session.close", {}, sid); f.cleaned(1);

    saved = f.call("recent.list").at("sessions")[0].at("id");
    std::filesystem::remove(marker); creation = stage(); sid.clear();
    eventually([&] { std::ifstream input(marker); input >> sid; return sid.size() == 36; }, "second staged shell marker");
    status = f.begin("session.status", {{"status", "active"}}, sid);
    creation.cancel(); f.gate->release(); resolve(std::move(creation), false); f.cleaned(1);
    f.state.tick(); resolve(std::move(status), false);
    require(f.call("version").at("creations").at("pendingRequests") == 0, "failed creation settles startup requests");
    std::cout << "PASS: startup self-targeted requests wait for publication with bounded cancellation and rollback\n";
}

void pane_slot_reservations() {
    Fixture f;
    auto surface = [&](const std::string& role) {
        const auto tree = f.call("tree").at("tree");
        for (const auto& ws : tree.at("workspaces"))
            for (const auto& session : ws.at("sessions")) if (session.at("id") == f.root)
                for (const auto& pane : session.at("surfaces")) if (pane.at("role") == role) return pane.at("paneID").get<std::string>();
        return std::string{};
    };
    f.call("session.scratch", {{"mode", "show"}}, f.root);
    auto scratch = surface("scratch"); require(!scratch.empty(), "initial scratch exists");
    f.gate->arm(1, 1);
    auto replacement = f.begin("session.scratch", {{"mode", "show"}, {"command", "echo replacement"}}, f.root);
    f.gate->wait();
    require(surface("scratch") == scratch, "old scratch stays published throughout replacement");
    f.call("session.text", {{"pane", "scratch"}}, f.root);
    f.gate->release(); resolve(std::move(replacement), false); f.cleaned(2);
    require(surface("scratch") == scratch, "failed replacement preserves original scratch");
    f.gate->disarm();

    for (const auto& role : {"session.split", "session.scratch", "quick"}) {
        std::cout << "CHECK: pending hide " << role << '\n';
        Json show = {{"mode", "show"}};
        if (std::string(role) == "session.scratch") show["command"] = "echo replacement";
        auto target = std::string(role) == "quick" ? "active" : f.root;
        f.gate->arm(); auto open = f.begin(role, show, target); f.gate->wait();
        auto hide = f.begin(role, {{"mode", "hide"}}, target); pending(hide);
        f.gate->release(); resolve(std::move(open), false); resolve(std::move(hide)); f.cleaned(2);
        require(surface("right").empty(), "hidden pending split cannot publish later");
        require(surface("scratch") == scratch, "hidden replacement preserves old scratch owner");
    }

    f.gate->arm(); std::vector<ControlReply> saturated;
    for (int i = 0; i < 16; ++i) saturated.push_back(f.begin("session.new", {{"noSelect", true}}));
    f.gate->wait(2);
    f.call("session.scratch", {{"mode", "show"}, {"command", "echo rejected"}}, f.root, false);
    require(surface("scratch") == scratch, "queue rejection leaves scratch published");
    for (auto& reply : saturated) reply.cancel();
    f.gate->release(); for (auto& reply : saturated) resolve(std::move(reply), false); f.cleaned(2);

    for (const auto& role : {"session.split", "session.scratch", "session.overlay.open"}) {
        std::cout << "CHECK: pending move " << role << '\n';
        auto workspace = f.call("workspace.new", {{"name", std::string("move-") + role}}).at("id").get<std::string>();
        Json args = Json::object();
        if (std::string(role) != "session.split") args["command"] = "echo candidate";
        args["mode"] = "show"; if (std::string(role) == "session.overlay.open") args.erase("mode");
        f.gate->arm(); auto open = f.begin(role, args, f.root); f.gate->wait();
        auto move = f.begin("session.move", {{"workspace", workspace}}, f.root); pending(move);
        f.gate->release(); resolve(std::move(open), false); resolve(std::move(move)); f.cleaned(2);
        require(surface("scratch") == scratch && surface("right").empty(), "move rejects stale pane candidates");
    }
    std::cout << "PASS: slot hide/move, replacement rollback and rejection preserve pane ownership\n";
}
void bounded_file_operations() {
    Fixture f;
    const auto config = f.temporary.path / "config.json";
    { std::ofstream out(config); out << "{\"fontSize\":22,\"theme\":\"light\"}"; }
    const Json args = {{"path", fs_string(config)}};
    f.file_gate->arm(); auto reload = f.begin("config.reload", args); f.file_gate->wait();
    f.responsive(); f.call("font.inc");
    f.file_gate->release(); resolve(std::move(reload), false); f.cleaned(1);
    f.file_gate->disarm();
    require(f.call("config.reload", args).at("ui").at("fontSize") == 22, "config retry applies validated data");

    f.file_gate->arm(); std::vector<ControlReply> reads;
    for (int i = 0; i < 8; ++i) reads.push_back(f.begin("config.reload", args));
    f.file_gate->wait(2); f.call("config.reload", args, "active", false); f.responsive();
    require(f.call("version").at("fileOperations").at("outstanding") == 8, "file work has bounded admission");
    for (auto& reply : reads) reply.cancel();
    f.file_gate->release(); for (auto& reply : reads) resolve(std::move(reply), false); f.cleaned(1);
    f.file_gate->disarm();
    { std::ofstream out(config); out << std::string(65537, ' '); }
    f.call("config.reload", args, "active", false);
    { std::ofstream out(config); out << std::string(32, '[') << "0" << std::string(32, ']'); }
    f.call("config.reload", args, "active", false);
#ifndef _WIN32
    const auto fifo = f.temporary.path / "config.fifo";
    require(::mkfifo(fifo.c_str(), 0600) == 0, "create nonregular config fixture");
    f.call("config.reload", {{"path", fs_string(fifo)}}, "active", false);
#endif
    f.cleaned(1);

    f.call("shellstead.attach");
    const auto image = f.temporary.path / "image.png";
    { std::ofstream out(image); out << "fixture"; }
    f.file_gate->arm(); auto open = f.begin("session.overlay.open", {{"image", fs_string(image)}}, f.root); f.file_gate->wait();
    f.call("session.overlay.open", {{"text", "must not replace reserved slot"}}, f.root, false);
    auto close = f.begin("session.overlay.close", {}, f.root); pending(close); f.responsive();
    f.file_gate->release(); resolve(std::move(open), false); resolve(std::move(close)); f.cleaned(1);
    f.file_gate->disarm();
    f.call("session.overlay.open", {{"image", fs_string(image)}}, f.root);
    f.call("session.overlay.close", {}, f.root);
    f.call("session.overlay.open", {{"image", fs_string(f.temporary.path / "missing")}}, f.root, false);
    f.cleaned(1);

    { std::ofstream out(config); out << "{\"theme\":\"dark\"}"; }
    auto window = f.call("window.new").at("id").get<std::string>();
    f.file_gate->arm(); reload = f.begin("config.reload", {{"window", window}, {"path", fs_string(config)}}); f.file_gate->wait();
    close = f.begin("window.close", {}, window); pending(close);
    f.file_gate->release(); resolve(std::move(reload), false); resolve(std::move(close)); f.cleaned(1);
    f.file_gate->arm(); reload = f.begin("config.reload", args); f.file_gate->wait();
    auto shutdown = std::async(std::launch::async, [&] { return f.state.shutdown(); });
    Release release{f.file_gate};
    eventually([&] { return f.call("version").at("fileOperations").at("stopping").get<bool>(); }, "file shutdown started");
    require(shutdown.wait_for(0ms) != std::future_status::ready, "shutdown joins active file operation outside model lock");
    f.responsive(); f.file_gate->release(); resolve(std::move(reload), false);
    require(shutdown.wait_for(5s) == std::future_status::ready, "file shutdown settles cancellation"); shutdown.get(); f.cleaned(1);
    std::cout << "PASS: bounded config/image work rejects stale, cancelled, oversized and nonregular input\n";
}
void companion_close_keeps_group_selection() {
    Fixture f;
    auto active_id = [&]() {
        for (const auto& s : f.sessions()) if (s.at("active").get<bool>()) return s.at("id").get<std::string>();
        return std::string{};
    };
    const auto second = f.call("session.new", {{"name", "swarm-root"}}).at("id").get<std::string>();
    std::vector<std::string> panels;
    for (int i = 0; i < 5; ++i) {
        panels.push_back(f.call("session.companion.new", {{"name", "p" + std::to_string(i + 2)}}, second).at("id").get<std::string>());
    }
    require(active_id() == panels.back(), "last companion should be active");
    f.call("session.close", {}, panels.back());
    f.cleaned(6);
    require(active_id() == panels[3], "closing active companion should select surviving sibling instead of unrelated root");
    f.call("session.close", {}, panels[3]);
    f.cleaned(5);
    require(active_id() == panels[2], "closing second companion should stay on remaining companion");
    for (int i = 0; i < 3; ++i) {
        f.call("session.close", {}, panels[i]);
        f.cleaned(4 - i);
    }
    require(active_id() == second, "closing last companion should select its parent session");
    f.call("session.close", {}, second);
    f.cleaned(1);
    std::cout << "PASS: closing companion panels preserves companion/parent selection within the workspace\n";
}
}
int main() {
    try { close_and_move(); rollback_recent_and_window(); capacity_cancellation_and_generation(); queued_close_and_shutdown(); child_requests_before_publication(); pane_slot_reservations(); bounded_file_operations(); companion_close_keeps_group_selection(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
