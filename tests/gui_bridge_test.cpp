// Real Bridge worker and Qt event queue against a strict older/newer wire peer.
#include "bridge.hpp"
#include "gui_layout_store.hpp"
#include "webengine_plugin.hpp"
#include "window_activation.hpp"
#include "shellstead/ipc.hpp"
#include "test_support.hpp"
#include <QAction>
#include <QApplication>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QTemporaryDir>
#include <QTest>
#include <QSignalSpy>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <ranges>
#include <thread>
#include <utility>
#ifndef _WIN32
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
using namespace shellstead;
using shellstead::test::require;
struct Peer {
    std::mutex mutex;
    std::condition_variable gate;
    bool hold_next = false, hold_next_command = false, entered = false, released = true;
    bool capable = false, fail_next = false, invalid = false, saw_runs_format = false;
    bool reject_next_command = false, saw_unexpected_window_arg = false;
    bool reject_saved_window_on_attach = false;
    int versions = 0, attaches = 0, legacy_polls = 0, bootstrap_polls = 0, unchanged_polls = 0;
    int polls = 0, new_windows = 0, shutdowns = 0;
    std::uint64_t revision = 5, offered = 0, activation = 42;
    std::string run_id = "run-1";
    std::vector<std::string> panes{"pane"};
    std::vector<std::pair<std::string, int>> scrolls;
    std::vector<Json> wheels;
    std::size_t cell_bytes = 1;
    std::map<std::string, std::uint64_t> since;
    Json respond(const Json& request) {
        std::unique_lock lock(mutex);
        const auto command = request.at("cmd").get<std::string>();
        const auto args = request.value("args", Json::object());
        if (command == "version") {
            ++versions;
            if (!args.empty()) { invalid = true; return failure("older version rejects unknown arguments"); }
            return success({{"capabilities", capable
                ? Json::array({"snapshot-metadata-cursor", "snapshot-frame-runs", "semantic-wheel"})
                : Json::array()}});
        }
        if (command == "shellstead.wheel") {
            wheels.push_back({{"target", request.value("target", std::string{})}, {"args", args}});
            return success({{"route", "viewport"}, {"rows", 0}});
        }
        if (command == "shellstead.attach") {
            if (reject_saved_window_on_attach && args.contains("window") && args.at("window") == "window") {
                return failure("window not found");
            }
            ++attaches; offered = 0; return success({{"client", "lease-" + std::to_string(attaches)}, {"window", "window"}, {"protocol", 1}});
        }
        if (command == "shellstead.detach") return success();
        if (command == "window.new") {
            if (args.contains("window")) { saw_unexpected_window_arg = true; return failure("invalid argument: window"); }
            ++new_windows;
            return success({{"id", "window-2"}});
        }
        if (command == "window.select") {
            if (args.value("window", "") != "window") { invalid = true; return failure("expected injected window"); }
            if (reject_next_command) { reject_next_command = false; return failure("transient command error"); }
            if (hold_next_command) {
                hold_next_command = false; entered = true; gate.notify_all(); gate.wait(lock, [&] { return released; });
            }
            return success();
        }
        if (command == "shellstead.scroll") {
            scrolls.emplace_back(request.value("target", std::string{}), args.at("rows").get<int>());
            return success();
        }
        if (command == "shellstead.shutdown") {
            if (args.contains("window")) { saw_unexpected_window_arg = true; return failure("invalid argument: window"); }
            ++shutdowns;
            return success();
        }
        if (command != "shellstead.snapshot") { invalid = true; return failure("unexpected fixture command"); }
        ++polls;
        if (fail_next) { fail_next = false; return failure("viewer lease expired; attach again"); }
        if (!capable && (args.contains("sinceRevision") || args.contains("frameFormat"))) {
            invalid = true; return failure("older snapshot rejects sinceRevision or frameFormat");
        }
        if (capable && args.value("frameFormat", "") == "runs") saw_runs_format = true;
        const bool opt_in = args.contains("sinceRevision");
        const bool metadata = !opt_in || args.at("sinceRevision") != revision || offered != revision;
        Json data = {{"revision", revision}, {"run", run_id}, {"window", "window"}, {"frames", Json::array()}};
        if (opt_in) {
            data.emplace("metadataIncluded", metadata);
            if (args.at("sinceRevision") == 0) ++bootstrap_polls;
            if (!metadata) ++unchanged_polls;
        } else ++legacy_polls;
        if (metadata) {
            offered = revision;
            Json surfaces = Json::array(); for (const auto& id : panes) surfaces.push_back({{"paneID", id}});
            const Json session = {{"id", "session"}, {"active", true}, {"companions", Json::array()}, {"surfaces", surfaces}};
            const Json workspace = {{"id", "workspace"}, {"sessions", Json::array({session})}};
            data.update({{"activation", activation}, {"ui", {{"fontSize", revision + 10}}}, {"geometry", Json::object()}, {"windowName", "fixture"},
                {"tree", {{"workspaces", Json::array({workspace})}}},
                {"dialogs", Json::array({{{"id", "dialog"}, {"kind", "ask"}, {"args", {{"title", "retain me"}}}}})},
                {"quickPane", "quick"}, {"quickVisible", true}, {"notifications", Json::array()}});
        }
        for (const auto& frame : args.at("frames")) {
            if (!std::ranges::contains(panes, frame.at("id").get_ref<const std::string&>())) continue;
            since[frame.at("id")] = frame.at("since");
            const bool use_runs = capable && args.value("frameFormat", "") == "runs";
            Json line = use_runs
                ? Json{{"y", 0}, {"runs", Json::array({Json::array({std::string(cell_bytes, 'x')})})}}
                : Json{{"y", 0}, {"cells", Json::array({Json::array({std::string(cell_bytes, 'x'), 0, 0, 0, 0})})}};
            Json payload = {{"id", frame.at("id")}, {"revision", revision},
                {"cols", 1}, {"rows", 1}, {"full", frame.at("since") == 0},
                {"lines", Json::array({std::move(line)})}, {"cursor", Json::object()}};
            if (use_runs) {
                payload.emplace("frameFormat", "runs");
                payload.emplace("defaultFg", 0xE4E9F2U);
                payload.emplace("defaultBg", 0x10151EU);
            }
            data.at("frames").push_back(std::move(payload));
        }
        if (hold_next) {
            hold_next = false; entered = true; gate.notify_all(); gate.wait(lock, [&] { return released; });
        }
        return success(std::move(data));
    }
    template<class F> auto inspect(F function) { std::scoped_lock lock(mutex); return function(*this); }
    void release() { std::scoped_lock lock(mutex); released = true; gate.notify_all(); }
};
void run(bool capable) {
    QTemporaryDir directory; require(directory.isValid(), "fixture directory");
    Peer peer; peer.capable = capable;
    ServerOptions options;
    options.socket_path = (directory.path() + "/unused.sock").toStdString();
    options.token_path = (directory.path() + "/token").toStdString();
    options.unix_enabled = false;
    options.tcp_port = std::uint16_t{0};
    ControlServer server(options, [&](const Json& request) { return peer.respond(request); });
    server.start();
    Bridge bridge("tcp://127.0.0.1:" + std::to_string(server.tcp_port()), read_token(options.token_path), "window");
    const shellstead::test::ScopeExit release([&] { peer.release(); }); // unblock the server before Bridge/server destructors on any failure
    auto wait = [](auto check, const char* message) { require(QTest::qWaitFor(check, 5000), message); };
    wait([&] { return bridge.connected() && !bridge.selectedSession().isEmpty(); }, "bridge bootstrap");
    require(bridge.supportsSemanticWheel() == capable, "semantic-wheel capability must follow the peer");
    require(bridge.ui().value("fontSize").toInt() == 15 && bridge.dialogs().size() == 1, "initial metadata applied");
    wait([&] { return peer.inspect([&](auto& p) { return capable ? p.unchanged_polls >= 3 : p.legacy_polls >= 3; }); }, "repeated snapshot polls");
    require(bridge.dialogs().size() == 1 && bridge.quickVisible() && bridge.selectedSession().value("id") == "session", "omitted metadata retains GUI state");
    bridge.addSurface("pane");
    wait([&] { return !bridge.cachedFrame("pane").isEmpty(); }, "frames delivered alongside omitted metadata");
    require(bridge.diagnostics().value("cacheEntries").toInt() == 1, "one subscribed pane cached");
    peer.inspect([](auto& p) { ++p.revision; });
    wait([&] { return bridge.ui().value("fontSize").toInt() == 16; }, "metadata revision applied");
    // A transient snapshot error must NOT clear cached frames or emit frameReset.
    // Reattach still negotiates again (including capability changes) and clears stale window IDs.
    QSignalSpy resets(&bridge, &Bridge::frameReset);
    QSignalSpy activations(&bridge, &Bridge::windowActivationRequested);
    peer.inspect([&](auto& p) {
        p.capable = !capable;
        p.fail_next = true;
        p.reject_saved_window_on_attach = true;
    });
    wait([&] { return peer.inspect([](auto& p) { return p.attaches >= 2; }); }, "reconnect bootstrap");
    require(resets.empty(), "transient snapshot error must emit 0 frameReset signals");
    require(!bridge.cachedFrame("pane").isEmpty(), "transient snapshot error must retain cached frame");
    require(activations.empty(), "initial snapshot and reconnect must not emit spurious windowActivationRequested");
    wait([&] { return bridge.supportsSemanticWheel() == !capable; }, "reconnect renegotiates semantic-wheel capability");
    peer.inspect([](auto& p) { p.reject_saved_window_on_attach = false; });
    wait([&] { return peer.inspect([&](auto& p) { return !capable ? p.unchanged_polls >= 3 : p.legacy_polls >= 3; }); }, "renegotiated polling");
    peer.inspect([&](auto& p) {
        require(!p.invalid && p.versions == 2 && p.attaches == 2, "each attach negotiates without unknown arguments");
        require(p.saw_runs_format, "capable peer negotiated snapshot-frame-runs");
        require(p.bootstrap_polls >= 1, "capable attach resets metadata cursor to zero");
    });
    require(bridge.ui().value("fontSize").toInt() == 16 && bridge.dialogs().size() == 1, "same-revision reconnect restores GUI metadata");
    // A daemon run ID change must reset frame cache exactly once per surface
    // and re-baseline the activation counter without stealing focus.
    peer.inspect([](auto& p) { p.run_id = "run-2"; ++p.revision; p.activation = 43; });
    wait([&] { return resets.count() >= 1 && bridge.runId() == QStringLiteral("run-2"); }, "run change resets frame cache");
    require(resets.count() == 1, "run change emits exactly one frameReset per surface");
    require(activations.empty(), "run change re-baselines activation counter without spurious focus steal");
    peer.inspect([](auto& p) { ++p.revision; p.activation = 44; });
    wait([&] { return activations.count() >= 1; }, "activation increment fires within the same run");
    require(activations.count() == 1, "activation increment emits exactly one windowActivationRequested");
    wait([&] { return !bridge.cachedFrame("pane").isEmpty(); }, "new run delivers fresh full frame");
    bridge.removeSurface("pane");
    require(bridge.cachedFrame("pane").isEmpty(), "last unsubscribe immediately retires cache");
    if (capable) {
        bridge.addSurface("pane"); bridge.addSurface("pane");
        wait([&] { return !bridge.cachedFrame("pane").isEmpty(); }, "shared pane cached");
        bridge.removeSurface("pane");
        require(!bridge.cachedFrame("pane").isEmpty(), "one of two subscriptions cannot evict a shared pane");
        bridge.removeSurface("pane");
        peer.inspect([](auto& p) { ++p.revision; p.hold_next = true; p.entered = false; p.released = false; });
        bridge.addSurface("pane");
        wait([&] { return peer.inspect([](auto& p) { return p.entered; }); }, "old full response held");
        QSignalSpy frames(&bridge, &Bridge::frameReceived);
        bridge.removeSurface("pane"); bridge.addSurface("pane");
        const auto latest = peer.inspect([](auto& p) { return ++p.revision; });
        peer.release();
        wait([&] { return !frames.empty(); }, "resubscribed full frame received");
        const QVariantMap firstFrame = frames.at(0).at(1).toMap();
        require(firstFrame.value("revision").toULongLong() == latest, "late full response cannot resurrect an old subscription");
        require(firstFrame.value("full").toBool(), "resubscription starts with a full frame");

        peer.inspect([](auto& p) { p.hold_next = true; p.entered = false; p.released = false; });
        wait([&] { return peer.inspect([](auto& p) { return p.entered; }); }, "snapshot gate entered before GUI stall");
        const auto before_stall = peer.inspect([](auto& p) { return p.polls; }); peer.release();
        // Intentionally do not process GUI events: prove capture cannot accumulate queued invocations.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (bridge.diagnostics().value("pendingUpdates").toInt() == 0) {
            require(std::chrono::steady_clock::now() < deadline, "GUI delivery queued"); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        require(peer.inspect([&](auto& p) { return p.polls == before_stall; }), "blocked GUI leaves exactly one pending delivery and no capture backlog");
        require(bridge.diagnostics().value("pendingUpdates").toInt() == 1, "bounded GUI delivery count");
        peer.inspect([](auto& p) { ++p.revision; p.panes.clear(); });
        wait([&] { return bridge.cachedFrame("pane").isEmpty(); }, "authoritative closed pane retires even while UI still subscribes");
        bridge.removeSurface("pane");

        std::string previous;
        for (int i = 0; i < 500; ++i) {
            const auto id = "churn-" + std::to_string(i);
            peer.inspect([&](auto& p) { p.panes = {id}; ++p.revision; });
            if (!previous.empty()) bridge.removeSurface(QString::fromStdString(previous));
            bridge.addSurface(QString::fromStdString(id));
            wait([&] { return !bridge.cachedFrame(QString::fromStdString(id)).isEmpty(); }, "churn pane frame");
            require(bridge.diagnostics().value("cacheEntries").toInt() == 1, "churn retains only the current referenced pane");
            previous = id;
        }
        bridge.removeSurface(QString::fromStdString(previous));
        peer.inspect([](auto& p) { p.panes.clear(); for (int i = 0; i < 64; ++i) p.panes.push_back("many-" + std::to_string(i)); ++p.revision; });
        for (int i = 0; i < 64; ++i) bridge.addSurface(QString::fromStdString("many-" + std::to_string(i)));
        wait([&] { return peer.inspect([](auto& p) { for (int i = 0; i < 64; ++i) if (!p.since.contains("many-" + std::to_string(i))) return false; return true; }); }, "round robin serves more than 32 subscriptions");
        require(bridge.diagnostics().value("cacheEntries").toInt() <= 32, "cache entry budget enforced with active subscribers");
        for (int i = 0; i < 64; ++i) bridge.removeSurface(QString::fromStdString("many-" + std::to_string(i)));
        require(bridge.diagnostics().value("cacheEntries").toInt() == 0, "all unsubscribed caches retired");

        bool oversized_seen = false;
        auto connection = QObject::connect(&bridge, &Bridge::frameReceived, &bridge, [&](const QString& id, const QVariantMap&) {
            if (id != "oversized") return;
            oversized_seen = true; bridge.removeSurface(id);
        });
        peer.inspect([](auto& p) { p.panes = {"oversized"}; p.cell_bytes = 17 * 1024 * 1024; ++p.revision; });
        bridge.addSurface("oversized");
        if (!QTest::qWaitFor([&] { return oversized_seen; }, 5000))
            throw std::runtime_error("oversized frame delivery: " + bridge.error().toStdString());
        QObject::disconnect(connection);
        require(bridge.diagnostics().value("cacheEncodedBytes").toLongLong() == 0 && bridge.cachedFrame("oversized").isEmpty(), "encoded byte budget cannot retain an oversized frame");

        auto* tray = bridge.findChild<QSystemTrayIcon*>();
        require(tray != nullptr && tray->contextMenu() != nullptr, "tray context menu created");
        const auto actions = tray->contextMenu()->actions();
        QAction* showAction = nullptr;
        QAction* quitAction = nullptr;
        QAction* shutdownAction = nullptr;
        for (auto* action : actions) {
            if (action->text().contains(QStringLiteral("Show Window"))) showAction = action;
            if (action->text().contains(QStringLiteral("Quit Window"))) quitAction = action;
            if (action->text().contains(QStringLiteral("Stop Daemon"))) shutdownAction = action;
        }
        require(showAction != nullptr && quitAction != nullptr && shutdownAction != nullptr, "tray menu actions present");
        QSignalSpy activationSpy(&bridge, &Bridge::windowActivationRequested);
        showAction->trigger();
        require(activationSpy.count() == 1, "tray Show Window activates window");

        QSignalSpy finishedSpy(&bridge, &Bridge::commandFinished);
        bridge.command(QStringLiteral("window.new"), {});
        wait([&] { return finishedSpy.count() >= 1; }, "window.new finished");
        require(finishedSpy.last().at(0).toString() == QStringLiteral("window.new") &&
                finishedSpy.last().at(1).toMap().value(QStringLiteral("result")).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("window-2"),
            "window.new executed without window arg injection");

        // Hold the command lane directly (holding a snapshot no longer blocks commands
        // now that Bridge uses two dedicated persistent connections).
        peer.inspect([](auto& p) { p.hold_next_command = true; p.entered = false; p.released = false; });
        bridge.command(QStringLiteral("window.select"), {}, QStringLiteral("window"));
        wait([&] { return peer.inspect([](const auto& p) { return p.entered; }); }, "hold command lane before scroll coalescing");
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", 2}}, QStringLiteral("pane-1"));
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", 3}}, QStringLiteral("pane-1"));
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", -1}}, QStringLiteral("pane-2"));
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", 1}}, QStringLiteral("pane-2"));
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", -2}}, QStringLiteral("pane-2"));
        peer.release();
        wait([&] { return peer.inspect([](const auto& p) { return p.scrolls.size() >= 2; }); }, "coalesced scroll commands dispatched");
        peer.inspect([](const auto& p) {
            const std::vector<std::pair<std::string, int>> expected{{"pane-1", 5}, {"pane-2", -2}};
            require(p.scrolls == expected, "consecutive shellstead.scroll commands should coalesce per target and drop zero-sum sequences");
        });

        const auto wheel_count = peer.inspect([](const auto& p) { return p.wheels.size(); });
        const auto scroll_count = peer.inspect([](const auto& p) { return p.scrolls.size(); });
        peer.inspect([](auto& p) { p.hold_next_command = true; p.entered = false; p.released = false; });
        bridge.command(QStringLiteral("window.select"), {}, QStringLiteral("window"));
        wait([&] { return peer.inspect([](const auto& p) { return p.entered; }); }, "hold command lane before wheel coalescing");
        auto wheel = [&](const char* target, int rows, double x, double y, int mods = 0) {
            bridge.command(QStringLiteral("shellstead.wheel"),
                {{QStringLiteral("rows"), rows}, {QStringLiteral("x"), x}, {QStringLiteral("y"), y},
                 {QStringLiteral("cellWidth"), 10.0}, {QStringLiteral("cellHeight"), 20.0},
                 {QStringLiteral("mods"), mods}},
                QString::fromLatin1(target));
        };
        wheel("pane-1", -2, 5, 5);
        wheel("pane-1", -3, 6, 5);          // same sign + quantized cell: merge to -5
        wheel("pane-1", 2, 5, 5);           // sign change: new command
        wheel("pane-1", 3, 15, 5);          // cell change: new command
        wheel("pane-2", -1, 5, 5);
        wheel("pane-2", -2, 5, 5, 1);       // modifier change: new command
        wheel("pane-4", -200, 5, 5);
        wheel("pane-4", -100, 5, 5);        // sum beyond +-256: new command, no row dropped
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", 2}}, QStringLiteral("pane-5"));
        wheel("pane-5", -1, 5, 5);
        wheel("pane-5", -2, 5, 5);          // same signature: merge to -3
        bridge.command(QStringLiteral("shellstead.scroll"), {{"rows", 2}}, QStringLiteral("pane-5"));
        peer.release();
        require(QTest::qWaitFor([&] { return peer.inspect([&](const auto& p) {
                    return p.wheels.size() >= wheel_count + 8 && p.scrolls.size() >= scroll_count + 2;
                }); }, 5000), "coalesced wheel commands dispatched");
        peer.inspect([&](const auto& p) {
            const std::vector<std::pair<std::string, int>> expected{
                {"pane-1", -5}, {"pane-1", 2}, {"pane-1", 3},
                {"pane-2", -1}, {"pane-2", -2}, {"pane-4", -200}, {"pane-4", -100}, {"pane-5", -3}};
            std::vector<std::pair<std::string, int>> actual;
            for (std::size_t i = wheel_count; i < p.wheels.size(); ++i) {
                actual.emplace_back(p.wheels[i].at("target").template get<std::string>(),
                                    p.wheels[i].at("args").value("rows", 0));
            }
            require(actual == expected, "wheel coalescing/merge-boundary sequence mismatch");
            const auto& last = p.wheels.back().at("args");
            require(last.value("mods", -1) == 0 && last.value("cellWidth", 0.0) == 10.0 &&
                    last.value("cellHeight", 0.0) == 20.0 && last.value("x", 0.0) == 5.0,
                "merged wheel must retain the matching signature");
            require(p.scrolls.size() == scroll_count + 2, "wheel and scroll commands must never merge");
        });

        // Geometry-free wheel commands may coalesce; partial/invalid geometry must not.
        const auto geometry_start = peer.inspect([](const auto& p) { return p.wheels.size(); });
        peer.inspect([](auto& p) { p.hold_next_command = true; p.entered = false; p.released = false; });
        bridge.command(QStringLiteral("window.select"), {}, QStringLiteral("window"));
        wait([&] { return peer.inspect([](const auto& p) { return p.entered; }); }, "hold command lane before geometry-free wheel coalescing");
        bridge.command(QStringLiteral("shellstead.wheel"), {{"rows", -1}, {"mods", 0}}, QStringLiteral("pane-6"));
        bridge.command(QStringLiteral("shellstead.wheel"), {{"rows", -2}, {"mods", 0}}, QStringLiteral("pane-6"));
        peer.release();
        require(QTest::qWaitFor([&] { return peer.inspect([&](const auto& p) { return p.wheels.size() >= geometry_start + 1; }); }, 5000),
            "geometry-free wheel dispatched");
        peer.inspect([&](const auto& p) {
            require(p.wheels.back().at("target").template get<std::string>() == "pane-6" &&
                    p.wheels.back().at("args").value("rows", 0) == -3,
                "geometry-free wheel commands must coalesce");
        });

        // Hostile direct callers must not trip nlohmann type errors or signed overflow.
        const auto hostile_start = peer.inspect([](const auto& p) { return p.wheels.size(); });
        bridge.command(QStringLiteral("shellstead.wheel"),
            {{"rows", std::numeric_limits<qint64>::max()}, {"mods", 0}}, QStringLiteral("pane-7"));
        bridge.command(QStringLiteral("shellstead.wheel"),
            {{"rows", QStringLiteral("hostile")}, {"mods", 0}}, QStringLiteral("pane-7"));
        bridge.command(QStringLiteral("shellstead.wheel"),
            {{"rows", -1}, {"x", QStringLiteral("bad")}, {"y", 0}, {"cellWidth", 8}, {"cellHeight", 18}},
            QStringLiteral("pane-7"));
        require(QTest::qWaitFor([&] { return peer.inspect([&](const auto& p) { return p.wheels.size() >= hostile_start + 3; }); }, 5000),
            "hostile wheel commands dispatched without aborting");
        require(bridge.connected() && bridge.error().isEmpty(), "hostile wheel input must not disconnect the bridge");

        peer.inspect([](auto& p) { p.reject_next_command = true; });
        bridge.command(QStringLiteral("window.select"), {}, QStringLiteral("window"));
        wait([&] { return bridge.error() == QStringLiteral("transient command error"); }, "transient command error reported");
        bridge.command(QStringLiteral("window.select"), {}, QStringLiteral("window"));
        wait([&] { return bridge.error().isEmpty() && peer.inspect([](const auto& p) { return !p.reject_next_command; }); }, "succeeding command clears stale error");

        QSignalSpy closedSpy(&bridge, &Bridge::windowClosedRequested);
        quitAction->trigger();
        require(closedSpy.count() == 1, "tray Quit Window requests GUI close without shutting down daemon");
        shutdownAction->trigger();
        wait([&] { return closedSpy.count() >= 2 && peer.inspect([](const auto& p) { return p.shutdowns == 1; }); }, "tray Stop Daemon & Exit stops daemon and exits GUI");
        peer.inspect([](const auto& p) {
            require(!p.saw_unexpected_window_arg && !p.invalid && p.new_windows == 1 && p.shutdowns == 1, "schema-driven window arg filtering verified");
        });
        std::cout << "PASS: stale subscriptions, shared references, delayed GUI, 500-pane churn, 64 subscriptions, tray menu, window.new and shutdown\n";
    }
    std::cout << "PASS: real GUI bridge " << (capable ? "new-to-old" : "old-to-new") << " negotiation, unchanged metadata, frames and reconnect\n";
}
void test_window_activation() {
    activate_window_preserving_state(nullptr);

    QWindow maximized_window;
    maximized_window.setGeometry(140, 95, 920, 560);
    maximized_window.setWindowStates(Qt::WindowMaximized);
    activate_window_preserving_state(&maximized_window);
    QCoreApplication::processEvents();
    require(maximized_window.isVisible(), "hidden maximized window was not shown on activation");
    require(maximized_window.windowStates().testFlag(Qt::WindowMaximized), "showing maximized window lost Qt::WindowMaximized");
    require(!maximized_window.windowStates().testFlag(Qt::WindowMinimized), "activated window remained minimized");

    maximized_window.setWindowStates(Qt::WindowMinimized | Qt::WindowMaximized);
    activate_window_preserving_state(&maximized_window);
    QCoreApplication::processEvents();
    require(maximized_window.windowStates().testFlag(Qt::WindowMaximized), "restoring minimized maximized window lost Qt::WindowMaximized");
    require(!maximized_window.windowStates().testFlag(Qt::WindowMinimized), "minimized window was not unminimized on activation");

    QWindow fullscreen_window;
    fullscreen_window.setGeometry(120, 80, 800, 600);
    fullscreen_window.setWindowStates(Qt::WindowFullScreen);
    activate_window_preserving_state(&fullscreen_window);
    QCoreApplication::processEvents();
    require(fullscreen_window.isVisible(), "hidden fullscreen window was not shown on activation");
    require(fullscreen_window.windowStates().testFlag(Qt::WindowFullScreen), "activating fullscreen window lost Qt::WindowFullScreen");

    QWindow normal_window;
    normal_window.setGeometry(180, 125, 860, 540);
    normal_window.setVisible(true);
    QCoreApplication::processEvents();
    const QRect before = normal_window.geometry();
    activate_window_preserving_state(&normal_window);
    QCoreApplication::processEvents();
    require(normal_window.size() == QSize(860, 540), "activating window altered manually sized dimensions");
    require(normal_window.geometry() == before, "activating window changed manually set geometry");
    std::cout << "PASS: window activation preserves window states and geometry\n";
}
void test_dashboard_companions() {
    QTemporaryDir directory; require(directory.isValid(), "companion fixture directory");
    Peer peer; peer.capable = true;
    ServerOptions options;
    options.socket_path = (directory.path() + "/unused.sock").toStdString();
    options.token_path = (directory.path() + "/token").toStdString();
    options.unix_enabled = false;
    options.tcp_port = std::uint16_t{0};
    ControlServer server(options, [&](const Json& request) {
        if (request.at("cmd") != "shellstead.snapshot") return peer.respond(request);
        const auto args = request.value("args", Json::object());
        const bool opt_in = args.contains("sinceRevision");
        const bool metadata = !opt_in || args.at("sinceRevision") != peer.revision;
        Json data = {{"revision", peer.revision}, {"window", "window"}, {"frames", Json::array()}};
        if (opt_in) data.emplace("metadataIncluded", metadata);
        if (metadata) {
            const Json companions = Json::array({
                {{"id", "p2"}, {"name", "panel 2"}, {"parentID", "session"}, {"active", false}, {"companions", Json::array()}, {"surfaces", Json::array({{{"paneID", "pane-2"}}})}},
                {{"id", "p3"}, {"name", "panel 3"}, {"parentID", "session"}, {"active", false}, {"companions", Json::array()}, {"surfaces", Json::array({{{"paneID", "pane-3"}}})}},
                {{"id", "p4"}, {"name", "panel 4"}, {"parentID", "session"}, {"active", true},  {"companions", Json::array()}, {"surfaces", Json::array({{{"paneID", "pane-4"}}})}}
            });
            const Json session = {{"id", "session"}, {"name", "shell"}, {"active", false}, {"companions", companions}, {"surfaces", Json::array({{{"paneID", "pane"}}})}};
            const Json workspace1 = {{"id", "workspace"}, {"name", "ws-one"}, {"tint", "#4a9eff"}, {"flagged", true}, {"sessions", Json::array({session})}};
            const Json comp2 = Json::array({
                {{"id", "p5"}, {"name", "panel 5"}, {"parentID", "s2"}, {"active", false}, {"companions", Json::array()}, {"surfaces", Json::array({{{"paneID", "pane-5"}}})}}
            });
            const Json session2 = {{"id", "s2"}, {"name", "shell-2"}, {"active", false}, {"companions", comp2}, {"surfaces", Json::array({{{"paneID", "pane-s2"}}})}};
            const Json workspace2 = {{"id", "ws-two"}, {"name", "ws-two"}, {"sessions", Json::array({session2})}};
            data.update({{"activation", 0}, {"ui", {{"fontSize", 14}}}, {"geometry", Json::object()}, {"windowName", "fixture"},
                {"tree", {{"workspaces", Json::array({workspace1, workspace2})}}},
                {"dialogs", Json::array()}, {"quickPane", "quick"}, {"quickVisible", false}, {"notifications", Json::array()}});
        }
        return success(std::move(data));
    });
    server.start();
    Bridge bridge("tcp://127.0.0.1:" + std::to_string(server.tcp_port()), read_token(options.token_path), "window");
    auto wait = [](auto check, const char* message) { require(QTest::qWaitFor(check, 5000), message); };
    wait([&] { return bridge.connected() && !bridge.selectedSession().isEmpty(); }, "companion dashboard bootstrap");
    const auto dash = bridge.dashboard();
    require(dash.size() == 6, "dashboard must include all workspaces, root sessions, and companions");
    const QVariantMap dash0 = dash.at(0).toMap();
    const QVariantMap dash1 = dash.at(1).toMap();
    const QVariantMap dash2 = dash.at(2).toMap();
    const QVariantMap dash3 = dash.at(3).toMap();
    const QVariantMap dash4 = dash.at(4).toMap();
    const QVariantMap dash5 = dash.at(5).toMap();
    require(dash0.value(QStringLiteral("id")) == QStringLiteral("session") &&
            dash1.value(QStringLiteral("id")) == QStringLiteral("p2") &&
            dash2.value(QStringLiteral("id")) == QStringLiteral("p3") &&
            dash3.value(QStringLiteral("id")) == QStringLiteral("p4") &&
            dash4.value(QStringLiteral("id")) == QStringLiteral("s2") &&
            dash5.value(QStringLiteral("id")) == QStringLiteral("p5"),
        "dashboard entry ordering mismatch");
    require(dash0.value(QStringLiteral("workspaceID")) == QStringLiteral("workspace") &&
            dash0.value(QStringLiteral("workspaceName")) == QStringLiteral("ws-one") &&
            dash0.value(QStringLiteral("workspaceTint")) == QStringLiteral("#4a9eff") &&
            dash0.value(QStringLiteral("workspaceFlagged")).toBool() &&
            dash0.value(QStringLiteral("parentName")).toString().isEmpty(),
        "dashboard root session missing workspace metadata");
    require(dash1.value(QStringLiteral("workspaceID")) == QStringLiteral("workspace") &&
            dash1.value(QStringLiteral("workspaceName")) == QStringLiteral("ws-one") &&
            dash1.value(QStringLiteral("parentName")) == QStringLiteral("shell"),
        "dashboard companion missing workspace or parent metadata");
    require(dash4.value(QStringLiteral("workspaceID")) == QStringLiteral("ws-two") &&
            dash4.value(QStringLiteral("workspaceName")) == QStringLiteral("ws-two") &&
            dash5.value(QStringLiteral("workspaceID")) == QStringLiteral("ws-two") &&
            dash5.value(QStringLiteral("parentName")) == QStringLiteral("shell-2"),
        "dashboard second workspace metadata mismatch");
    require(bridge.selectedSession().value(QStringLiteral("id")) == QStringLiteral("p4"), "active companion selected");
    std::cout << "PASS: dashboard includes root sessions and companion panels\n";
}
void test_webengine_status_and_overrides() {
    WebEnginePluginStatus matched;
    matched.available = true;
    matched.qtRuntimeVersion = QStringLiteral("6.10.2");
    matched.webEngineVersion = QStringLiteral("6.10.2");
    matched.chromiumVersion = QStringLiteral("134.0.6998.208");
    matched.pluginQtVersion = QStringLiteral("6.10.2");
    matched.pluginAppVersion = QStringLiteral(SHELLSTEAD_FULL_VERSION);
    require(format_webengine_summary(matched) ==
                QStringLiteral("Loaded · Qt WebEngine 6.10.2 (Chromium 134.0.6998.208)"),
            "matching WebEngine summary mismatch");

    WebEnginePluginStatus patchMismatch = matched;
    patchMismatch.versionMismatch = true;
    patchMismatch.webEngineVersion = QStringLiteral("6.10.3");
    require(format_webengine_summary(patchMismatch) ==
                QStringLiteral("Loaded · Qt WebEngine 6.10.3 (Chromium 134.0.6998.208; host Qt 6.10.2)"),
            "patch-mismatched WebEngine summary mismatch");

    WebEnginePluginStatus pluginMismatch = matched;
    pluginMismatch.versionMismatch = true;
    pluginMismatch.pluginAppVersion = QStringLiteral("0.4.9");
    require(format_webengine_summary(pluginMismatch) ==
                QStringLiteral("Loaded · Qt WebEngine 6.10.2 (Chromium 134.0.6998.208; plugin v0.4.9)"),
            "plugin-version-mismatched WebEngine summary mismatch");

    WebEnginePluginStatus failed;
    failed.failed = true;
    failed.diagnostic = QStringLiteral("Incompatible Qt library (6.11.0)");
    require(format_webengine_summary(failed) ==
                QStringLiteral("Unavailable — Incompatible Qt library (6.11.0)"),
            "failed WebEngine summary mismatch");

    WebEnginePluginStatus notInstalled;
    require(format_webengine_summary(notInstalled) == QStringLiteral("Not installed"),
            "not-installed WebEngine summary mismatch");

    const QByteArray previousEnv = qgetenv("SHELLSTEAD_WEBENGINE_PLUGIN");
    const bool hadEnv = qEnvironmentVariableIsSet("SHELLSTEAD_WEBENGINE_PLUGIN");
    auto restoreEnv = [&] {
        if (hadEnv) qputenv("SHELLSTEAD_WEBENGINE_PLUGIN", previousEnv);
        else qunsetenv("SHELLSTEAD_WEBENGINE_PLUGIN");
    };
    try {
        qputenv("SHELLSTEAD_WEBENGINE_PLUGIN", QByteArray("/tmp/should-be-overridden"));
        const auto cliNo = load_webengine_plugin_before_application(
            "shellstead", QStringLiteral("off"), QStringLiteral("--no-webengine"));
        require(!cliNo.available && cliNo.disabled && !cliNo.failed &&
                    cliNo.summary == QStringLiteral("Disabled (--no-webengine)"),
                "--no-webengine override did not win over SHELLSTEAD_WEBENGINE_PLUGIN");

        const auto cliOff = load_webengine_plugin_before_application(
            "shellstead", QStringLiteral("off"), QStringLiteral("--webengine"));
        require(!cliOff.available && cliOff.disabled &&
                    cliOff.summary == QStringLiteral("Disabled (--webengine off)"),
                "--webengine off override mismatch");

        const auto cliBadPath = load_webengine_plugin_before_application(
            "shellstead", QStringLiteral("/nonexistent/shellstead-webengine"), QStringLiteral("--webengine"));
        require(!cliBadPath.available && !cliBadPath.disabled && cliBadPath.failed &&
                    cliBadPath.summary.startsWith(QStringLiteral("Unavailable — --webengine path not found:")),
                "--webengine missing path failure summary mismatch");

        qputenv("SHELLSTEAD_WEBENGINE_PLUGIN", QByteArray("0"));
        const auto envDisabled = load_webengine_plugin_before_application("shellstead");
        require(!envDisabled.available && envDisabled.disabled &&
                    envDisabled.summary == QStringLiteral("Disabled (SHELLSTEAD_WEBENGINE_PLUGIN)"),
                "SHELLSTEAD_WEBENGINE_PLUGIN disable summary mismatch");
        restoreEnv();
    } catch (...) {
        restoreEnv();
        throw;
    }

    Bridge webBridge("unix:///nonexistent-shellstead-bridge-test.sock", "", "window",
                     true, QStringLiteral("file:///tmp/WebOverlay.qml"),
                     format_webengine_summary(patchMismatch), patchMismatch.webEngineVersion, true, false);
    require(webBridge.webengineAvailable() &&
                webBridge.webengineVersion() == QStringLiteral("6.10.3") &&
                webBridge.webengineStatus() ==
                    QStringLiteral("Loaded · Qt WebEngine 6.10.3 (Chromium 134.0.6998.208; host Qt 6.10.2)") &&
                webBridge.webengineVersionMismatch() && !webBridge.webengineFailed(),
            "Bridge WebEngine Q_PROPERTY accessors mismatch");

    // H4: Pre-load and post-load WebEngine compatibility policy checks.
    QString diag;
    require(webengine_plugin_compatible(QStringLiteral("io.github.vladush.WebEnginePluginInterface/1.0"),
                                        1, QStringLiteral("6.10.2"), QStringLiteral("6.10.2"), {}, &diag),
            "exact Qt match must be compatible");
    require(webengine_plugin_compatible(QStringLiteral("io.github.vladush.WebEnginePluginInterface/1.0"),
                                        1, QStringLiteral("6.10.3"), QStringLiteral("6.10.2"), QStringLiteral("6.10.3"), &diag),
            "Qt patch drift with matching ABI/minor must stay compatible");
    require(!webengine_plugin_compatible(QStringLiteral("io.github.vladush.WebEnginePluginInterface/2.0"),
                                         1, QStringLiteral("6.10.2"), QStringLiteral("6.10.2"), {}, &diag),
            "IID mismatch must be rejected");
    require(!webengine_plugin_compatible(QStringLiteral("io.github.vladush.WebEnginePluginInterface/1.0"),
                                         2, QStringLiteral("6.10.2"), QStringLiteral("6.10.2"), {}, &diag),
            "pluginAbi mismatch must be rejected");
    require(!webengine_plugin_compatible(QStringLiteral("io.github.vladush.WebEnginePluginInterface/1.0"),
                                         1, QStringLiteral("6.8.3"), QStringLiteral("6.10.2"), {}, &diag),
            "Qt major.minor plugin mismatch must be rejected");
    require(!webengine_plugin_compatible(QStringLiteral("io.github.vladush.WebEnginePluginInterface/1.0"),
                                         1, QStringLiteral("6.10.2"), QStringLiteral("6.10.2"), QStringLiteral("6.11.0"), &diag),
            "Qt major.minor runtime mismatch must be rejected");
#ifndef _WIN32
    {
        QTemporaryDir pdir;
        require(pdir.isValid(), "create temp dir for WebEngine permission test");
        const auto base = std::filesystem::path(pdir.path().toStdString());
#ifdef __APPLE__
        const auto dummy_so = base / "shellstead-webengine.dylib";
#else
        const auto dummy_so = base / "shellstead-webengine.so";
#endif
        const auto dummy_qml = base / "WebOverlay.qml";
        { std::ofstream out(dummy_so); out << "not an elf"; }
        { std::ofstream out(dummy_qml); out << "import QtQuick\nItem {}\n"; }
        std::filesystem::permissions(dummy_so, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
                                                   std::filesystem::perms::group_read | std::filesystem::perms::others_read);
        std::filesystem::permissions(dummy_qml, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
                                                    std::filesystem::perms::group_read | std::filesystem::perms::others_read);
        std::filesystem::permissions(base, std::filesystem::perms::all);
        const auto world_writable = load_webengine_plugin_before_application(
            "shellstead", pdir.path(), QStringLiteral("--webengine"));
        require(!world_writable.available && world_writable.failed &&
                    world_writable.diagnostic.contains(QStringLiteral("Refusing untrusted/writable")),
                "world-writable WebEngine plugin directory must be refused");

        std::filesystem::permissions(base, std::filesystem::perms::owner_all |
                                               std::filesystem::perms::group_read | std::filesystem::perms::group_exec |
                                               std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
        const auto safe_perm = load_webengine_plugin_before_application(
            "shellstead", pdir.path(), QStringLiteral("--webengine"));
        require(!safe_perm.available && safe_perm.failed &&
                    !safe_perm.diagnostic.contains(QStringLiteral("Refusing untrusted/writable")),
                "0755 WebEngine plugin directory must pass trust check");
    }
#endif

    // M8: Readiness metadata must restrict TCP-only redirection to loopback endpoints.
    require(is_loopback_tcp_endpoint("tcp://127.0.0.1:12345") && is_loopback_tcp_endpoint("tcp://[::1]:12345"),
            "loopback TCP endpoints must be accepted");
    require(!is_loopback_tcp_endpoint("tcp://192.168.1.50:12345") && !is_loopback_tcp_endpoint("unix:///tmp/x"),
            "non-loopback endpoints must be rejected");
    {
        QTemporaryDir rdir;
        require(rdir.isValid(), "create temp dir for ready endpoint test");
        const auto goodReady = (rdir.path() + "/good.ready.json").toStdString();
        const auto badReady = (rdir.path() + "/bad.ready.json").toStdString();
        write_private_file(goodReady, R"({"socket":"tcp://127.0.0.1:4567"})");
        write_private_file(badReady, R"({"socket":"tcp://evil.example:4567"})");
        require(read_ready_endpoint(goodReady, true) == "tcp://127.0.0.1:4567", "valid ready endpoint failed");
        bool threw = false;
        try { std::ignore = read_ready_endpoint(badReady, true); } catch (const std::exception&) { threw = true; }
        require(threw, "non-loopback ready endpoint must throw");
    }
    std::cout << "PASS: WebEngine status formatting, CLI override precedence, and Bridge properties verified\n";
}

void test_gui_layout_store() {
    using namespace shellstead;
    QTemporaryDir temp;
    require(temp.isValid(), "create temp dir for gui layout store test");
    const std::filesystem::path tempPath = fs_path(temp.path().toStdString());
    const QString unixLayout = default_gui_layout_path("/tmp/shellstead/mux.sock");
    require(unixLayout == QStringLiteral("/tmp/shellstead/mux.sock.gui-layout.json"),
            "default_gui_layout_path unix socket mismatch");
    const QString tcpLayout = default_gui_layout_path(
        "tcp://127.0.0.1:12345", fs_string(tempPath / "shellstead.token"));
    require(tcpLayout == QString::fromStdString(fs_string(tempPath / "shellstead.gui-layout.json")),
            "default_gui_layout_path tcp token dir mismatch");

    const QString storePath = QString::fromStdString(fs_string(tempPath / "nested" / "gui-layout.json"));
    require(load_gui_layout(storePath).isEmpty(), "missing layout file must return empty map");

    QVariantMap raw;
    raw.insert(QStringLiteral("window"), QVariantMap{
        {QStringLiteral("width"), 1120},
        {QStringLiteral("height"), 740},
        {QStringLiteral("x"), 90},
        {QStringLiteral("y"), 60},
        {QStringLiteral("maximized"), false},
        {QStringLiteral("fullscreen"), false}
    });
    raw.insert(QStringLiteral("sidebarVisible"), false);
    raw.insert(QStringLiteral("sidebarPreferredWidth"), 310);
    raw.insert(QStringLiteral("lastMultiPanelSwarmMode"), QStringLiteral("grid"));
    QVariantList rowColMatrix;
    rowColMatrix.append(QVariant::fromValue(QVariantList{0.25, 0.75}));
    rowColMatrix.append(QVariant::fromValue(QVariantList{0.6, 0.4}));
    raw.insert(QStringLiteral("swarms"), QVariantList{
        QVariantMap{
            {QStringLiteral("rootId"), QStringLiteral("root-1")},
            {QStringLiteral("workspaceName"), QStringLiteral("ops")},
            {QStringLiteral("rootName"), QStringLiteral("shell")},
            {QStringLiteral("workspaceIndex"), 1},
            {QStringLiteral("rootIndex"), 0},
            {QStringLiteral("mode"), QStringLiteral("grid")},
            {QStringLiteral("leadId"), QStringLiteral("comp-1")},
            {QStringLiteral("leadName"), QStringLiteral("watcher")},
            {QStringLiteral("hiddenIds"), QVariantList{QStringLiteral("comp-2")}},
            {QStringLiteral("hiddenNames"), QVariantList{QStringLiteral("metrics")}},
            {QStringLiteral("layout"), QVariantMap{
                {QStringLiteral("mainRatio"), 0.62},
                {QStringLiteral("colWeights"), QVariantList{2.0, 3.0}},
                {QStringLiteral("gridAxis"), QStringLiteral("rows")},
                {QStringLiteral("rowColWeights"), rowColMatrix}
            }}
        },
        QVariantMap{
            {QStringLiteral("rootId"), QStringLiteral("default-only")},
            {QStringLiteral("mode"), QStringLiteral("solo")}
        }
    });

    Bridge layoutBridge("unix:///nonexistent-shellstead-layout-test.sock", "", "window",
                        false, {}, {}, {}, false, false, storePath);
    layoutBridge.saveGuiLayout(raw);
    const QVariantMap loaded = layoutBridge.loadGuiLayout();
    require(loaded.value(QStringLiteral("version")).toInt() == 1, "gui layout version mismatch");
    require(!loaded.value(QStringLiteral("sidebarVisible")).toBool(), "gui layout sidebarVisible mismatch");
    require(loaded.value(QStringLiteral("sidebarPreferredWidth")).toInt() == 310, "gui layout sidebarPreferredWidth mismatch");
    require(loaded.value(QStringLiteral("lastMultiPanelSwarmMode")).toString() == QStringLiteral("grid"),
            "gui layout lastMultiPanelSwarmMode mismatch");
    const QVariantMap loadedWin = loaded.value(QStringLiteral("window")).toMap();
    require(loadedWin.value(QStringLiteral("width")).toInt() == 1120 &&
            loadedWin.value(QStringLiteral("height")).toInt() == 740 &&
            loadedWin.value(QStringLiteral("x")).toInt() == 90 &&
            loadedWin.value(QStringLiteral("y")).toInt() == 60,
            "gui layout window geometry mismatch");
    const QVariantList swarms = loaded.value(QStringLiteral("swarms")).toList();
    require(swarms.size() == 1, "default-only solo entry should be pruned");
    const QVariantMap swarm0 = swarms.front().toMap();
    require(swarm0.value(QStringLiteral("mode")).toString() == QStringLiteral("grid") &&
            swarm0.value(QStringLiteral("leadName")).toString() == QStringLiteral("watcher") &&
            swarm0.value(QStringLiteral("hiddenNames")).toList().size() == 1,
            "gui layout swarm entry mismatch");
    const QVariantMap swarmLayout = swarm0.value(QStringLiteral("layout")).toMap();
    const QVariantList colWeights = swarmLayout.value(QStringLiteral("colWeights")).toList();
    require(colWeights.size() == 2 && std::abs(colWeights.front().toDouble() - 0.4) < 0.001,
            "gui layout colWeights normalization mismatch");
    const QVariantList loadedMatrix = swarmLayout.value(QStringLiteral("rowColWeights")).toList();
    require(loadedMatrix.size() == 2 && loadedMatrix.front().toList().size() == 2 &&
            std::abs(loadedMatrix.front().toList().front().toDouble() - 0.25) < 0.001,
            "gui layout rowColWeights matrix roundtrip mismatch");

    // Out-of-range values clamp cleanly and bad modes/types drop cleanly.
    const QVariantMap clamped = sanitize_gui_layout(QVariantMap{
        {QStringLiteral("window"), QVariantMap{{QStringLiteral("width"), 100}, {QStringLiteral("height"), 99999}}},
        {QStringLiteral("sidebarPreferredWidth"), 50},
        {QStringLiteral("lastMultiPanelSwarmMode"), QStringLiteral("solo")},
        {QStringLiteral("quick"), QVariantMap{
            {QStringLiteral("widthPercent"), 10},
            {QStringLiteral("heightPercent"), 150},
            {QStringLiteral("align"), QStringLiteral("diagonal")},
            {QStringLiteral("pinned"), true},
            {QStringLiteral("hotkey"), QStringLiteral("Ctrl+\n`")}
        }}
    });
    require(clamped.value(QStringLiteral("window")).toMap().value(QStringLiteral("width")).toInt() == 760 &&
            clamped.value(QStringLiteral("window")).toMap().value(QStringLiteral("height")).toInt() == 16384 &&
            clamped.value(QStringLiteral("sidebarPreferredWidth")).toInt() == 180 &&
            !clamped.contains(QStringLiteral("lastMultiPanelSwarmMode")),
            "gui layout sanitization clamping mismatch");
    const QVariantMap clampedQuick = clamped.value(QStringLiteral("quick")).toMap();
    require(clampedQuick.value(QStringLiteral("widthPercent")).toInt() == 40 &&
            clampedQuick.value(QStringLiteral("heightPercent")).toInt() == 90 &&
            !clampedQuick.contains(QStringLiteral("align")) &&
            clampedQuick.value(QStringLiteral("pinned")).toBool() &&
            !clampedQuick.contains(QStringLiteral("hotkey")),
            "gui layout quick sanitization mismatch");

    // Corrupt or unsupported version files return an empty map rather than crashing.
    {
        std::ofstream corrupt(fs_path(storePath.toStdString()), std::ios::binary);
        corrupt << "{not-json";
    }
    require(load_gui_layout(storePath).isEmpty(), "corrupt gui layout JSON must return empty map");
    {
        std::ofstream future(fs_path(storePath.toStdString()), std::ios::binary);
        future << R"({"version":2,"sidebarVisible":false})";
    }
    require(load_gui_layout(storePath).isEmpty(), "unsupported gui layout version must return empty map");

    // Transport disconnect resets connected state and drops queued transient input.
    {
        QTemporaryDir ddir; require(ddir.isValid(), "disconnect temp dir");
        auto wait = [](auto check, const char* message) { require(QTest::qWaitFor(check, 5000), message); };
        Peer dpeer; dpeer.capable = true;
        ServerOptions dopts;
        dopts.socket_path = (ddir.path() + "/unused.sock").toStdString();
        dopts.token_path = (ddir.path() + "/token").toStdString();
        dopts.unix_enabled = false;
        dopts.tcp_port = std::uint16_t{0};
        ControlServer dserver(dopts, [&](const Json& req) { return dpeer.respond(req); });
        dserver.start();
        const auto dtok = read_token(dopts.token_path);
        Bridge dbridge("tcp://127.0.0.1:" + std::to_string(dserver.tcp_port()), dtok, "window");
        wait([&] { return dbridge.connected(); }, "disconnect test initial connect");
        dbridge.addSurface(QStringLiteral("pane"));
        wait([&] { return !dbridge.cachedFrame(QStringLiteral("pane")).isEmpty(); }, "disconnect test frame cached");
        dserver.stop();
        wait([&] { return !dbridge.connected(); }, "bridge did not transition to disconnected when server stopped");
        require(!dbridge.cachedFrame(QStringLiteral("pane")).isEmpty(), "disconnect must retain cached frames until a new run");
    }
    std::cout << "PASS: GUI layout store roundtrip, sanitization, corrupt-file fallback, and disconnect frame retention verified\n";
}

void test_quick_visor_bridge() {
    const QByteArray prevNoAnim = qgetenv("SHELLSTEAD_NO_ANIMATIONS");
    const bool hadNoAnim = qEnvironmentVariableIsSet("SHELLSTEAD_NO_ANIMATIONS");
    const shellstead::test::ScopeExit restoreAnimEnv([&] {
        if (hadNoAnim) qputenv("SHELLSTEAD_NO_ANIMATIONS", prevNoAnim);
        else qunsetenv("SHELLSTEAD_NO_ANIMATIONS");
    });
    qputenv("SHELLSTEAD_NO_ANIMATIONS", QByteArray("1"));

    QTemporaryDir directory;
    require(directory.isValid(), "quick visor fixture directory");

    std::mutex mutex;
    std::uint64_t revision = 1;
    std::string quickPane = "quick-1";
    bool quickVisible = true;
    std::string quickStatus = "running";
    std::uint64_t activationSeq = 1;
    std::string activationToken = "tok-1";
    Json quickPrefs = {
        {"widthPercent", 80},
        {"heightPercent", 55},
        {"align", "left"},
        {"pinned", true},
        {"autoHideOnBlur", false},
        {"followCursorScreen", true},
        {"closeToTray", false},
        {"hotkey", "F12"}
    };
    std::vector<std::pair<std::string, Json>> receivedCommands;

    ServerOptions options;
    options.socket_path = (directory.path() + "/unused.sock").toStdString();
    options.token_path = (directory.path() + "/token").toStdString();
    options.unix_enabled = false;
    options.tcp_port = std::uint16_t{0};

    ControlServer server(options, [&](const Json& request) -> Json {
        std::scoped_lock lock(mutex);
        const auto cmd = request.at("cmd").get<std::string>();
        const auto args = request.value("args", Json::object());
        if (cmd == "version") {
            return success({{"capabilities", Json::array({"snapshot-metadata-cursor", "snapshot-frame-runs"})}});
        }
        if (cmd == "shellstead.attach") {
            return success({{"client", "quick-lease"}, {"window", "window"}, {"protocol", 1}});
        }
        if (cmd == "shellstead.detach") return success();
        if (cmd == "quick.prefs" || cmd == "quick.promote" || cmd == "quick.close") {
            receivedCommands.emplace_back(cmd, args);
            return success();
        }
        if (cmd != "shellstead.snapshot") return failure("unexpected command: " + cmd);

        const bool metadata = !args.contains("sinceRevision") || args.at("sinceRevision") != revision;
        Json data = {{"revision", revision}, {"window", "window"}, {"frames", Json::array()}, {"metadataIncluded", metadata}};
        if (metadata) {
            const Json session = {{"id", "session"}, {"active", true}, {"companions", Json::array()},
                {"surfaces", Json::array({{{"paneID", "pane"}}})}};
            const Json workspace = {{"id", "workspace"}, {"sessions", Json::array({session})}};
            data.update({
                {"activation", 0},
                {"ui", {{"fontSize", 14}}},
                {"geometry", Json::object()},
                {"windowName", "fixture"},
                {"tree", {{"workspaces", Json::array({workspace})}}},
                {"dialogs", Json::array()},
                {"quickPane", quickPane},
                {"quickVisible", quickVisible},
                {"quickStatus", quickStatus},
                {"quickPrefs", quickPrefs},
                {"quickActivationSeq", activationSeq},
                {"quickActivationToken", activationToken},
                {"notifications", Json::array()}
            });
        }
        for (const auto& frame : args.at("frames")) {
            const auto& id = frame.at("id").get_ref<const std::string&>();
            if (id != quickPane || id.empty()) continue;
            Json line = {{"y", 0}, {"runs", Json::array({Json::array({"hi"})})}};
            data.at("frames").push_back({
                {"id", id}, {"revision", revision}, {"cols", 2}, {"rows", 1},
                {"full", frame.at("since") == 0}, {"lines", Json::array({std::move(line)})},
                {"cursor", Json::object()}, {"frameFormat", "runs"}
            });
        }
        return success(std::move(data));
    });
    server.start();

    Bridge bridge("tcp://127.0.0.1:" + std::to_string(server.tcp_port()), read_token(options.token_path), "window");
    auto wait = [](auto check, const char* message) { require(QTest::qWaitFor(check, 5000), message); };

    require(!bridge.animationsEnabled(), "SHELLSTEAD_NO_ANIMATIONS=1 must disable animations");
    QSignalSpy animSpy(&bridge, &Bridge::animationsEnabledChanged);
    bridge.setAnimationsEnabled(true);
    require(bridge.animationsEnabled() && animSpy.count() == 1, "setAnimationsEnabled must update and emit");
    bridge.setAnimationsEnabled(true);
    require(animSpy.count() == 1, "idempotent setAnimationsEnabled must not re-emit");

    QSignalSpy tokenSpy(&bridge, &Bridge::quickActivationTokenReceived);
    QSignalSpy shortcutSpy(&bridge, &Bridge::quickShortcutChanged);
    QSignalSpy layerSpy(&bridge, &Bridge::layerShellActiveChanged);
    QSignalSpy configSpy(&bridge, &Bridge::configureGlobalShortcutRequested);
    QSignalSpy activateSpy(&bridge, &Bridge::windowActivationRequested);

    wait([&] { return bridge.connected() && bridge.quickPane() == QStringLiteral("quick-1"); }, "quick visor bootstrap");
    require(bridge.quickStatus() == QStringLiteral("running"), "quickStatus must populate from snapshot");
    const QVariantMap prefs = bridge.quickPrefs();
    require(prefs.value(QStringLiteral("widthPercent")).toInt() == 80 &&
            prefs.value(QStringLiteral("heightPercent")).toInt() == 55 &&
            prefs.value(QStringLiteral("align")).toString() == QStringLiteral("left") &&
            prefs.value(QStringLiteral("pinned")).toBool() &&
            !prefs.value(QStringLiteral("autoHideOnBlur")).toBool() &&
            prefs.value(QStringLiteral("hotkey")).toString() == QStringLiteral("F12"),
            "quickPrefs must populate from snapshot");
    require(bridge.quickShortcutDisplay() == QStringLiteral("F12"), "quickShortcutDisplay must fall back to quickPrefs.hotkey");
    require(tokenSpy.count() == 1 && tokenSpy.at(0).at(0).toString() == QStringLiteral("tok-1"),
            "initial quickActivationTokenReceived mismatch");

    bridge.setQuickShortcutDisplay(QStringLiteral("Ctrl+Alt+Q"));
    require(bridge.quickShortcutDisplay() == QStringLiteral("Ctrl+Alt+Q"), "setQuickShortcutDisplay override mismatch");
    bridge.setCanConfigureGlobalShortcut(true);
    bridge.setGlobalShortcutActive(true);
    require(bridge.canConfigureGlobalShortcut() && bridge.globalShortcutActive(), "global shortcut setters mismatch");
    require(shortcutSpy.count() >= 3, "quickShortcutChanged must emit on shortcut updates");
    bridge.setLayerShellActive(true);
    require(bridge.layerShellActive() && layerSpy.count() == 1, "setLayerShellActive mismatch");
    bridge.requestConfigureGlobalShortcut();
    bridge.requestWindowActivation();
    require(configSpy.count() == 1 && activateSpy.count() == 1, "request* invokables must emit signals");

    bridge.updateQuickPrefs({{QStringLiteral("pinned"), false}, {QStringLiteral("heightPercent"), 60}});
    bridge.promoteQuick(QStringLiteral("promoted"), QStringLiteral("ws-2"));
    bridge.closeQuick();
    wait([&] {
        std::scoped_lock lock(mutex);
        return receivedCommands.size() >= 3;
    }, "quick commands dispatched");
    {
        std::scoped_lock lock(mutex);
        require(receivedCommands[0].first == "quick.prefs" &&
                receivedCommands[0].second.at("pinned") == false &&
                receivedCommands[0].second.at("heightPercent") == 60,
                "updateQuickPrefs payload mismatch");
        require(receivedCommands[1].first == "quick.promote" &&
                receivedCommands[1].second.at("name") == "promoted" &&
                receivedCommands[1].second.at("workspace") == "ws-2",
                "promoteQuick payload mismatch");
        require(receivedCommands[2].first == "quick.close", "closeQuick command mismatch");
    }

    // Activation token deduplication and sequence advancement.
    {
        std::scoped_lock lock(mutex);
        ++revision;
        activationSeq = 2;
        activationToken = "tok-2";
    }
    wait([&] { return tokenSpy.count() == 2; }, "second quickActivationTokenReceived");
    require(tokenSpy.at(1).at(0).toString() == QStringLiteral("tok-2"), "second activation token value mismatch");
    {
        std::scoped_lock lock(mutex);
        ++revision;
        activationSeq = 3;
        activationToken.clear();
    }
    QTest::qWait(60);
    require(tokenSpy.count() == 2, "empty quickActivationToken must not emit");

    // quickPane frame streaming and retirement on snapshot removal.
    bridge.addSurface(QStringLiteral("quick-1"));
    wait([&] { return !bridge.cachedFrame(QStringLiteral("quick-1")).isEmpty(); }, "quickPane frame cached");
    QSignalSpy resetSpy(&bridge, &Bridge::frameReset);
    {
        std::scoped_lock lock(mutex);
        ++revision;
        quickPane.clear();
        quickVisible = false;
        quickStatus = "idle";
    }
    wait([&] { return bridge.cachedFrame(QStringLiteral("quick-1")).isEmpty() && bridge.quickPane().isEmpty(); },
         "quickPane retirement must evict cached frame");
    require(resetSpy.count() >= 1 && resetSpy.last().at(0).toString() == QStringLiteral("quick-1"),
            "quickPane retirement must emit frameReset");
    bridge.removeSurface(QStringLiteral("quick-1"));

    std::cout << "PASS: Quick Visor Bridge properties, commands, activation tokens, and quickPane retirement verified\n";
}

void test_step5_metadata_and_chips() {
    // 1. Unread badge formatting (<=9 / 9+).
    require(Bridge::formatUnreadBadge(0).isEmpty(), "unread 0 must be empty");
    require(Bridge::formatUnreadBadge(-2).isEmpty(), "negative unread must be empty");
    require(Bridge::formatUnreadBadge(1) == QStringLiteral("1"), "unread 1");
    require(Bridge::formatUnreadBadge(9) == QStringLiteral("9"), "unread 9");
    require(Bridge::formatUnreadBadge(10) == QStringLiteral("9+"), "unread 10 -> 9+");
    require(Bridge::formatUnreadBadge(256) == QStringLiteral("9+"), "unread 256 -> 9+");

    // 2. Split-aware agentChipText priority (role > harness·model, name-only empty).
    const QVariantMap leftSurface{
        {QStringLiteral("kind"), QStringLiteral("primary")},
        {QStringLiteral("role"), QStringLiteral("left")},
        {QStringLiteral("visible"), true},
        {QStringLiteral("exited"), false},
        {QStringLiteral("agent"), QVariantMap{
            {QStringLiteral("harness"), QStringLiteral("vibe")},
            {QStringLiteral("model"), QStringLiteral("glm-5.3")},
        }},
    };
    const QVariantMap rightSurface{
        {QStringLiteral("kind"), QStringLiteral("right")},
        {QStringLiteral("role"), QStringLiteral("right")},
        {QStringLiteral("visible"), true},
        {QStringLiteral("exited"), false},
        {QStringLiteral("agent"), QVariantMap{
            {QStringLiteral("harness"), QStringLiteral("opencode")},
            {QStringLiteral("model"), QStringLiteral("deepseek")},
            {QStringLiteral("role"), QStringLiteral("reviewer")},
        }},
    };
    QVariantMap splitSession{
        {QStringLiteral("id"), QStringLiteral("s1")},
        {QStringLiteral("split"), true},
        {QStringLiteral("splitFocused"), false},
        {QStringLiteral("scratch"), false},
        {QStringLiteral("unreadMessages"), 4},
        {QStringLiteral("surfaces"), QVariantList{leftSurface, rightSurface}},
    };
    require(Bridge::agentChipText(splitSession, QStringLiteral("smart")) == QStringLiteral("vibe·glm-5.3"),
            "primary focused surface should render harness·model");
    splitSession.insert(QStringLiteral("splitFocused"), true);
    require(Bridge::agentChipText(splitSession, QStringLiteral("smart")) == QStringLiteral("reviewer"),
            "split focused surface should prefer role over harness·model");
    require(Bridge::agentChipText(splitSession, QStringLiteral("name-only")).isEmpty(),
            "name-only titleMode must suppress agent chip");
    require(Bridge::sessionUnreadCount(splitSession) == 4, "sessionUnreadCount must read unreadMessages");
    require(!Bridge::isSessionExited(splitSession), "live session must not report exited");

    QVariantMap exitedSession{
        {QStringLiteral("id"), QStringLiteral("s2")},
        {QStringLiteral("surfaces"), QVariantList{QVariantMap{
            {QStringLiteral("kind"), QStringLiteral("primary")},
            {QStringLiteral("visible"), true},
            {QStringLiteral("exited"), true},
        }}},
    };
    require(Bridge::isSessionExited(exitedSession), "exited primary surface must report exited");

    // 3. GUI layout store titleMode persistence & legacy v1 migration.
    {
        QTemporaryDir dir;
        require(dir.isValid(), "titleMode layout temp dir");
        const QString path = dir.path() + QStringLiteral("/gui-layout.json");
        const QVariantMap legacy{{QStringLiteral("version"), 1}, {QStringLiteral("sidebarVisible"), true}};
        require(save_gui_layout(path, legacy), "save legacy layout");
        const QVariantMap migrated = load_gui_layout(path);
        require(!migrated.contains(QStringLiteral("titleMode")), "legacy layout migrates without bogus titleMode");

        QVariantMap withMode = legacy;
        withMode.insert(QStringLiteral("titleMode"), QStringLiteral("name-only"));
        require(save_gui_layout(path, withMode), "save titleMode=name-only");
        require(load_gui_layout(path).value(QStringLiteral("titleMode")).toString() == QStringLiteral("name-only"),
                "titleMode=name-only must round-trip");

        QVariantMap bogus = legacy;
        bogus.insert(QStringLiteral("titleMode"), QStringLiteral("evil-mode"));
        require(!sanitize_gui_layout(bogus).contains(QStringLiteral("titleMode")),
                "invalid titleMode must be stripped by sanitizer");
    }

    // 4. Bridge runId change resets metadata even if integer revision repeats, and populates externalPeers.
    {
        QTemporaryDir dir;
        require(dir.isValid(), "runId reset temp dir");
        std::mutex mutex;
        std::string runId = "run-alpha";
        std::string winName = "first-run";
        std::uint64_t rev = 5;
        Json extPeers = Json::array({{{"id", "ext:abc"}, {"name", "helper"}, {"status", "connected"}, {"unreadMessages", 2}}});

        ServerOptions options;
        options.socket_path = (dir.path() + "/runid.sock").toStdString();
        options.token_path = (dir.path() + "/token").toStdString();
        options.unix_enabled = false;
        options.tcp_port = std::uint16_t{0};
        ControlServer server(options, [&](const Json& req) -> Json {
            std::scoped_lock lock(mutex);
            const auto cmd = req.at("cmd").get<std::string>();
            if (cmd == "version") {
                return success({{"capabilities", Json::array({"snapshot-metadata-cursor"})}});
            }
            if (cmd == "shellstead.attach") {
                return success({{"client", "c1"}, {"window", "w1"}, {"protocol", 1}});
            }
            if (cmd == "shellstead.detach") return success();
            if (cmd == "shellstead.snapshot") {
                Json sess = {{"id", "s1"}, {"name", "shell"}, {"active", true},
                             {"unreadMessages", 0}, {"companions", Json::array()},
                             {"surfaces", Json::array({{{"paneID", "p1"}, {"kind", "primary"}, {"visible", true}, {"exited", false}}})}};
                return success({{"revision", rev}, {"run", runId}, {"window", "w1"},
                                {"metadataIncluded", true}, {"activation", 0}, {"ui", Json::object()},
                                {"geometry", Json::object()}, {"windowName", winName},
                                {"tree", {{"workspaces", Json::array({{{"id", "ws1"}, {"name", "default"}, {"sessions", Json::array({sess})}}})},
                                          {"externalPeers", extPeers}}},
                                {"dialogs", Json::array()}, {"frames", Json::array()}, {"notifications", Json::array()}});
            }
            return failure("unexpected");
        });
        server.start();
        Bridge bridge("tcp://127.0.0.1:" + std::to_string(server.tcp_port()), read_token(options.token_path), "w1");
        auto wait = [](auto check, const char* msg) { require(QTest::qWaitFor(check, 5000), msg); };
        wait([&] { return bridge.connected() && bridge.runId() == QStringLiteral("run-alpha"); }, "initial runId");
        require(bridge.windowName() == QStringLiteral("first-run"), "initial windowName");
        require(bridge.externalPeers().size() == 1 &&
                bridge.externalPeers().at(0).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("ext:abc"),
                "externalPeers populated from snapshot");

        // Simulate daemon restart with SAME revision (5) but NEW runId ("run-beta")!
        {
            std::scoped_lock lock(mutex);
            runId = "run-beta";
            winName = "second-run";
            extPeers = Json::array();
        }
        wait([&] { return bridge.runId() == QStringLiteral("run-beta") && bridge.windowName() == QStringLiteral("second-run"); },
             "runId change must force metadata refresh even when integer revision repeats");
        require(bridge.externalPeers().isEmpty(), "externalPeers cleared after restart");

        // External peer rejoins after restart: must restore cleanly into externalPeers with agent & unread metadata.
        {
            std::scoped_lock lock(mutex);
            ++rev;
            extPeers = Json::array({{
                {"id", "ext:rejoined"},
                {"name", "external-helper"},
                {"status", "connected"},
                {"unreadMessages", 12},
                {"agent", {{"harness", "mcp"}, {"role", "observer"}}},
            }});
        }
        wait([&] { return bridge.externalPeers().size() == 1; }, "external peer restored after restart");
        const auto restoredPeer = bridge.externalPeers().at(0).toMap();
        require(restoredPeer.value(QStringLiteral("id")).toString() == QStringLiteral("ext:rejoined") &&
                Bridge::formatUnreadBadge(restoredPeer.value(QStringLiteral("unreadMessages")).toInt()) == QStringLiteral("9+"),
                "restored external peer unread badge must format as 9+");
    }

    std::cout << "PASS: Step 5/6 scalar chip/unread bindings, titleMode migration, externalPeers restore, and runId reset verified\n";
}

void test_long_poll_and_connection_reuse() {
    auto make_snapshot = [](std::uint64_t rev, bool metadata) -> Json {
        Json data = {
            {"revision", rev},
            {"run", "lp-run"},
            {"window", "w1"},
            {"metadataIncluded", metadata},
            {"frames", Json::array()}
        };
        if (metadata) {
            const Json session = {{"id", "s1"}, {"name", "shell"}, {"active", true},
                {"companions", Json::array()},
                {"surfaces", Json::array({{{"paneID", "p1"}, {"kind", "primary"}, {"visible", true}}})}};
            data.update({
                {"activation", 0},
                {"ui", {{"fontSize", rev + 10}}},
                {"geometry", Json::object()},
                {"windowName", "long-poll"},
                {"tree", {{"workspaces", Json::array({{{"id", "ws1"}, {"sessions", Json::array({session})}}})}}},
                {"dialogs", Json::array()},
                {"notifications", Json::array()}
            });
        }
        return success(std::move(data));
    };

    // 1. Long-poll idle efficiency, immediate wakeup on revision bump, and fast teardown.
    {
        QTemporaryDir dir;
        require(dir.isValid(), "long-poll temp dir");
        struct WaitEntry {
            std::uint64_t since = 0;
            std::shared_ptr<std::promise<Json>> promise;
            std::atomic<bool> done{false};
            std::chrono::steady_clock::time_point deadline;
        };
        std::mutex state_mutex;
        std::uint64_t revision = 1;
        int snapshot_count = 0;
        bool stopping = false;
        std::vector<std::shared_ptr<WaitEntry>> pending;
        auto fulfill_entry = [&](const std::shared_ptr<WaitEntry>& entry, std::uint64_t rev, bool meta) {
            if (!entry->done.exchange(true)) {
                try { entry->promise->set_value(make_snapshot(rev, meta)); } catch (...) {}
            }
        };
        std::jthread timer([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                const auto now = std::chrono::steady_clock::now();
                std::vector<std::shared_ptr<WaitEntry>> due;
                std::uint64_t rev = 0;
                {
                    std::scoped_lock lock(state_mutex);
                    rev = revision;
                    for (auto it = pending.begin(); it != pending.end();) {
                        if (stopping || (*it)->done.load() || (*it)->since != rev || now >= (*it)->deadline) {
                            due.push_back(*it);
                            it = pending.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                for (const auto& e : due) {
                    fulfill_entry(e, rev, e->since != rev);
                }
            }
        });
        auto wake_all = [&](bool stop_flag) {
            std::vector<std::shared_ptr<WaitEntry>> ready;
            std::uint64_t rev = 0;
            {
                std::scoped_lock lock(state_mutex);
                if (stop_flag) stopping = true;
                rev = revision;
                ready.swap(pending);
            }
            for (const auto& e : ready) {
                fulfill_entry(e, rev, e->since != rev);
            }
        };

        ServerOptions options;
        options.socket_path = (dir.path() + "/lp.sock").toStdString();
        options.token_path = (dir.path() + "/token").toStdString();
        options.unix_enabled = false;
        options.tcp_port = std::uint16_t{0};
        ControlServer server(options, [&](const Json& req) -> ControlReply {
            const auto cmd = req.at("cmd").get<std::string>();
            const auto args = req.value("args", Json::object());
            if (cmd == "version") {
                return success({{"capabilities", Json::array({"snapshot-metadata-cursor", "snapshot-frame-runs", "long-poll"})}});
            }
            if (cmd == "shellstead.attach") {
                return success({{"client", "lp-1"}, {"window", "w1"}, {"protocol", 1}});
            }
            if (cmd == "shellstead.detach") return success();
            if (cmd != "shellstead.snapshot") return failure("unexpected command: " + cmd);
            const auto wait_ms = args.value("waitMs", 0);
            const bool has_since = args.contains("sinceRevision");
            const auto since = args.value("sinceRevision", std::uint64_t{0});
            std::scoped_lock lock(state_mutex);
            ++snapshot_count;
            if (has_since && since == revision && wait_ms > 0 && !stopping) {
                auto entry = std::make_shared<WaitEntry>();
                entry->since = since;
                entry->promise = std::make_shared<std::promise<Json>>();
                entry->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
                auto fut = entry->promise->get_future().share();
                pending.push_back(entry);
                return ControlReply(std::move(fut), [entry, &fulfill_entry] {
                    fulfill_entry(entry, entry->since, false);
                }, /*viewer=*/true);
            }
            return make_snapshot(revision, !has_since || since != revision);
        });
        server.start();
        const shellstead::test::ScopeExit cleanup([&] {
            wake_all(true);
            timer.request_stop();
            timer.join();
            server.stop();
        });

        auto bridge = std::make_unique<Bridge>(
            "tcp://127.0.0.1:" + std::to_string(server.tcp_port()),
            read_token(options.token_path), "w1");
        auto wait = [](auto check, const char* msg) { require(QTest::qWaitFor(check, 5000), msg); };
        wait([&] { return bridge->connected() && bridge->ui().value("fontSize").toInt() == 11; }, "long-poll bootstrap");

        int before_idle = 0;
        {
            std::scoped_lock lock(state_mutex);
            before_idle = snapshot_count;
        }
        QTest::qWait(1500);
        int during_idle = 0;
        {
            std::scoped_lock lock(state_mutex);
            during_idle = snapshot_count - before_idle;
        }
        require(during_idle <= 2, "long-poll idle snapshot count over 1.5s must be <= 2");

        const auto bump_start = std::chrono::steady_clock::now();
        {
            std::scoped_lock lock(state_mutex);
            ++revision;
        }
        wake_all(false);
        wait([&] { return bridge->ui().value("fontSize").toInt() == 12; }, "long-poll wakes on revision bump");
        const auto wake_elapsed = std::chrono::steady_clock::now() - bump_start;
        require(wake_elapsed < std::chrono::milliseconds(500), "long-poll wakeup must complete in < 500ms");

        // Ensure another 3000ms long-poll is in flight, then destroy Bridge promptly.
        QTest::qWait(50);
        const auto destroy_start = std::chrono::steady_clock::now();
        bridge.reset();
        require(std::chrono::steady_clock::now() - destroy_start < std::chrono::milliseconds(1000),
                "Bridge teardown during in-flight long-poll must finish in < 1s");
    }

#ifndef _WIN32
    // 2. Verify 100+ snapshots under continuous revision updates reuse <= 2 accepted TCP connections.
    {
        UniqueFd listener(::socket(AF_INET, SOCK_STREAM, 0));
        require(bool(listener), "conn reuse listener");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        require(::bind(listener.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "bind reuse listener"); // NOLINT
        require(::listen(listener.get(), 8) == 0, "listen reuse listener");
        socklen_t len = sizeof(addr);
        require(::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&addr), &len) == 0, "getsockname reuse listener"); // NOLINT
        const auto port = ntohs(addr.sin_port);

        std::atomic<int> accepted{0};
        std::atomic<int> snapshots{0};
        std::atomic<bool> done{false};
        std::jthread server_thread([&](std::stop_token stop) {
            std::vector<std::jthread> workers;
            while (!stop.stop_requested() && !done.load()) {
                pollfd lpfd{listener.get(), POLLIN, 0};
                const int lrc = ::poll(&lpfd, 1, 25);
                if (lrc <= 0) continue;
                UniqueFd c(::accept(listener.get(), nullptr, nullptr));
                if (!c) continue;
                accepted.fetch_add(1, std::memory_order_relaxed);
                workers.emplace_back([&, fd = std::move(c)](std::stop_token wstop) mutable {
                    std::string buf;
                    std::array<char, 4096> tmp{};
                    std::uint64_t rev = 1;
#ifdef MSG_NOSIGNAL
                    constexpr int send_flags = MSG_NOSIGNAL;
#else
                    constexpr int send_flags = 0;
#endif
                    while (!wstop.stop_requested() && !done.load()) {
                        pollfd cpfd{fd.get(), POLLIN, 0};
                        const int crc = ::poll(&cpfd, 1, 25);
                        if (crc == 0) continue;
                        if (crc < 0) {
                            if (errno == EINTR) continue;
                            break;
                        }
                        const auto n = ::recv(fd.get(), tmp.data(), tmp.size(), 0);
                        if (n <= 0) break;
                        buf.append(tmp.data(), static_cast<std::size_t>(n));
                        for (auto nl = buf.find('\n'); nl != std::string::npos; nl = buf.find('\n')) {
                            const std::string line = buf.substr(0, nl);
                            buf.erase(0, nl + 1);
                            const auto req = parse_json_bounded(line);
                            const auto cmd = req.at("cmd").get<std::string>();
                            Json reply;
                            if (cmd == "version") {
                                reply = success({{"capabilities", Json::array({"snapshot-metadata-cursor", "snapshot-frame-runs", "long-poll"})}});
                            } else if (cmd == "shellstead.attach") {
                                reply = success({{"client", "reuse-1"}, {"window", "w1"}, {"protocol", 1}});
                            } else if (cmd == "shellstead.detach") {
                                reply = success();
                            } else if (cmd == "shellstead.snapshot") {
                                snapshots.fetch_add(1, std::memory_order_relaxed);
                                ++rev;
                                reply = make_snapshot(rev, true);
                            } else {
                                reply = failure("unexpected command: " + cmd);
                            }
                            const std::string wire = reply.dump() + '\n';
                            (void)::send(fd.get(), wire.data(), wire.size(), send_flags);
                        }
                    }
                });
            }
        });
        const shellstead::test::ScopeExit stop_raw([&] {
            done.store(true);
            server_thread.request_stop();
            server_thread.join();
        });

        Bridge bridge("tcp://127.0.0.1:" + std::to_string(port), std::string{}, "w1");
        require(QTest::qWaitFor([&] { return snapshots.load() >= 110; }, 10000),
                "expected 100+ snapshots over persistent TCP connection");
        require(accepted.load() <= 2, "100+ snapshots must reuse <= 2 accepted TCP connections");
    }
#endif

    std::cout << "PASS: long-poll idle efficiency, wakeup latency, teardown speed, and persistent TCP reuse verified\n";
}
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try { run(false); run(true); test_window_activation(); test_dashboard_companions(); test_webengine_status_and_overrides(); test_gui_layout_store(); test_quick_visor_bridge(); test_step5_metadata_and_chips(); test_long_poll_and_connection_reuse(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
