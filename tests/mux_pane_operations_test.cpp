#include "shellstead/mux.hpp"
#include "test_support.hpp"
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
using shellstead::test::eventually;
using shellstead::test::require;
using shellstead::test::TemporaryDirectory;
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    std::string pane, operation;
    bool entered = false, released = true;
    void arm(std::string p, std::string op) { std::scoped_lock lock(mutex); pane = std::move(p); operation = std::move(op); entered = false; released = false; }
    void before(const std::string& p, const std::string& op) {
        std::unique_lock lock(mutex);
        if (released || pane != p || operation != op) return;
        entered = true; changed.notify_all(); changed.wait(lock, [&] { return released; });
    }
    void wait() { std::unique_lock lock(mutex); require(changed.wait_for(lock, 5s, [&] { return entered; }), "operation entered gate"); }
    void release() { std::scoped_lock lock(mutex); released = true; changed.notify_all(); }
};
Json request(std::string cmd, Json args = Json::object(), const std::string& target = "active") {
    if (args.is_null()) args = Json::object();
    return {{"cmd", std::move(cmd)}, {"args", std::move(args)}, {"target", target}};
}
Json resolve(ControlReply reply, bool ok = true) {
    Json value;
    if (reply.completion.valid()) {
        require(reply.completion.wait_for(5s) == std::future_status::ready, "operation response deadline"); value = reply.completion.get();
    } else value = reply.response;
    if (value.value("ok", false) != ok) throw std::runtime_error("unexpected response: " + value.dump());
    return ok ? value.at("result") : value;
}
struct Fixture {
    TemporaryDirectory temporary;
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    MuxState state;
    std::string client, root;
    [[nodiscard]] MuxOptions options() const {
        MuxOptions value; value.cwd = fs_string(temporary.path); value.socket = fs_string(temporary.path / "unused.sock"); value.child_endpoint = value.socket;
#ifdef _WIN32
        auto shell = environment_value("COMSPEC"); value.shell = {shell.empty() ? "cmd.exe" : shell, "/D", "/Q"};
#else
        value.shell = {"/bin/sh", "-i"};
#endif
        value.before_pane_operation = [g = gate](const auto& p, const auto& op) { g->before(p, op); }; return value;
    }
    Fixture() : state(options()) {
        state.start(); client = call("shellstead.attach").at("client");
        root = call("tree").at("tree").at("workspaces")[0].at("sessions")[0].at("id");
    }
    ~Fixture() { gate->release(); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;
    Json call(const std::string& cmd, Json args = Json::object(), const std::string& target = "active", bool ok = true) {
        return resolve(state.dispatch(request(cmd, std::move(args), target)), ok);
    }
    Json snapshot(Json frames = Json::array()) { return call("shellstead.snapshot", {{"client", client}, {"frames", frames}}); }
    std::string create() { return call("session.new").at("id"); }
    Json session(const std::string& id) {
        const auto tree = call("tree").at("tree");
        for (const auto& win : tree.at("windows"))
            for (const auto& ws : win.at("workspaces")) for (const auto& s : ws.at("sessions")) if (s.at("id") == id) return s;
        throw std::runtime_error("fixture session missing");
    }
    std::string pane(const std::string& id, const std::string& role = "left") {
        const auto item = session(id);
        for (const auto& surface : item.at("surfaces")) if (surface.at("role") == role) return surface.at("paneID");
        throw std::runtime_error("fixture pane missing");
    }
    ControlReply capture(const std::string& pane_id) {
        return state.dispatch(request("shellstead.snapshot", {{"client", client}, {"frames", Json::array({{{"id", pane_id}}})}}));
    }
    void responsive() {
        const auto start = std::chrono::steady_clock::now();
        call("version"); call("session.status", {{"status", "idle"}}, root); snapshot(); state.tick();
        require(std::chrono::steady_clock::now() - start < 1s, "model control and tick remain responsive");
    }
    void close_with_capture(const std::string& pane_id, Json close_request) {
        gate->arm(pane_id, "frame"); auto captured = capture(pane_id); gate->wait();
        auto close = state.dispatch(close_request);
        require(close.completion.valid() && close.completion.wait_for(0ms) != std::future_status::ready, "close waits for detached pane lease");
        responsive();
        eventually([&] { return snapshot().dump().find(pane_id) == std::string::npos; }, "close or replacement removes pane from published metadata");
        const auto closed_revision = snapshot().at("revision");
        require(snapshot(Json::array({{{"id", pane_id}}})).at("frames").empty(), "detached pane rejects new captures");
        gate->release();
        auto old = resolve(std::move(captured)); require(old.at("frames")[0].at("id") == pane_id, "admitted capture retains its selected pane");
        require(old.at("revision") < closed_revision, "snapshot metadata remains at its admission revision");
        resolve(std::move(close));
    }
};
void capture_close_paths() {
    Fixture f;
    auto sid = f.create(); auto pid = f.pane(sid);
    f.close_with_capture(pid, request("session.close", {}, sid));
    sid = f.create(); f.call("session.split", {}, sid); pid = f.pane(sid, "right");
    f.close_with_capture(pid, request("session.split.close", {}, sid)); f.call("session.close", {}, sid);
    sid = f.create(); f.call("session.scratch", {{"mode", "show"}}, sid); pid = f.pane(sid, "scratch");
#ifdef _WIN32
    const std::string command = "ping -n 60 127.0.0.1 >NUL";
#else
    const std::string command = "sleep 60";
#endif
    f.close_with_capture(pid, request("session.scratch", {{"mode", "show"}, {"command", command}}, sid)); f.call("session.close", {}, sid);
    sid = f.create(); auto second = f.create(); pid = f.pane(sid);
    f.close_with_capture(pid, request("session.close.batch", {{"targets", Json::array({sid, second})}}));
    auto workspace = f.call("workspace.new", {{"name", "retire-space"}}).at("id").get<std::string>();
    sid = f.call("session.new", {{"workspace", workspace}}).at("id"); pid = f.pane(sid);
    f.close_with_capture(pid, request("workspace.close", {}, workspace));
    auto window = f.call("window.new").at("id").get<std::string>();
    f.call("quick", {{"window", window}, {"mode", "show"}}); pid = f.snapshot().at("quickPane");
    f.close_with_capture(pid, request("window.close", {}, window));

    // A second close of the parent must include an already-finishing overlay.
    sid = f.create(); auto overlay = f.call("session.overlay.open", {{"command", command}}, sid); pid = overlay.at("paneID");
    f.gate->arm(pid, "frame"); auto capture = f.capture(pid); f.gate->wait();
    auto waiter = f.state.dispatch(request("shellstead.wait", {}, overlay.at("jobID")));
    auto overlay_close = f.state.dispatch(request("session.overlay.close", {}, sid));
    auto parent_close = f.state.dispatch(request("session.close", {}, sid));
    f.state.tick();
    for (const auto* reply : {&overlay_close, &parent_close, &waiter})
        require(reply->completion.valid() && reply->completion.wait_for(0ms) != std::future_status::ready, "all close/wait replies retain overlay cleanup fence");
    f.responsive(); f.gate->release(); resolve(std::move(capture)); resolve(std::move(parent_close)); resolve(std::move(overlay_close));
    f.call("version"); require(resolve(std::move(waiter)).at("overlay").at("result") == "cancelled", "overlay waiter resolves after retirement");
    std::cout << "PASS: gated capture fences session/batch/workspace/window/Quick/split/scratch/overlay closure\n";
}
void text_resize_ordering_and_capacity() {
    Fixture f;
    auto sid = f.create(); const auto pid = f.pane(sid); const auto other = f.create();
    f.gate->arm(pid, "resize");
    auto resize = f.state.dispatch(request("shellstead.resize", {{"cols", 47}, {"rows", 13}}, pid)); f.gate->wait();
    auto snapshot = f.capture(pid);
    require(snapshot.completion.wait_for(0ms) != std::future_status::ready, "capture waits for earlier resize");
    f.call("session.text", {}, other); f.responsive();
    const auto unrelated = f.create(); f.call("session.close", {}, unrelated);
    auto close = f.state.dispatch(request("session.close", {}, sid));
    require(close.completion.wait_for(0ms) != std::future_status::ready, "close includes admitted resize and capture");
    f.gate->release(); resolve(std::move(resize));
    auto frame = resolve(std::move(snapshot)).at("frames")[0];
    require(frame.at("cols") == 47 && frame.at("rows") == 13, "capture observes admitted resize order"); resolve(std::move(close));

    // Saturate the operation queue with one gated pane, then cancel queued reads.
    const auto p = f.pane(other); f.gate->arm(p, "text");
    auto first = f.state.dispatch(request("session.text", {}, other)); f.gate->wait();
    std::vector<ControlReply> pending;
    for (int i = 0; i < 63; ++i) pending.push_back(f.state.dispatch(request("session.search", {{"query", "x"}}, other)));
    f.call("session.text", {}, other, false);
    const auto theme = f.snapshot().at("ui").at("theme");
    f.call("theme.set", {{"name", theme == "dark" ? "light" : "dark"}}, "active", false);
    require(f.snapshot().at("ui").at("theme") == theme, "failed theme admission leaves metadata unchanged");
    f.call("quick", {{"mode", "show"}}, "active", false);
    require(f.snapshot().at("quickPane") == "", "failed Quick operation admission rolls back new owner");
    f.responsive();
    for (auto& reply : pending) { require(bool(reply.cancel), "read request is cancellable"); reply.cancel(); }
    for (auto& reply : pending) resolve(std::move(reply), false);
    eventually([&] { return f.call("version").at("paneOperations").at("outstanding") == 1; }, "cancelled reads release admission and leases");
    f.call("session.text", {}, f.root);
    f.gate->release(); resolve(std::move(first));
    // Two independent viewers still obtain full first frames and their own cursor.
    auto a = f.snapshot(Json::array({{{"id", p}}})).at("frames")[0];
    auto second_client = f.call("shellstead.attach").at("client");
    auto b = f.call("shellstead.snapshot", {{"client", second_client}, {"frames", Json::array({{{"id", p}}})}}).at("frames")[0];
    require(a.at("full") && b.at("full"), "independent first frame cursors");
    std::cout << "PASS: resize/capture order, unrelated pane progress, bounded admission and cancellation\n";
}
void parent_close_during_scratch_retirement() {
    Fixture f;
    auto sid = f.create(); f.call("session.scratch", {{"mode", "show"}}, sid);
    auto old_pane = f.pane(sid, "scratch");
    f.gate->arm(old_pane, "frame"); auto capture = f.capture(old_pane); f.gate->wait();
    auto replacement = f.state.dispatch(request("session.scratch", {{"mode", "show"}, {"command", "echo replacement"}}, sid));
    eventually([&] { return f.pane(sid, "scratch") != old_pane; }, "replacement publishes a new scratch while old frame remains leased");
    auto close = f.state.dispatch(request("session.close", {}, sid));
    require(close.completion.valid() && close.completion.wait_for(0ms) != std::future_status::ready,
        "parent close includes old scratch cleanup after replacement publication");
    f.responsive(); f.gate->release(); resolve(std::move(capture)); resolve(std::move(replacement)); resolve(std::move(close));
    std::cout << "PASS: parent close retains old scratch cleanup while replacement completes\n";
}
void quick_prefs_exit_close_promote() {
    Fixture f;
    auto prefs = f.call("quick.prefs", {{"widthPercent", 55}, {"align", "left"}, {"pinned", true}}).at("quick");
    require(prefs.at("widthPercent") == 55 && prefs.at("heightPercent") == 48 &&
        prefs.at("align") == "left" && prefs.at("pinned") == true, "quick preferences merge defaults");
    f.call("quick.prefs", {{"hotkey", "bad\tkey"}}, "active", false);
    require(f.snapshot().at("quickPrefs").at("hotkey") == "Ctrl+`", "invalid quick preference update is atomic");
    const auto bad_token = f.call("quick", {{"mode", "show"}, {"activationToken", "bad\tkey"}}, "active", false);
    require(bad_token.value("error", std::string{}) == "activationToken must be at most 512 printable characters",
        "activation token rejects control characters");

    const auto first_window = f.call("window.list").at("selected").get<std::string>();
    require(f.call("window.list").at("windows")[0].at("clients") == 1, "window.list reports attached clients");
    auto snapshot_for = [&](const std::string& window_id) {
        return f.call("shellstead.snapshot", {{"client", f.client}, {"window", window_id}});
    };

    f.call("quick", {{"mode", "show"}, {"window", first_window}, {"activationToken", "token-1"}});
    const auto first_pane = snapshot_for(first_window).at("quickPane").get<std::string>();
    require(!first_pane.empty(), "quick pane created");
    require(snapshot_for(first_window).at("quickStatus") == "idle", "quick status published");
    require(snapshot_for(first_window).at("quickActivationToken") == "token-1" &&
        snapshot_for(first_window).at("quickActivationSeq").get<std::uint64_t>() >= 1,
        "activation token published to the owner window");

    const auto second_window = f.call("window.new").at("id").get<std::string>();
    const auto second_client = f.call("shellstead.attach", {{"window", second_window}}).at("client").get<std::string>();
    auto second_snapshot = [&] {
        return f.call("shellstead.snapshot", {{"client", second_client}, {"window", second_window}});
    };
    f.call("quick", {{"mode", "show"}, {"window", second_window}});
    require(second_snapshot().at("quickVisible") == true && snapshot_for(first_window).at("quickVisible") == false,
        "quick ownership transfers to the second window");
    f.call("quick", {{"mode", "toggle"}, {"window", first_window}});
    require(snapshot_for(first_window).at("quickVisible") == true && second_snapshot().at("quickVisible") == false,
        "toggle from a non-owner transfers quick instead of hiding it");
    require(snapshot_for(first_window).at("quickPane") == first_pane, "toggle reuses the retained quick pane");
    require(second_snapshot().contains("quickActivationToken") == false, "activation token is scoped to the owner window");

    // Exited quick is rejected by quick.type/promote before tick reaps the pane.
    f.call("quick.type", {{"text", "exit\n"}});
    bool exited = false;
    for (int i = 0; i < 400 && !exited; ++i) {
        auto reply = f.state.dispatch(request("quick.type", {{"text", ""}}));
        const Json value = reply.completion.valid() ? reply.completion.get() : reply.response;
        exited = !value.value("ok", true) && value.value("error", std::string{}) == "quick terminal has exited";
        if (!exited) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(exited, "quick.type rejects an exited pane");
    const auto rejected = f.call("quick.promote", {{"window", first_window}}, "active", false);
    require(rejected.value("error", std::string{}) == "quick terminal has exited", "promote rejects an exited quick pane");
    f.state.tick();
    require(snapshot_for(first_window).at("quickPane") == "" &&
        snapshot_for(first_window).at("quickVisible") == false, "tick reaps an exited quick pane and hides it");
    f.call("quick.close");
    f.call("quick.close");
    require(snapshot_for(first_window).at("quickPane") == "", "quick.close is idempotent");

    // Activation tokens expire after five seconds.
    f.call("quick", {{"mode", "show"}, {"window", first_window}, {"activationToken", "expire-me"}});
    require(snapshot_for(first_window).at("quickActivationToken") == "expire-me", "activation token stored for the owner");
    std::this_thread::sleep_for(std::chrono::milliseconds(5200));
    f.state.tick();
    require(snapshot_for(first_window).at("quickActivationToken") == "", "activation token expires after five seconds");
    const auto promoted_pane = snapshot_for(first_window).at("quickPane").get<std::string>();
    require(promoted_pane != first_pane, "quick respawns a fresh pane after exit");

    f.call("quick.type", {{"text", "echo promoted_marker\n"}});
    eventually([&] { return f.call("quick.text").at("text").get_ref<const std::string&>().find("promoted_marker") != std::string::npos; },
        "quick shell echoes the promotion marker");
    const auto promoted = f.call("quick.promote", {{"name", "promoted"}, {"window", first_window}, {"noSelect", true}});
    require(promoted.at("paneID") == promoted_pane, "promote keeps the pane id");
    require(snapshot_for(first_window).at("quickPane") == "", "promote resets quick");
    const auto promoted_id = promoted.at("id").get<std::string>();
    const auto promoted_node = f.session(promoted_id);
    require(promoted_node.at("name") == "promoted" && promoted_node.at("active") == false,
        "promoted session published without selection");
    require(promoted_node.at("surfaces")[0].at("paneID") == promoted_pane &&
        promoted_node.at("surfaces")[0].at("role") == "left", "promoted pane becomes the session primary");
    require(f.call("session.text", {{"window", first_window}}, promoted_id).at("text").get_ref<const std::string&>().find("promoted_marker") != std::string::npos,
        "promoted shell keeps its state");
    f.call("session.type", {{"text", "echo after_promote\n"}, {"pane", "quick"}, {"window", first_window}}, promoted_id);
    eventually([&] {
        return f.call("session.text", {{"pane", "left"}, {"window", first_window}}, promoted_id).at("text").get_ref<const std::string&>().find("after_promote") != std::string::npos;
    }, "promoted shell accepts the quick pane role");
    f.call("quick.type", {{"text", "x\n"}}, "active", false);
    std::cout << "PASS: quick preferences, activation, ownership transfer, exit hygiene, close and promotion\n";
}
void shutdown() {
    Fixture f;
    auto sid = f.create(); auto pid = f.pane(sid);
    f.gate->arm(pid, "text"); auto active = f.state.dispatch(request("session.text", {}, sid)); f.gate->wait();
    auto pending = f.capture(pid);
    auto shutdown = std::async(std::launch::async, [&] { return f.state.shutdown(); });
    const shellstead::test::ScopeExit release([gate = f.gate] { gate->release(); });
    eventually([&] { return f.call("version").at("paneOperations").at("stopping").get<bool>(); }, "operation shutdown started");
    resolve(std::move(pending), false); f.call("session.text", {}, sid, false); f.responsive();
    require(shutdown.wait_for(0ms) != std::future_status::ready, "shutdown waits for running pane lease");
    f.gate->release(); resolve(std::move(active)); require(shutdown.wait_for(5s) == std::future_status::ready, "shutdown joins pane operations");
    shutdown.get();
    std::cout << "PASS: shutdown cancels queued reads and joins active leases outside model lock\n";
}
}
int main() {
    try { capture_close_paths(); text_resize_ordering_and_capacity(); parent_close_during_scratch_retirement(); quick_prefs_exit_close_promote(); shutdown(); }
    catch (const std::exception& error) { std::cerr << "Mux pane operations: " << error.what() << '\n'; return EXIT_FAILURE; }
}
