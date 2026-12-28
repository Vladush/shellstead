// Native Qt integration driver: real QML controls, input events and QRhi rendering.
#include "bridge.hpp"
#include "gui_layout_store.hpp"
#include "terminal_item.hpp"
#include "webengine_plugin.hpp"
#include "shellstead/ipc.hpp"
#include "test_support.hpp"
#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>
#include <QClipboard>
#include <QFile>
#include <QScreen>
#include <QSignalSpy>
#include <QEventLoop>
#include <QTimer>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <mutex>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using shellstead::Json;
namespace {
double readProcMemMiB(const std::string& field) {
#ifdef __linux__
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.starts_with(field)) {
            std::istringstream iss(line.substr(field.size()));
            double kib = 0.0;
            if (iss >> kib) return kib / 1024.0;
        }
    }
#else
    (void)field;
#endif
    return 0.0;
}

void collectTerminals(QQuickItem* item, std::vector<TerminalItem*>& out) {
    if (!item) return;
    if (auto* terminal = qobject_cast<TerminalItem*>(item)) {
        if (terminal->isVisible() && !terminal->paneId().isEmpty()) out.push_back(terminal);
    }
    for (auto* child : item->childItems()) collectTerminals(child, out);
}

Json aggregateAtlasJson(const std::vector<TerminalItem*>& items) {
    struct AtlasTotals {
        std::uint64_t evictions = 0;
        std::uint64_t fallbackHits = 0;
        int totalSlots = 0;
        int maxSlots = 0;
    };
    const auto totals = std::ranges::fold_left(items, AtlasTotals{}, [](AtlasTotals acc, const TerminalItem* item) {
        const auto s = item->atlasStats();
        acc.totalSlots += s.count;
        acc.maxSlots = std::max(acc.maxSlots, s.count);
        acc.evictions += s.evictions;
        acc.fallbackHits += s.fallbackHits;
        return acc;
    });
    return Json{{"panes", items.size()},
                {"slots_total", totals.totalSlots},
                {"slots_max_pane", totals.maxSlots},
                {"evictions", totals.evictions},
                {"fallback_hits", totals.fallbackHits}};
}
} // namespace

int main(int argc,char**argv) {
    if (argc != 5) return 2;
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
    const std::string endpoint=args[1],token=shellstead::read_token(args[2]), screenshot=args[3], mode=args[4];
    const auto webenginePlugin = shellstead::load_webengine_plugin_before_application(args[0]);
    if (qEnvironmentVariableIsSet("SHELLSTEAD_REQUIRE_WEBENGINE") &&
        qEnvironmentVariableIntValue("SHELLSTEAD_REQUIRE_WEBENGINE") != 0 &&
        !webenginePlugin.available) {
        std::cerr << "Required WebEngine plugin failed to load: " << webenginePlugin.diagnostic.toStdString() << '\n';
        return 4;
    }
    int count=1; std::array<char*, 2> qt_argv{args[0], nullptr}; QApplication app(count,qt_argv.data());QApplication::setApplicationVersion(SHELLSTEAD_FULL_VERSION);QQuickStyle::setStyle("Fusion");
    qmlRegisterType<TerminalItem>("Shellstead",1,0,"TerminalSurface");
    qmlRegisterUncreatableType<Bridge>("Shellstead",1,0,"Bridge","Provided by application");
    const QString guiLayoutPath = shellstead::default_gui_layout_path(endpoint, args.subspan(2, 1).front());
    Bridge bridge(endpoint,token,"",webenginePlugin.available,webenginePlugin.overlayUrl,
                  webenginePlugin.summary,webenginePlugin.webEngineVersion,
                  webenginePlugin.versionMismatch,webenginePlugin.failed,guiLayoutPath);QQmlApplicationEngine engine;
    shellstead::configure_webengine_qml_engine(engine, webenginePlugin);
    engine.rootContext()->setContextProperty("controller",&bridge);
    engine.load(QUrl("qrc:/src/gui/qml/Main.qml"));if(engine.rootObjects().isEmpty())return 3;
    auto window=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
    using shellstead::test::require;
    auto wait=[&](auto condition,const char*message){require(QTest::qWaitFor(condition,8000),message);};
    auto rpc=[&](std::string cmd,Json args=Json::object(),std::string target="active") {
        if(args.is_null())args=Json::object();
        auto result=Json::parse(shellstead::rpc(endpoint,{{"cmd",cmd},{"args",args},{"target",target},{"token",token}}));
        if (!result.value("ok", false)) throw std::runtime_error(result.dump());
        return result.at("result");
    };
    auto find=[&](const char* name)->QObject* {
        if(auto object=window->findChild<QObject*>(name))return object;
        std::function<QQuickItem*(QQuickItem*)> visit=[&](QQuickItem* item)->QQuickItem* {
            if(item->objectName()==name)return item;
            for(auto child:item->childItems())if(auto found=visit(child))return found;
            return nullptr;
        };
        return visit(window->contentItem());
    };
    auto click=[&](const char* name) {
        auto item=qobject_cast<QQuickItem*>(find(name));require(item&&item->isVisible(),name);
        QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
    };
    auto rightClick=[&](const char* name) {
        auto item=qobject_cast<QQuickItem*>(find(name));require(item&&item->isVisible(),name);
        QTest::mouseClick(window,Qt::RightButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
    };
    auto doubleClick=[&](const char* name) {
        auto item=qobject_cast<QQuickItem*>(find(name));require(item&&item->isVisible(),name);
        QTest::mouseDClick(window,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
    };
    auto drag=[&](const char* name,int dx,int dy) {
        auto item=qobject_cast<QQuickItem*>(find(name));
        require(item&&item->isVisible()&&item->width()>=1.0&&item->height()>=1.0,name);
        const QPoint start=item->mapToScene(QPointF(item->width()*0.5,item->height()*0.5)).toPoint();
        QTest::mousePress(window,Qt::LeftButton,Qt::NoModifier,start);
        for(int step=1;step<=4;++step) {
            const QPoint pt(start.x()+(dx*step)/4,start.y()+(dy*step)/4);
            QTest::mouseMove(window,pt,10);
        }
        const QPoint end(start.x()+dx,start.y()+dy);
        QTest::mouseRelease(window,Qt::LeftButton,Qt::NoModifier,end,10);
    };
    try {
        wait([&]{return bridge.connected()&&!bridge.selectedSession().isEmpty();},"GUI did not attach");
        require(QTest::qWaitForWindowExposed(window),"window not exposed");window->requestActivate();
        if (mode == "persist-setup" || mode == "persist-verify") {
            auto findByName = [&](const QString& targetName) -> QString {
                for (const auto& wsVar : bridge.workspaces()) {
                    const auto ws = wsVar.toMap();
                    for (const auto& sVar : ws.value(QStringLiteral("sessions")).toList()) {
                        const auto s = sVar.toMap();
                        if (s.value(QStringLiteral("name")).toString() == targetName)
                            return s.value(QStringLiteral("id")).toString();
                        for (const auto& cVar : s.value(QStringLiteral("companions")).toList()) {
                            const auto c = cVar.toMap();
                            if (c.value(QStringLiteral("name")).toString() == targetName)
                                return c.value(QStringLiteral("id")).toString();
                        }
                    }
                }
                return {};
            };
            if (mode == "persist-setup") {
                wait([&]{auto t=qobject_cast<TerminalItem*>(find("primaryTerminal"));return t&&!t->frame().isEmpty();},"persist-setup primary terminal missing");
                window->resize(1040, 700);
                wait([&]{return std::abs(window->width() - 1040) <= 4 && std::abs(window->height() - 700) <= 4;},"persist-setup resize failed");
                drag("sidebarSplitHandle", 64, 0);
                wait([&]{return window->property("sidebarPreferredWidth").toInt() >= 290;},"persist-setup sidebar widen failed");
                click("sidebarButton");
                wait([&]{return !window->property("sidebarVisible").toBool();},"persist-setup sidebar hide failed");
                rpc("theme.set", {{"name", "light"}});
                rpc("font.inc");
                wait([&]{
                    return bridge.ui().value(QStringLiteral("theme")).toString() == QStringLiteral("light") &&
                           bridge.ui().value(QStringLiteral("fontSize")).toInt() == 15;
                },"persist-setup theme/font did not apply");
                const QString opsRootId = findByName(QStringLiteral("ops-root"));
                const QString watcherId = findByName(QStringLiteral("watcher"));
                const QString metricsId = findByName(QStringLiteral("metrics"));
                require(!opsRootId.isEmpty() && !watcherId.isEmpty() && !metricsId.isEmpty(),
                        "persist-setup expected ops-root, watcher, and metrics sessions");
                rpc("session.select", {}, opsRootId.toStdString());
                wait([&]{return bridge.selectedSession().value(QStringLiteral("id")).toString() == opsRootId;},"persist-setup select ops-root failed");
                click("swarmLayoutButton");
                wait([&]{return find("swarmLayoutMenu") && find("swarmLayoutMenu")->property("visible").toBool();},"persist-setup layout menu failed");
                click("layoutMenuGrid");
                wait([&]{
                    return window->property("currentSwarmMode").toString() == QStringLiteral("grid") &&
                           window->property("swarmActive").toBool() &&
                           window->property("currentSwarmTiles").toList().size() == 3;
                },"persist-setup grid mode failed");
                const std::string promoteWatcher = "swarmPromote-" + watcherId.toStdString();
                wait([&]{auto* item = qobject_cast<QQuickItem*>(find(promoteWatcher.c_str())); return item && item->isVisible();},"persist-setup promote watcher button missing");
                click(promoteWatcher.c_str());
                wait([&]{
                    const auto tiles = window->property("currentSwarmTiles").toList();
                    return !tiles.isEmpty() && tiles.front().toMap().value(QStringLiteral("name")).toString() == QStringLiteral("watcher");
                },"persist-setup promote watcher failed");
                const std::string hideMetrics = "swarmHide-" + metricsId.toStdString();
                wait([&]{auto* item = qobject_cast<QQuickItem*>(find(hideMetrics.c_str())); return item && item->isVisible();},"persist-setup hide metrics button missing");
                click(hideMetrics.c_str());
                wait([&]{return window->property("currentSwarmTiles").toList().size() == 2;},"persist-setup hide metrics failed");
                wait([&]{auto* handle = qobject_cast<QQuickItem*>(find("swarmColHandle-0")); return handle && handle->isVisible() && handle->height() > 20.0;},"persist-setup grid col handle missing");
                drag("swarmColHandle-0", -70, 0);
                wait([&]{
                    const auto layouts = window->property("swarmLayouts").toMap();
                    const auto weights = layouts.value(opsRootId).toMap().value(QStringLiteral("colWeights")).toList();
                    return weights.size() == 2 && weights.front().toDouble() < 0.45;
                },"persist-setup custom grid column resize failed");
                QSignalSpy closedSpy(&bridge, &Bridge::windowClosedRequested);
                click("quitButton");
                require(closedSpy.count() == 1, "persist-setup quit did not fire");
                require(QFile::exists(guiLayoutPath), "persist-setup did not write gui-layout.json");
                wait([&]{
                    const auto st = rpc("version").at("persistence");
                    return !st.at("pending").get<bool>() &&
                           st.at("generation") == st.at("persistedGeneration");
                },"persist-setup daemon layout did not flush");
                std::cout << "PASS: layout persistence setup saved GUI and daemon layout\n";
                return 0;
            }
            wait([&]{return window->property("swarmsHydrated").toBool();},"persist-verify swarms did not hydrate");
            wait([&]{
                std::vector<TerminalItem*> terms;
                collectTerminals(window->contentItem(), terms);
                return terms.size() == 2 &&
                       std::all_of(terms.begin(), terms.end(), [](const TerminalItem* t) { return !t->frame().isEmpty(); });
            },"persist-verify restored swarm terminals did not render");
            require(std::abs(window->width() - 1040) <= 20 && std::abs(window->height() - 700) <= 20,
                    "persist-verify window size was not restored");
            require(!window->property("sidebarVisible").toBool(), "persist-verify sidebarVisible was not restored");
            require(window->property("sidebarPreferredWidth").toInt() >= 290, "persist-verify sidebarPreferredWidth was not restored");
            require(bridge.ui().value(QStringLiteral("theme")).toString() == QStringLiteral("light"), "persist-verify theme was not restored");
            require(bridge.ui().value(QStringLiteral("fontSize")).toInt() == 15, "persist-verify fontSize was not restored");
            require(bridge.selectedSession().value(QStringLiteral("name")).toString() == QStringLiteral("watcher"),
                    "persist-verify active session was not restored");
            require(window->property("currentRootSession").toMap().value(QStringLiteral("name")).toString() == QStringLiteral("ops-root"),
                    "persist-verify current root session was not restored");
            require(bridge.selectedSession().value(QStringLiteral("workspaceName")).toString() == QStringLiteral("ops"),
                    "persist-verify active workspace was not restored");
            require(window->property("currentSwarmMode").toString() == QStringLiteral("grid"),
                    "persist-verify swarm mode was not restored");
            require(window->property("lastMultiPanelSwarmMode").toString() == QStringLiteral("grid"),
                    "persist-verify lastMultiPanelSwarmMode was not restored");
            require(window->property("swarmActive").toBool(), "persist-verify swarmActive was not restored");
            const auto tiles = window->property("currentSwarmTiles").toList();
            require(tiles.size() == 2, "persist-verify hidden companion count mismatch");
            require(tiles.front().toMap().value(QStringLiteral("name")).toString() == QStringLiteral("watcher"),
                    "persist-verify promoted lead tile was not restored");
            require(std::ranges::none_of(tiles, [](const QVariant& entry) {
                return entry.toMap().value(QStringLiteral("name")).toString() == QStringLiteral("metrics");
            }), "persist-verify hidden companion metrics reappeared");
            const QString currentRootId = window->property("currentRootSession").toMap().value(QStringLiteral("id")).toString();
            const auto restoredWeights = window->property("swarmLayouts").toMap()
                .value(currentRootId).toMap().value(QStringLiteral("colWeights")).toList();
            require(restoredWeights.size() == 2 && restoredWeights.front().toDouble() < 0.45,
                    "persist-verify custom swarm colWeights were not restored");
            require(window->grabWindow().save(QString::fromStdString(screenshot + ".png")), "persist-verify screenshot failed");
            std::cout << "PASS: full GUI and workspace layout restored (" << screenshot << ")\n";
            return 0;
        }
        wait([&]{auto t=qobject_cast<TerminalItem*>(find("primaryTerminal"));return t&&!t->frame().isEmpty();},"terminal frame missing");
        auto terminal=qobject_cast<TerminalItem*>(find("primaryTerminal"));
        terminal->forceActiveFocus();
        if(mode=="performance"||mode=="multipane-performance") {
#ifdef Q_OS_WIN
            throw std::runtime_error("performance output generator currently requires a POSIX shell");
#else
            using Clock=std::chrono::steady_clock;
            struct Swaps {std::mutex mutex;std::vector<Clock::time_point> times;};
            auto swaps=std::make_shared<Swaps>();
            auto connection=QObject::connect(window,&QQuickWindow::frameSwapped,window,[swaps] {
                std::scoped_lock lock(swaps->mutex);swaps->times.push_back(Clock::now());
            },Qt::DirectConnection);
            // QTest::qWait services events in 10 ms steps. That caps this fixture
            // near 100 Hz even when the display and Bridge can deliver 120 Hz.
            auto runEvents=[](int milliseconds) {
                QEventLoop loop;
                QTimer timer;
                timer.setSingleShot(true); timer.setTimerType(Qt::PreciseTimer);
                QObject::connect(&timer,&QTimer::timeout,&loop,&QEventLoop::quit);
                timer.start(milliseconds); loop.exec();
            };
            auto waitFine=[&](auto condition, const char* step = "performance sample timed out") {
                const auto deadline=Clock::now()+std::chrono::seconds(12);
                while(!condition()) {require(Clock::now()<deadline,step);runEvents(1);}
            };
            auto stats=[](std::vector<double> values) {
                if(values.empty())throw std::runtime_error("no performance samples");
                std::sort(values.begin(),values.end());
                return Json{{"samples",values.size()},{"median_ms",values[values.size()/2]},
                    {"p95_ms",values[std::size_t(.95*static_cast<double>(values.size()-1))]},{"max_ms",values.back()}};
            };
            auto measureSwaps=[&](int warmupMs,int windowMs) {
                runEvents(warmupMs);
                {std::scoped_lock lock(swaps->mutex);swaps->times.clear();}
                const auto began=Clock::now();runEvents(windowMs);
                std::vector<double> intervals;std::size_t count = 0;
                {std::scoped_lock lock(swaps->mutex);count=swaps->times.size();
                    for(std::size_t i=1;i<count;++i)intervals.push_back(std::chrono::duration<double,std::milli>(swaps->times[i]-swaps->times[i-1]).count());}
                const auto seconds=std::chrono::duration<double>(Clock::now()-began).count();
                return std::tuple<std::size_t,double,Json>{count,seconds,stats(std::move(intervals))};
            };

            Json report={{"platform",QGuiApplication::platformName().toStdString()},
                {"screen_refresh_hz",window->screen()->refreshRate()},{"device_pixel_ratio",window->devicePixelRatio()},
                {"window_width",window->width()},{"window_height",window->height()}};
            if(mode=="performance") {
                auto text=[&] { return terminal->visibleText(); };
                std::vector<double> merged,swapped;
                for(int i=0;i<12;++i) {
                    const auto suffix=std::to_string(1000+i);
                    rpc("session.type",{{"text","printf 'PERF_%s\\n' "+suffix}});
                    waitFine([&]{return text().contains(QString::fromStdString(suffix));}, "perf echo timed out");
                    const auto began=Clock::now();QTest::keyClick(window,Qt::Key_Return);
                    waitFine([&]{return text().contains(QString::fromStdString("PERF_"+suffix));}, "perf merge timed out");
                    const auto applied=Clock::now();
                    std::size_t count = 0;
                    {std::scoped_lock lock(swaps->mutex);count=swaps->times.size();}
                    window->update();
                    waitFine([&]{std::scoped_lock lock(swaps->mutex);return swaps->times.size()>count;}, "perf swap timed out");
                    Clock::time_point swap;
                    {std::scoped_lock lock(swaps->mutex);swap=swaps->times[count];}
                    if(i>=2) {
                        merged.push_back(std::chrono::duration<double,std::milli>(applied-began).count());
                        swapped.push_back(std::chrono::duration<double,std::milli>(swap-began).count());
                    }
                }
                rpc("session.type",{{"text","i=0; while [ \"$i\" -lt 10000 ]; do printf 'SCROLL_%06d\\n' \"$i\"; i=$((i+1)); sleep 0.005; done\n"}});
                waitFine([&]{const auto current=text(); return current.contains("\nSCROLL_")||current.startsWith("SCROLL_");}, "scroll output timed out");
                const auto [count,seconds,intervals]=measureSwaps(500,6000);
                std::vector<TerminalItem*> items;collectTerminals(window->contentItem(),items);
                const auto diag=bridge.diagnostics();
                report.update({{"method","10 Enter-key samples after 2 warmups: GUI marker merge and next Qt frameSwapped callback. Six-second scrolling swap cadence after warmup using a continuously running Qt event loop. Callbacks are not compositor presentation or photon latency."},
                    {"cols",terminal->frame().value("cols").toInt()},{"rows",terminal->frame().value("rows").toInt()},
                    {"enter_to_gui_merge",stats(merged)},{"enter_to_next_swap",stats(swapped)},
                    {"scroll_swap_intervals",intervals},{"scroll_swaps",count},{"scroll_seconds",seconds},
                    {"scroll_swaps_per_second",static_cast<double>(count)/seconds},
                    {"cache_entries",diag.value("cacheEntries").toInt()},
                    {"cache_bytes",diag.value("cacheEncodedBytes").toInt()},
                    {"pending_updates",diag.value("pendingUpdates").toInt()},
                    {"rss_mib",readProcMemMiB("VmRSS:")},{"hwm_mib",readProcMemMiB("VmHWM:")},
                    {"atlas",aggregateAtlasJson(items)}});
            } else {
                std::vector<std::string> sessions{
                    bridge.selectedSession().value(QStringLiteral("id")).toString().toStdString()};
                rpc("session.split",{{"mode","on"},{"axis","vertical"}},sessions.front());
                for(int i=1;i<8;++i) {
                    const auto created=rpc("session.new",{{"name","pane-"+std::to_string(i+1)}}).at("id").get<std::string>();
                    sessions.push_back(created);
                    rpc("session.split",{{"mode","on"},{"axis","vertical"}},created);
                }
                click("dashboardButton");
                waitFine([&]{return window->property("dashboardVisible").toBool();}, "dashboard open timed out");
                std::vector<TerminalItem*> items;
                waitFine([&]{
                    items.clear();collectTerminals(window->contentItem(),items);
                    return items.size()==16&&std::all_of(items.begin(),items.end(),[](const TerminalItem* item){
                        return !item->frame().isEmpty()&&item->frame().value("cols").toInt()>0;
                    });
                }, "multipane dashboard layout timed out");
                const double rssBefore=readProcMemMiB("VmRSS:");
                int idx=0;
                for(const auto& sid:sessions) {
                    for(const char* pane:{"left","right"}) {
                        const auto cmd="i=0; while [ \"$i\" -lt 800 ]; do printf '\\033[36mMP_"+std::to_string(idx)+"_%05d\\033[0m ◆✓\\n' \"$i\"; i=$((i+1)); sleep 0.015; done\n";
                        rpc("session.type",{{"pane",pane},{"text",cmd}},sid);
                        ++idx;
                    }
                }
                waitFine([&]{
                    items.clear();collectTerminals(window->contentItem(),items);
                    return items.size()==16&&std::all_of(items.begin(),items.end(),[](const TerminalItem* item){
                        const auto current=item->visibleText();
                        return current.contains("\nMP_")||current.startsWith("MP_");
                    });
                }, "multipane output start timed out");
                std::vector<double> rpcSamples;
                const auto [count, seconds, intervals] = [&] {
                    std::jthread probeThread([&](std::stop_token stop) {
                        while (!stop.stop_requested()) {
                            const auto rpcStart = Clock::now();
                            std::ignore = rpc("tree");
                            rpcSamples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - rpcStart).count());
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        }
                    });
                    return measureSwaps(500, 6000);
                }();
                items.clear();collectTerminals(window->contentItem(),items);
                const auto diag=bridge.diagnostics();
                report.update({{"method","16 live scrolling panes in Dashboard (8 vertically split sessions, ~66 lines/s per pane with ANSI colors and UTF-8 glyphs) over 6 s continuously running Qt event loop plus concurrent background control RPC probes. Callbacks are not compositor presentation or photon latency."},
                    {"panes_active",16},
                    {"pane_cols",items.front()->frame().value("cols").toInt()},{"pane_rows",items.front()->frame().value("rows").toInt()},
                    {"scroll_swap_intervals",intervals},{"scroll_swaps",count},{"scroll_seconds",seconds},
                    {"scroll_swaps_per_second",static_cast<double>(count)/seconds},
                    {"control_tree_rpc",stats(std::move(rpcSamples))},
                    {"cache_entries",diag.value("cacheEntries").toInt()},
                    {"cache_bytes",diag.value("cacheEncodedBytes").toInt()},
                    {"pending_updates",diag.value("pendingUpdates").toInt()},
                    {"rss_before_mib",rssBefore},{"rss_after_mib",readProcMemMiB("VmRSS:")},{"hwm_mib",readProcMemMiB("VmHWM:")},
                    {"atlas",aggregateAtlasJson(items)}});
            }
            QObject::disconnect(connection);
            std::ofstream output(screenshot+".json");output<<report.dump(2)<<'\n';
            require(bool(output),"performance report write");
#endif
        }
        if(mode=="exercise") {
            for(char c:std::string("echo gui_input"))QTest::keyClick(window,c);
            QTest::keyClick(window,Qt::Key_Return);
            wait([&]{return rpc("session.text").at("text").get<std::string>().find("\ngui_input")!=std::string::npos;},"keyboard input failed");
            rpc("session.split",{{"mode","on"},{"axis","vertical"}});
            wait([&]{auto s=qobject_cast<TerminalItem*>(find("splitTerminal"));return s&&s->isVisible()&&!s->frame().isEmpty();},"split not rendered");
            rpc("session.scratch",{{"mode","on"}});
            wait([&]{return bridge.selectedSession().value("scratch").toBool();},"scratch missing");
            rpc("session.scratch",{{"mode","off"}});
            rpc("quick",{{"mode","on"}});
            wait([&]{auto q=qobject_cast<QQuickWindow*>(find("quickWindow"));return q&&q->isVisible();},"quick window missing");
            rpc("quick",{{"mode","off"}});
            wait([&]{auto q=qobject_cast<QQuickWindow*>(find("quickWindow"));return !q||!q->isVisible();},"quick window did not hide");
            auto ensureWindowActive=[&]{
                if(window->isActive())return;
                window->requestActivate();
                if(!QTest::qWaitFor([&]{return window->isActive();},2000))
                    throw std::runtime_error("main window did not activate");
            };
            ensureWindowActive();
            // QML fuzzy picker: type filter and click the surviving choice.
            auto pick=rpc("pick.open",{{"items",Json::array({{{"id","alpha"},{"label","Alpha"}},{{"id","beta"},{"label","Beta"}}})}}).at("id").get<std::string>();
            wait([&]{return find("remotePrompt")->property("visible").toBool();},"picker not visible");
            find("remoteQuery")->setProperty("text","bt");
            wait([&]{return find("pick-beta")&&find("pick-beta")->property("visible").toBool();},"filtered item missing");
            auto* alphaItem = find("pick-alpha");
            require(!alphaItem || !alphaItem->property("visible").toBool(),"fuzzy filter mismatch");
            click("pick-beta");
            wait([&]{return rpc("pick.result",{},pick).at("pick").value("result","")=="picked";},"picker did not resolve");
            auto ask=rpc("ask.open",{{"title","Native prompt"},{"input","line"},{"buttons",Json::array({{{"id","go"},{"label","Continue"}}})}}).at("id").get<std::string>();
            wait([&]{return find("answer-go")&&find("remotePrompt")->property("visible").toBool();},"prompt missing");
            find("remoteInput")->setProperty("text","answer retained");
            // Unrelated state update must not erase an in-progress answer.
            rpc("session.status",{{"status","active"}});QTest::qWait(150);
            require(find("remoteInput")->property("text").toString()=="answer retained","prompt text reset on status change");
            click("answer-go");
            wait([&]{return rpc("ask.result",{},ask).at("ask").value("text","")=="answer retained";},"prompt did not resolve");
            auto escape=rpc("ask.open",{{"title","Escape test"}}).at("id").get<std::string>();
            wait([&]{return find("remotePrompt")->property("shownJob").toString().toStdString()==escape;},"escape prompt missing");
            QTest::keyClick(window,Qt::Key_Escape);
            wait([&]{return rpc("ask.result",{},escape).at("ask").value("result","")=="escaped";},"Escape did not cancel prompt");
            click("dashboardButton");
            wait([&]{return window->property("dashboardVisible").toBool();},"dashboard missing");
            QTest::qWait(250);require(window->grabWindow().save(QString::fromStdString(screenshot+"-dashboard.png")),"dashboard screenshot");
            click("dashboardButton");
            wait([&]{return !window->property("dashboardVisible").toBool();},"dashboard did not close");
            auto* sidebar = qobject_cast<QQuickItem*>(find("sidebarPanel"));
            auto* primaryItem = qobject_cast<QQuickItem*>(find("primaryTerminal"));
            auto* splitItem = qobject_cast<QQuickItem*>(find("splitTerminal"));
            require(sidebar && sidebar->isVisible() && primaryItem && splitItem, "sidebar or split terminals missing");
            wait([&]{
                return sidebar->width() >= 200.0 &&
                       primaryItem->width() > 150.0 &&
                       splitItem->width() > 150.0 &&
                       std::abs(primaryItem->width() - splitItem->width()) < 16.0;
            },"split layout did not settle after closing dashboard");
            auto* mainSplit = qobject_cast<QQuickItem*>(find("mainSplit"));
            auto* splitHandle = qobject_cast<QQuickItem*>(find("sidebarSplitHandle"));
            auto* mainStage = qobject_cast<QQuickItem*>(find("mainStage"));
            const double sidebarWidth = sidebar->width();
            const double terminalWidthWithSidebar = primaryItem->width();
            const double splitWidthWithSidebar = splitItem->width();
            click("sidebarButton");
            wait([&]{return !window->property("sidebarVisible").toBool() && !sidebar->isVisible();},"sidebar did not hide");
            if (!QTest::qWaitFor([&]{
                return primaryItem->width() > terminalWidthWithSidebar + 60.0 &&
                       splitItem->width() > splitWidthWithSidebar + 60.0 &&
                       (primaryItem->width() + splitItem->width()) >
                           (terminalWidthWithSidebar + splitWidthWithSidebar + sidebarWidth - 20.0);
            }, 8000)) {
                auto* sv = primaryItem->parentItem();
                auto* sess = sv ? sv->parentItem() : nullptr;
                auto* ldr = sess ? sess->parentItem() : nullptr;
                throw std::runtime_error(
                    "terminal did not reclaim hidden sidebar width (win=" + std::to_string(window->width()) +
                    " splitW=" + std::to_string(mainSplit ? mainSplit->width() : -1.0) +
                    " sbVis=" + std::to_string(sidebar->isVisible() ? 1 : 0) +
                    " hVis=" + std::to_string(splitHandle && splitHandle->isVisible() ? 1 : 0) +
                    " stageX=" + std::to_string(mainStage ? mainStage->x() : -1.0) +
                    " stageW=" + std::to_string(mainStage ? mainStage->width() : -1.0) +
                    " ldrW=" + std::to_string(ldr ? ldr->width() : -1.0) +
                    " sessW=" + std::to_string(sess ? sess->width() : -1.0) +
                    " svW=" + std::to_string(sv ? sv->width() : -1.0) +
                    " pVis=" + std::to_string(primaryItem->isVisible() ? 1 : 0) +
                    " sb=" + std::to_string(sidebarWidth) +
                    " prev=" + std::to_string(terminalWidthWithSidebar) + "+" + std::to_string(splitWidthWithSidebar) +
                    " cur=" + std::to_string(primaryItem->width()) + "+" + std::to_string(splitItem->width()) + ")");
            }
            for (char c : std::string("echo sb_hidden")) QTest::keyClick(window, c);
            QTest::keyClick(window, Qt::Key_Return);
            wait([&]{return rpc("session.text", {{"pane", "right"}}).at("text").get<std::string>().find("\nsb_hidden") != std::string::npos;},"terminal lost keyboard focus when hiding sidebar");
            ensureWindowActive();
            QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
            if (!QTest::qWaitFor([&]{return window->property("sidebarVisible").toBool() && sidebar->isVisible() && sidebar->width() >= 180.0;}, 8000)) {
                auto* focusObj = window->activeFocusItem();
                throw std::runtime_error(
                    "Ctrl+Shift+B did not restore sidebar (winAct=" + std::to_string(window->isActive() ? 1 : 0) +
                    " focus=" + std::string(focusObj ? focusObj->metaObject()->className() : "none") +
                    " sbProp=" + std::to_string(window->property("sidebarVisible").toBool() ? 1 : 0) +
                    " sbVis=" + std::to_string(sidebar->isVisible() ? 1 : 0) +
                    " sbW=" + std::to_string(sidebar->width()) + ")");
            }
            const double initialSidebarWidth = sidebar->width();
            drag("sidebarSplitHandle", 80, 0);
            wait([&]{
                return sidebar->width() >= initialSidebarWidth + 60.0 &&
                       primaryItem->width() <= terminalWidthWithSidebar - 30.0;
            },"dragging sidebarSplitHandle did not widen sidebar");
            const double resizedSidebarWidth = sidebar->width();
            click("sidebarButton");
            wait([&]{return !window->property("sidebarVisible").toBool() && !sidebar->isVisible();},"sidebar did not hide after resize");
            ensureWindowActive();
            QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
            if (!QTest::qWaitFor([&]{
                return window->property("sidebarVisible").toBool() && sidebar->isVisible() &&
                       std::abs(sidebar->width() - resizedSidebarWidth) < 4.0;
            }, 8000)) {
                auto* focusObj = window->activeFocusItem();
                throw std::runtime_error(
                    "restored sidebar lost resized width (winAct=" + std::to_string(window->isActive() ? 1 : 0) +
                    " focus=" + std::string(focusObj ? focusObj->metaObject()->className() : "none") +
                    " sbProp=" + std::to_string(window->property("sidebarVisible").toBool() ? 1 : 0) +
                    " sbVis=" + std::to_string(sidebar->isVisible() ? 1 : 0) +
                    " sbW=" + std::to_string(sidebar->width()) +
                    " expected=" + std::to_string(resizedSidebarWidth) + ")");
            }
            drag("sidebarSplitHandle", -80, 0);
            wait([&]{return std::abs(sidebar->width() - initialSidebarWidth) < 12.0;},"dragging sidebarSplitHandle back did not shrink sidebar");

            rpc("session.overlay.open", {{"text", "resizable overlay"}, {"sizePercent", 55}});
            wait([&]{
                auto* card = qobject_cast<QQuickItem*>(find("overlayCard"));
                auto* rh = qobject_cast<QQuickItem*>(find("overlayResizeRight"));
                return card && card->isVisible() && rh && rh->isVisible() && card->width() > 60.0 && card->height() > 60.0;
            },"resizable text overlay did not appear");
            auto* overlayCard = qobject_cast<QQuickItem*>(find("overlayCard"));
            const double baseOverlayW = overlayCard->width();
            const double baseOverlayH = overlayCard->height();
            drag("overlayResizeRight", 40, 0);
            wait([&]{return overlayCard->width() >= baseOverlayW + 25.0;},"dragging overlay right handle did not widen overlay");
            drag("overlayResizeBottomRight", 0, 40);
            wait([&]{return overlayCard->height() >= baseOverlayH + 25.0;},"dragging overlay corner handle did not heighten overlay");
            const double widenedOverlayW = overlayCard->width();
            const double heightenedOverlayH = overlayCard->height();
            rpc("session.status", {{"status", "active"}});
            QTest::qWait(80);
            require(std::abs(overlayCard->width() - widenedOverlayW) < 4.0 &&
                    std::abs(overlayCard->height() - heightenedOverlayH) < 4.0,
                    "snapshot reset resized overlay geometry");
            {
                auto* rh = qobject_cast<QQuickItem*>(find("overlayResizeRight"));
                require(rh && rh->isVisible(), "overlayResizeRight missing for double-click reset");
                QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, rh->mapToScene(QPointF(rh->width() * 0.5, rh->height() * 0.5)).toPoint());
            }
            wait([&]{return std::abs(overlayCard->width() - baseOverlayW) < 8.0 && std::abs(overlayCard->height() - baseOverlayH) < 8.0;},"double-clicking overlay handle did not reset overlay size");
            click("overlayCloseButton");
            wait([&]{return !find("overlayCard");},"overlay close button did not close overlay");
            if (!webenginePlugin.available) {
                const auto versionResult = rpc("version");
                const auto& caps = versionResult.at("capabilities");
                require(!std::ranges::contains(caps, "html-overlay"),
                        "html-overlay should be absent without the WebEngine plugin");
                const auto rejected = Json::parse(shellstead::rpc(endpoint, {
                    {"cmd", "session.overlay.open"},
                    {"target", "active"},
                    {"args", {{"html", "<p>no-plugin</p>"}}},
                    {"token", token}
                }));
                require(!rejected.value("ok", true), "html overlay should fail without the WebEngine plugin");
            } else {
                const auto versionResult = rpc("version");
                const auto& caps = versionResult.at("capabilities");
                require(std::ranges::contains(caps, "html-overlay"),
                        "html-overlay capability missing when WebEngine plugin is loaded");
                rpc("session.overlay.open",
                    {{"html", "<html><head><title>Shellstead HTML</title></head><body><p>WebOverlay ok</p></body></html>"},
                     {"sizePercent", 65}});
                wait([&] {
                    auto* card = qobject_cast<QQuickItem*>(find("overlayCard"));
                    auto* web = qobject_cast<QQuickItem*>(find("webOverlay"));
                    return card && card->isVisible() && web && web->isVisible() &&
                           web->width() > 60.0 && web->height() > 60.0 &&
                           !web->property("loading").toBool() &&
                           web->property("title").toString() == QStringLiteral("Shellstead HTML");
                }, "html WebOverlay did not finish loading");
                click("overlayCloseButton");
                wait([&] { return !find("overlayCard"); }, "html WebOverlay close button failed");
                const QByteArray testUrlEnv = qgetenv("SHELLSTEAD_TEST_URL");
                if (!testUrlEnv.isEmpty()) {
                    rpc("session.overlay.open", {{"url", testUrlEnv.toStdString()}, {"sizePercent", 65}});
                    wait([&] {
                        auto* web = qobject_cast<QQuickItem*>(find("webOverlay"));
                        return web && web->isVisible() &&
                               !web->property("loading").toBool() &&
                               web->property("title").toString() == QStringLiteral("Shellstead URL");
                    }, "URL WebOverlay did not finish loading SHELLSTEAD_TEST_URL");
                    click("overlayCloseButton");
                    wait([&] { return !find("overlayCard"); }, "URL WebOverlay close button failed");
                }
            }
            click("brandButton");
            wait([&]{return find("aboutDialog") && find("aboutDialog")->property("visible").toBool();},"about dialog did not open");
            require(find("aboutVersionLabel") &&
                    find("aboutVersionLabel")->property("text").toString() ==
                        QStringLiteral("v") + QStringLiteral(SHELLSTEAD_FULL_VERSION),
                    "about dialog missing complete application version");
            require(find("aboutAuthorLabel") &&
                    find("aboutAuthorLabel")->property("text").toString().contains(QStringLiteral("Vladimir Orlinski")),
                    "about dialog missing author attribution");
            require(find("aboutWebEngineLabel") &&
                    find("aboutWebEngineLabel")->property("text").toString() == webenginePlugin.summary,
                    "about dialog missing expected WebEngine status");
            if (webenginePlugin.available) {
                const QString webText = find("aboutWebEngineLabel")->property("text").toString();
                require(webText.startsWith(QStringLiteral("Loaded · Qt WebEngine ")) &&
                        webText.contains(QStringLiteral("Chromium ")) &&
                        !webenginePlugin.webEngineVersion.isEmpty() &&
                        !webenginePlugin.chromiumVersion.isEmpty(),
                        "about dialog missing Qt WebEngine and Chromium version details");
            }
            QTest::keyClick(window, Qt::Key_Escape);
            wait([&]{return find("aboutDialog") && !find("aboutDialog")->property("visible").toBool();},"Escape did not close about dialog");

            const std::string originalSid = bridge.selectedSession().value(QStringLiteral("id")).toString().toStdString();
            const auto initialSessions = rpc("session.list").at("sessions");
            std::string pickTarget;
            std::string closeTarget;
            for (const auto& entry : initialSessions) {
                const auto name = entry.value("name", "");
                if (name == "agent 1") pickTarget = entry.at("id");
                if (name == "agent 8") closeTarget = entry.at("id");
            }
            require(!pickTarget.empty() && !closeTarget.empty(), "expected dashboard target sessions");
            click("dashboardButton");
            wait([&]{return window->property("dashboardVisible").toBool();},"dashboard open for tile actions");
            const std::string closeButtonName = "dashboardClose-" + closeTarget;
            wait([&]{auto* item = qobject_cast<QQuickItem*>(find(closeButtonName.c_str())); return item && item->isVisible();},"dashboard close button missing");
            click(closeButtonName.c_str());
            wait([&]{
                const auto list = rpc("session.list").at("sessions");
                return std::none_of(list.begin(), list.end(), [&](const auto& s) { return s.at("id") == closeTarget; });
            },"dashboard close button did not close session");
            require(window->property("dashboardVisible").toBool(), "closing a dashboard tile unexpectedly exited dashboard");
            const std::string selectAreaName = "dashboardSelect-" + pickTarget;
            rightClick(selectAreaName.c_str());
            wait([&]{return find("sessionMenu") && find("sessionMenu")->property("visible").toBool();},"dashboard tile context menu did not open");
            QMetaObject::invokeMethod(find("sessionMenu"), "close");
            wait([&]{return find("sessionMenu") && !find("sessionMenu")->property("visible").toBool();},"dashboard tile context menu did not close");
            click(selectAreaName.c_str());
            wait([&]{
                return !window->property("dashboardVisible").toBool() &&
                       bridge.selectedSession().value(QStringLiteral("id")).toString().toStdString() == pickTarget;
            },"clicking dashboard tile did not switch active session");

            const std::string secondWs = rpc("workspace.new", {{"name", "extra-ws"}}).at("id").get<std::string>();
            const std::string secondWsEntry = "workspaceEntry-" + secondWs;
            const std::string secondWsCollapse = "workspaceCollapse-" + secondWs;
            wait([&]{auto* item = qobject_cast<QQuickItem*>(find(secondWsEntry.c_str())); return item && item->isVisible();},"extra workspace sidebar entry missing");
            rightClick(secondWsEntry.c_str());
            wait([&]{return find("workspaceMenu") && find("workspaceMenu")->property("visible").toBool();},"workspace context menu did not open");
            click("wsMenuCollapse");
            wait([&]{
                for (const auto& ws : bridge.workspaces()) {
                    const auto map = ws.toMap();
                    if (map.value(QStringLiteral("id")).toString().toStdString() == secondWs)
                        return map.value(QStringLiteral("collapsed")).toBool();
                }
                return false;
            },"workspace context menu Collapse failed");
            click(secondWsCollapse.c_str());
            wait([&]{
                for (const auto& ws : bridge.workspaces()) {
                    const auto map = ws.toMap();
                    if (map.value(QStringLiteral("id")).toString().toStdString() == secondWs)
                        return !map.value(QStringLiteral("collapsed")).toBool();
                }
                return false;
            },"workspace collapse button Expand failed");

            const std::string pickEntry = "sessionEntry-" + pickTarget;
            rightClick(pickEntry.c_str());
            wait([&]{return find("sessionMenu") && find("sessionMenu")->property("visible").toBool();},"session context menu did not open");
            click("sessionMenuFlag");
            wait([&]{return bridge.selectedSession().value(QStringLiteral("flagged")).toBool();},"session context menu Flag failed");
            rightClick(pickEntry.c_str());
            wait([&]{return find("sessionMenu") && find("sessionMenu")->property("visible").toBool();},"session context menu reopen for rename failed");
            click("sessionMenuRename");
            wait([&]{return find("renameDialog") && find("renameDialog")->property("visible").toBool();},"rename dialog did not open");
            find("renameInput")->setProperty("text", "renamed-agent");
            QMetaObject::invokeMethod(find("renameDialog"), "accept");
            wait([&]{return bridge.selectedSession().value(QStringLiteral("name")).toString() == QStringLiteral("renamed-agent");},"session context menu Rename failed");

            const std::string origEntry = "sessionEntry-" + originalSid;
            rightClick(origEntry.c_str());
            wait([&]{return find("sessionMenu") && find("sessionMenu")->property("visible").toBool();},"session context menu on inactive entry failed");
            click("sessionMenuSelect");
            wait([&]{return bridge.selectedSession().value(QStringLiteral("id")).toString().toStdString() == originalSid;},"session context menu Activate failed");

            rightClick(secondWsEntry.c_str());
            wait([&]{return find("workspaceMenu") && find("workspaceMenu")->property("visible").toBool();},"workspace context menu reopen for close failed");
            click("wsMenuClose");
            wait([&]{
                const auto list = rpc("workspace.list").at("workspaces");
                return std::none_of(list.begin(), list.end(), [&](const auto& ws) { return ws.at("id") == secondWs; });
            },"workspace context menu Close failed");
            const auto beforeWindows = rpc("window.list").at("windows").size();
            click("newWindowButton");
            wait([&]{return rpc("window.list").at("windows").size() == beforeWindows + 1;},"Window + did not create a window");
            require(bridge.error().isEmpty(), "Window + surfaced unexpected error");
            const auto windows = rpc("window.list").at("windows");
            const std::string createdWindow = windows.back().at("id");
            rpc("window.close", {}, createdWindow);
            wait([&]{return rpc("window.list").at("windows").size() == beforeWindows;},"created window close failed");

            rpc("dashboard.control", {{"mode", "on"}});
            wait([&]{return window->property("dashboardVisible").toBool();},"dashboard.control on failed");
            rpc("dashboard.control", {{"mode", "off"}});
            wait([&]{return !window->property("dashboardVisible").toBool();},"dashboard.control off failed");

            const int origW = window->width();
            const int origH = window->height();
            const int targetW = (origW == 1180) ? 1140 : 1180;
            const int targetH = (origH == 760) ? 740 : 760;
            rpc("window.resize", {{"width", targetW}, {"height", targetH}});
            wait([&]{return window->width() == targetW && window->height() == targetH;},"window.resize did not resize window");
            const int restoreW = std::max(760, origW);
            const int restoreH = std::max(460, origH);
            rpc("window.resize", {{"width", restoreW}, {"height", restoreH}});
            wait([&]{return window->width() == restoreW && window->height() == restoreH;},"window.resize restore failed");

            rpc("theme.set", {{"name", "light"}});
            wait([&]{return window->property("isLight").toBool();},"theme.set light failed");
            rpc("theme.set", {{"name", "dark"}});
            wait([&]{return !window->property("isLight").toBool();},"theme.set dark failed");

            std::string defaultWsId;
            std::string watcherId;
            for (const auto& wsVar : bridge.workspaces()) {
                const auto wsMap = wsVar.toMap();
                const auto sessionsList = wsMap.value(QStringLiteral("sessions")).toList();
                bool hasOriginal = false;
                for (const auto& sVar : sessionsList) {
                    const auto sMap = sVar.toMap();
                    const auto sid = sMap.value(QStringLiteral("id")).toString().toStdString();
                    if (sid == originalSid) hasOriginal = true;
                    if (sMap.value(QStringLiteral("parent")).toString().toStdString() == originalSid ||
                        sMap.value(QStringLiteral("name")).toString() == QStringLiteral("watcher")) {
                        watcherId = sid;
                    }
                    for (const auto& cVar : sMap.value(QStringLiteral("companions")).toList()) {
                        const auto cMap = cVar.toMap();
                        if (cMap.value(QStringLiteral("parent")).toString().toStdString() == originalSid ||
                            cMap.value(QStringLiteral("name")).toString() == QStringLiteral("watcher")) {
                            watcherId = cMap.value(QStringLiteral("id")).toString().toStdString();
                        }
                    }
                }
                if (hasOriginal) defaultWsId = wsMap.value(QStringLiteral("id")).toString().toStdString();
            }
            if (watcherId.empty()) {
                for (const auto& entry : rpc("session.list").at("sessions")) {
                    if (entry.value("parent", "") == originalSid || entry.value("name", "") == "watcher") {
                        watcherId = entry.at("id").get<std::string>();
                        break;
                    }
                }
            }
            require(!defaultWsId.empty(), "default workspace id missing");
            require(!watcherId.empty(), "watcher companion id missing");

            rpc("workspace.filter", {{"query", "renamed-agent"}}, defaultWsId);
            const std::string clearFilterName = "workspaceClearFilter-" + defaultWsId;
            wait([&]{
                auto* clearBtn = qobject_cast<QQuickItem*>(find(clearFilterName.c_str()));
                auto* origSidebarItem = qobject_cast<QQuickItem*>(find(origEntry.c_str()));
                auto* pickSidebarItem = qobject_cast<QQuickItem*>(find(pickEntry.c_str()));
                return clearBtn && clearBtn->isVisible() &&
                       pickSidebarItem && pickSidebarItem->isVisible() &&
                       (!origSidebarItem || !origSidebarItem->isVisible());
            },"workspace.filter did not filter sidebar entries");
            click(clearFilterName.c_str());
            wait([&]{
                auto* clearBtn = qobject_cast<QQuickItem*>(find(clearFilterName.c_str()));
                auto* origSidebarItem = qobject_cast<QQuickItem*>(find(origEntry.c_str()));
                return (!clearBtn || !clearBtn->isVisible()) &&
                       origSidebarItem && origSidebarItem->isVisible();
            },"workspaceClearFilter did not restore sidebar entries");

            auto tileId = [](const QVariant& entry) {
                if (entry.typeId() == QMetaType::QString) return entry.toString().toStdString();
                return entry.toMap().value(QStringLiteral("id")).toString().toStdString();
            };
            std::string lastSwarmIssue;
            auto swarmTilesSettled = [&]() {
                const auto tiles = window->property("currentSwarmTiles").toList();
                if (tiles.isEmpty()) { lastSwarmIssue = "currentSwarmTiles empty"; return false; }
                std::vector<QRectF> rects;
                rects.reserve(static_cast<std::size_t>(tiles.size()));
                for (const auto& entry : tiles) {
                    const std::string tid = "swarmTile-" + tileId(entry);
                    auto* item = qobject_cast<QQuickItem*>(find(tid.c_str()));
                    if (!item || !item->isVisible() || item->width() < 40.0 || item->height() < 40.0) {
                        lastSwarmIssue = "tile missing/tiny: " + tid;
                        return false;
                    }
                    const QPointF topLeft = item->mapToScene(QPointF(0.0, 0.0));
                    const QRectF rect(topLeft, QSizeF(item->width(), item->height()));
                    if (rect.left() < -0.5 || rect.top() < -0.5 ||
                        rect.right() > window->width() + 0.5 || rect.bottom() > window->height() + 0.5) {
                        lastSwarmIssue = "tile out of bounds: " + tid + " w=" + std::to_string(rect.right()) +
                                         "/" + std::to_string(window->width()) +
                                         " h=" + std::to_string(rect.bottom()) + "/" + std::to_string(window->height());
                        return false;
                    }
                    for (const auto& prev : rects) {
                        if (prev.intersects(rect.adjusted(2.0, 2.0, -2.0, -2.0))) {
                            lastSwarmIssue = "tiles overlap: " + tid;
                            return false;
                        }
                    }
                    rects.push_back(rect);
                }
                return true;
            };
            auto buttonSettled = [&](const std::string& name) {
                if (!swarmTilesSettled()) return false;
                auto* b = qobject_cast<QQuickItem*>(find(name.c_str()));
                if (!b || !b->isVisible() || b->width() < 10.0 || b->height() < 10.0) return false;
                if (auto* p = b->parentItem(); p && (b->x() < -1.0 || b->x() + b->width() > p->width() + 1.0)) {
                    return false;
                }
                const QPointF center = b->mapToScene(QPointF(b->width() * 0.5, b->height() * 0.5));
                return center.x() >= 0.0 && center.x() < window->width() &&
                       center.y() >= 0.0 && center.y() < window->height();
            };
            auto swarmTermsSettled = [&](int expected) {
                if (!swarmTilesSettled()) return false;
                std::vector<TerminalItem*> terms;
                collectTerminals(window->contentItem(), terms);
                if (std::cmp_less(terms.size(), expected)) {
                    lastSwarmIssue = "too few visible terms: " + std::to_string(terms.size());
                    return false;
                }
                for (const auto* term : terms) {
                    if (term->width() < 65.0 || term->height() < 40.0 ||
                        term->frame().isEmpty() ||
                        term->frame().value("cols").toInt() < 8 ||
                        term->frame().value("rows").toInt() < 3) {
                        lastSwarmIssue = "term unsettled pane=" + term->paneId().toStdString() +
                                         " w=" + std::to_string(term->width()) +
                                         " h=" + std::to_string(term->height()) +
                                         " empty=" + std::to_string(term->frame().isEmpty()) +
                                         " cols=" + std::to_string(term->frame().value("cols").toInt()) +
                                         " rows=" + std::to_string(term->frame().value("rows").toInt());
                        return false;
                    }
                }
                lastSwarmIssue.clear();
                return true;
            };
            click("addPanelButton");
            wait([&]{
                const auto tiles = window->property("currentSwarmTiles").toList();
                std::vector<TerminalItem*> terms;
                collectTerminals(window->contentItem(), terms);
                return window->property("swarmActive").toBool() &&
                       window->property("currentSwarmMode").toString() == QStringLiteral("main-stack") &&
                       tiles.size() == 3 &&
                       terms.size() >= 3 &&
                       swarmTilesSettled();
            },"addPanelButton did not open 3-tile main-stack swarm");

            std::string newPanelId;
            for (const auto& entry : window->property("currentSwarmTiles").toList()) {
                const auto tid = tileId(entry);
                if (tid != originalSid && tid != watcherId) newPanelId = tid;
            }
            require(!newPanelId.empty(), "new companion panel id missing from swarm tiles");

            const std::string promoteWatcher = "swarmPromote-" + watcherId;
            wait([&]{return buttonSettled(promoteWatcher);},"swarmPromote button missing");
            click(promoteWatcher.c_str());
            wait([&]{
                const auto tiles = window->property("currentSwarmTiles").toList();
                return !tiles.isEmpty() && tileId(tiles.front()) == watcherId && swarmTilesSettled();
            },"swarmPromote did not move watcher to lead position");

            auto switchLayout = [&](const char* itemName, const char* modeName, int expectedTiles) {
                click("swarmLayoutButton");
                wait([&]{return find("swarmLayoutMenu") && find("swarmLayoutMenu")->property("visible").toBool();},"swarmLayoutMenu did not open");
                click(itemName);
                wait([&]{return window->property("currentSwarmMode").toString() == QString::fromLatin1(modeName) && swarmTermsSettled(expectedTiles);},"swarm layout switch failed");
            };
            switchLayout("layoutMenuGrid", "grid", 3);

            // 1 shell + 3 companion panels must all appear as live tiles in Dashboard, grouped by workspace with shell/panel badges.
            click("addPanelButton");
            wait([&]{return window->property("currentSwarmTiles").toList().size() == 4 && swarmTermsSettled(4);},"addPanelButton did not reach 1+3 panels");
            std::vector<std::string> fourPanelIds;
            for (const auto& entry : window->property("currentSwarmTiles").toList()) {
                fourPanelIds.push_back(tileId(entry));
            }
            rpc("workspace.new", {{"name", "extra-ws"}});
            std::string extraWsId;
            wait([&]{
                for (const auto& wsVar : bridge.workspaces()) {
                    const auto m = wsVar.toMap();
                    if (m.value(QStringLiteral("name")) == QStringLiteral("extra-ws")) {
                        extraWsId = m.value(QStringLiteral("id")).toString().toStdString();
                        return !extraWsId.empty();
                    }
                }
                return false;
            },"extra workspace missing from bridge");
            rpc("session.new", {{"workspace", extraWsId}, {"name", "extra-shell"}});
            std::string extraSessId;
            wait([&]{
                for (const auto& wsVar : bridge.workspaces()) {
                    const auto m = wsVar.toMap();
                    if (m.value(QStringLiteral("id")).toString().toStdString() != extraWsId) continue;
                    for (const auto& sVar : m.value(QStringLiteral("sessions")).toList()) {
                        const auto sm = sVar.toMap();
                        if (sm.value(QStringLiteral("name")) == QStringLiteral("extra-shell")) {
                            extraSessId = sm.value(QStringLiteral("id")).toString().toStdString();
                            return !extraSessId.empty();
                        }
                    }
                }
                return false;
            },"extra session missing from bridge");
            rpc("session.select", {}, watcherId);
            wait([&]{return bridge.selectedSession().value(QStringLiteral("id")).toString().toStdString() == watcherId && swarmTermsSettled(4);},"failed to keep swarm selected before dashboard check");
            click("dashboardButton");
            wait([&]{return window->property("dashboardVisible").toBool();},"dashboard did not open for 1+3 swarm");
            wait([&]{
                const auto dash = bridge.dashboard();
                for (const auto& id : fourPanelIds) {
                    const bool inModel = std::any_of(dash.begin(), dash.end(), [&](const QVariant& item) {
                        return item.toMap().value(QStringLiteral("id")).toString().toStdString() == id;
                    });
                    if (!inModel) return false;
                    auto* card = qobject_cast<QQuickItem*>(find(("dashboardTile-" + id).c_str()));
                    if (!card || !card->isVisible() || card->width() < 40.0 || card->height() < 40.0) return false;
                    std::vector<TerminalItem*> tileTerms;
                    collectTerminals(card, tileTerms);
                    if (tileTerms.empty() || tileTerms.front()->width() < 40.0 || tileTerms.front()->height() < 40.0 ||
                        tileTerms.front()->frame().isEmpty()) {
                        return false;
                    }
                }
                auto* wsDefaultHdr = qobject_cast<QQuickItem*>(find(("dashboardWorkspace-" + defaultWsId).c_str()));
                auto* wsExtraHdr = qobject_cast<QQuickItem*>(find(("dashboardWorkspace-" + extraWsId).c_str()));
                auto* rootKind = find(("dashboardKindText-" + originalSid).c_str());
                auto* panelKind = find(("dashboardKindText-" + watcherId).c_str());
                auto* extraKind = find(("dashboardKindText-" + extraSessId).c_str());
                return wsDefaultHdr && wsDefaultHdr->isVisible() &&
                       wsExtraHdr && wsExtraHdr->isVisible() &&
                       rootKind && rootKind->property("text").toString() == QStringLiteral("SHELL") &&
                       panelKind && panelKind->property("text").toString().startsWith(QStringLiteral("PANEL")) &&
                       extraKind && extraKind->property("text").toString() == QStringLiteral("SHELL");
            },"dashboard omitted or failed workspace/shell/panel distinction");
            click("dashboardButton");
            if (!QTest::qWaitFor([&]{return !window->property("dashboardVisible").toBool() && window->property("swarmActive").toBool() && swarmTermsSettled(4);}, 8000)) {
                throw std::runtime_error("dashboard close did not restore 1+3 swarm (" + lastSwarmIssue + ")");
            }
            rpc("workspace.close", {}, extraWsId);
            wait([&]{
                for (const auto& wsVar : bridge.workspaces()) {
                    if (wsVar.toMap().value(QStringLiteral("id")).toString().toStdString() == extraWsId) return false;
                }
                return swarmTermsSettled(4);
            },"closing extra workspace failed");

            {
                // Independent per-panel resizing in 4-panel grid view (2D cross, per-row cols, per-col rows, resets).
                const auto tiles = window->property("currentSwarmTiles").toList();
                require(tiles.size() == 4, "expected 4 swarm tiles for independent grid resize");
                auto* t0 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[0])).c_str()));
                auto* t1 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[1])).c_str()));
                auto* t2 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[2])).c_str()));
                auto* t3 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[3])).c_str()));
                require(t0 && t1 && t2 && t3, "4-panel grid tiles missing");
                const double baseW0 = t0->width();
                const double baseW1 = t1->width();
                const double baseW2 = t2->width();
                const double baseH0 = t0->height();
                const double baseH1 = t1->height();
                const double baseH2 = t2->height();
                auto resetGridSizes = [&]() {
                    click("swarmLayoutButton");
                    wait([&]{return find("swarmLayoutMenu") && find("swarmLayoutMenu")->property("visible").toBool();},"swarmLayoutMenu did not open for grid reset");
                    click("layoutMenuResetSizes");
                    wait([&]{
                        auto* cross = qobject_cast<QQuickItem*>(find("swarmGridCrossHandle-0-0"));
                        return std::abs(t0->width() - baseW0) < 8.0 && std::abs(t0->height() - baseH0) < 8.0 &&
                            cross && cross->isVisible() && swarmTermsSettled(4);
                    },"resetting 4-panel grid sizes failed");
                };

                drag("swarmGridCrossHandle-0-0", 35, -25);
                wait([&]{return t0->width() >= baseW0 + 20.0 && t0->height() <= baseH0 - 15.0 && t1->width() <= baseW1 - 20.0 && t2->height() >= baseH2 + 15.0 && swarmTermsSettled(4);},"dragging swarmGridCrossHandle-0-0 did not resize in 2D");
                resetGridSizes();

                drag("swarmGridColHandle-0-0", -70, 0);
                wait([&]{return t0->width() <= baseW0 - 50.0 && std::abs(t2->width() - t3->width()) < 8.0 && swarmTermsSettled(4);},"dragging swarmGridColHandle-0-0 did not resize row 0 independently");
                drag("swarmGridColHandle-1-0", 70, 0);
                wait([&]{return t2->width() >= baseW2 + 50.0 && swarmTermsSettled(4);},"dragging swarmGridColHandle-1-0 did not resize row 1 independently");
                drag("swarmRowHandle-0", 0, -45);
                wait([&]{
                    return t0->height() <= baseH0 - 30.0 && t2->height() >= baseH2 + 30.0 &&
                        t0->width() < t2->width() - 80.0 && t3->width() < t1->width() - 80.0 &&
                        t0->height() < t2->height() - 50.0 && swarmTermsSettled(4);
                },"4-panel row-wise independent sizing failed");

                doubleClick("swarmGridColHandle-0-0");
                wait([&]{return std::abs(t0->width() - t1->width()) < 8.0 && swarmTermsSettled(4);},"double-click swarmGridColHandle-0-0 did not reset row 0");
                doubleClick("swarmGridColHandle-1-0");
                wait([&]{
                    auto* cross = qobject_cast<QQuickItem*>(find("swarmGridCrossHandle-0-0"));
                    return std::abs(t2->width() - t3->width()) < 8.0 && cross && cross->isVisible() && swarmTermsSettled(4);
                },"double-click swarmGridColHandle-1-0 did not collapse grid back to auto");
                resetGridSizes();

                drag("swarmGridRowHandle-0-0", 0, -45);
                wait([&]{return t0->height() <= baseH0 - 30.0 && std::abs(t1->height() - t3->height()) < 8.0 && swarmTermsSettled(4);},"dragging swarmGridRowHandle-0-0 did not resize col 0 independently");
                drag("swarmGridRowHandle-1-0", 0, 45);
                wait([&]{return t1->height() >= baseH1 + 30.0 && swarmTermsSettled(4);},"dragging swarmGridRowHandle-1-0 did not resize col 1 independently");
                drag("swarmColHandle-0", -55, 0);
                wait([&]{
                    return t0->width() <= baseW0 - 35.0 && t1->width() >= baseW1 + 35.0 &&
                        t0->height() < t1->height() - 60.0 && t3->height() < t2->height() - 60.0 &&
                        t0->width() < t1->width() - 70.0 && swarmTermsSettled(4);
                },"4-panel col-wise independent sizing failed");
                resetGridSizes();
            }

            // 1 shell + 5 companion panels -> close 2 must keep 4 rendered panels (not solo shell).
            auto closeExtraPanel = [&](int expectedAfter) {
                std::string target;
                for (const auto& entry : window->property("currentSwarmTiles").toList()) {
                    const auto tid = tileId(entry);
                    if (tid != originalSid && tid != watcherId && tid != newPanelId) target = tid;
                }
                require(!target.empty(), "expected extra companion panel to close");
                const std::string closeBtn = "swarmClose-" + target;
                wait([&]{return buttonSettled(closeBtn);},"extra swarmClose button missing");
                click(closeBtn.c_str());
                wait([&]{
                    const auto tiles = window->property("currentSwarmTiles").toList();
                    return tiles.size() == expectedAfter && std::none_of(tiles.begin(), tiles.end(), [&](const auto& entry) {
                        return tileId(entry) == target;
                    });
                },"closing extra companion panel failed");
            };
            for (int i = 0; i < 2; ++i) {
                click("addPanelButton");
                wait([&]{return swarmTermsSettled(i + 5);},"add 1+5 panels in grid");
            }
            switchLayout("layoutMenuColumns", "columns", 6);
            closeExtraPanel(5);
            closeExtraPanel(4);
            wait([&]{return window->property("swarmActive").toBool() && window->property("currentSwarmMode").toString() == QStringLiteral("columns") && swarmTermsSettled(4);},"closing 2 of 1+5 panels in columns did not preserve 4 live tiles");
            {
                const auto tiles = window->property("currentSwarmTiles").toList();
                auto* col0 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[0])).c_str()));
                require(col0, "columns tile 0 missing before resize");
                const double baseColW = col0->width();
                drag("swarmColHandle-0", 60, 0);
                wait([&]{return col0->width() >= baseColW + 40.0 && swarmTermsSettled(4);},"dragging swarmColHandle-0 did not resize column");
            }

            for (int i = 0; i < 2; ++i) {
                click("addPanelButton");
                wait([&]{return window->property("currentSwarmTiles").toList().size() == i + 5;},"re-add 1+5 panels for main-stack");
            }
            switchLayout("layoutMenuMainStack", "main-stack", 6);
            closeExtraPanel(5);
            closeExtraPanel(4);
            wait([&]{return window->property("swarmActive").toBool() && window->property("currentSwarmMode").toString() == QStringLiteral("main-stack") && swarmTermsSettled(4);},"closing 2 of 1+5 panels in main-stack did not preserve 4 live tiles");
            {
                const auto tiles = window->property("currentSwarmTiles").toList();
                auto* leadTile = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[0])).c_str()));
                auto* stack0Tile = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[1])).c_str()));
                require(leadTile && stack0Tile, "main-stack tiles missing before resize");
                const double baseLeadW = leadTile->width();
                const double baseStackH = stack0Tile->height();
                drag("swarmMainHandle", -70, 0);
                wait([&]{return leadTile->width() <= baseLeadW - 45.0 && swarmTermsSettled(4);},"dragging swarmMainHandle did not narrow lead tile");
                drag("swarmStackHandle-0", 0, 50);
                wait([&]{return stack0Tile->height() >= baseStackH + 30.0 && swarmTermsSettled(4);},"dragging swarmStackHandle-0 did not heighten stack tile");
                click("swarmLayoutButton");
                wait([&]{return find("swarmLayoutMenu") && find("swarmLayoutMenu")->property("visible").toBool();},"swarmLayoutMenu did not open for reset");
                click("layoutMenuResetSizes");
                wait([&]{
                    return std::abs(leadTile->width() - baseLeadW) < 8.0 &&
                           std::abs(stack0Tile->height() - baseStackH) < 8.0 &&
                           swarmTermsSettled(4);
                },"layoutMenuResetSizes did not restore default main-stack sizes");
            }

            closeExtraPanel(3);
            switchLayout("layoutMenuRows", "rows", 3);
            {
                const auto tiles = window->property("currentSwarmTiles").toList();
                auto* row0Tile = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[0])).c_str()));
                require(row0Tile, "rows tile 0 missing before resize");
                const double baseRowH = row0Tile->height();
                drag("swarmRowHandle-0", 0, 50);
                wait([&]{return row0Tile->height() >= baseRowH + 30.0 && swarmTermsSettled(3);},"dragging swarmRowHandle-0 did not heighten row");
            }
            switchLayout("layoutMenuGrid", "grid", 3);
            {
                const auto tiles = window->property("currentSwarmTiles").toList();
                auto* grid0 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[0])).c_str()));
                auto* grid1 = qobject_cast<QQuickItem*>(find(("swarmTile-" + tileId(tiles[1])).c_str()));
                require(grid0 && grid1, "grid tiles missing before resize");
                const double baseGrid0W = grid0->width();
                const double baseGrid1H = grid1->height();
                drag("swarmColHandle-0", -50, 0);
                wait([&]{return grid0->width() <= baseGrid0W - 30.0 && swarmTermsSettled(3);},"dragging grid swarmColHandle-0 did not resize column");
                drag("swarmRowHandle-0", 0, 50);
                wait([&]{return grid1->height() >= baseGrid1H + 30.0 && swarmTermsSettled(3);},"dragging grid swarmRowHandle-0 did not resize row");
                click("swarmLayoutButton");
                wait([&]{return find("swarmLayoutMenu") && find("swarmLayoutMenu")->property("visible").toBool();},"swarmLayoutMenu did not open for grid reset");
                click("layoutMenuResetSizes");
                wait([&]{return swarmTermsSettled(3);},"grid layoutMenuResetSizes failed");
            }

            const std::string closeNewPanel = "swarmClose-" + newPanelId;
            wait([&]{return buttonSettled(closeNewPanel);},"swarmClose button missing");
            click(closeNewPanel.c_str());
            wait([&]{
                const auto tiles = window->property("currentSwarmTiles").toList();
                return tiles.size() == 2 && std::none_of(tiles.begin(), tiles.end(), [&](const auto& entry) {
                    return tileId(entry) == newPanelId;
                }) && swarmTilesSettled();
            },"swarmClose did not remove newly added companion panel");

            const std::string soloOrig = "swarmSolo-" + originalSid;
            wait([&]{return buttonSettled(soloOrig);},"swarmSolo button missing");
            click(soloOrig.c_str());
            wait([&]{
                auto* primary = qobject_cast<TerminalItem*>(find("primaryTerminal"));
                return !window->property("swarmActive").toBool() &&
                       bridge.selectedSession().value(QStringLiteral("id")).toString().toStdString() == originalSid &&
                       primary && primary->isVisible() && !primary->frame().isEmpty();
            },"swarmSolo did not restore original solo session");
#ifndef Q_OS_WIN
            // Keep the GUI event loop busy while two different rows change.
            // The next capture must include every row newer than the applied cursor.
            auto live=qobject_cast<TerminalItem*>(find("primaryTerminal"));
            require(live,"primary terminal after dashboard");
            auto waitOutputWithoutGui=[&](const char* marker) {
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(rpc("session.text",{{"pane","left"}}).at("text").get<std::string>().find(marker)==std::string::npos) {
                    require(std::chrono::steady_clock::now()<deadline,"output while GUI stalled");
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            };
            rpc("session.type",{{"pane","left"},{"text","printf '\\033[8;1HROW_%s\\n' ALPHA\n"}});
            waitOutputWithoutGui("ROW_ALPHA");
            rpc("session.type",{{"pane","left"},{"text","printf '\\033[11;1HROW_%s\\n' BETA\n"}});
            waitOutputWithoutGui("ROW_BETA");
            require(bridge.diagnostics().value("pendingUpdates").toInt()<=1,"unbounded queued GUI work");
            wait([&] {
                const QString visible = live->visibleText();
                return visible.contains("ROW_ALPHA") && visible.contains("ROW_BETA");
            },"GUI backpressure lost a terminal row");
            std::cout<<"PASS: GUI stall retains independent row updates\n";
#endif
        }
        QTest::qWait(250);
        require(window->rendererInterface()->graphicsApi()!=QSGRendererInterface::Software,"software scenegraph cannot test QRhi surface");
        require(window->grabWindow().save(QString::fromStdString(screenshot+".png")),"terminal screenshot");
        if (mode == "exercise") {
            if (!window->isActive()) {
                window->requestActivate();
                if (!QTest::qWaitFor([&] { return window->isActive(); }, 2000)) {
                    window->requestActivate();
                }
            }
            // D04: 40-item picker auto-scrolls on keyboard Down navigation and submits visible selection.
            Json manyItems = Json::array();
            for (int i = 0; i < 40; ++i) {
                manyItems.push_back({{"id", "choice-" + std::to_string(i)}, {"label", "Choice " + std::to_string(i)}});
            }
            const auto longPick = rpc("pick.open", {{"items", std::move(manyItems)}}).at("id").get<std::string>();
            wait([&] {
                auto* p = find("remotePrompt");
                auto* l = find("pickList");
                return p && p->property("visible").toBool() && p->property("shownJob").toString().toStdString() == longPick &&
                       l && l->property("count").toInt() == 40;
            }, "D04 40-choice picker not ready");
            auto* queryItem = qobject_cast<QQuickItem*>(find("remoteQuery"));
            require(queryItem, "remoteQuery missing for D04 check");
            queryItem->forceActiveFocus();
            for (int step = 0; step < 20; ++step) {
                QTest::keyClick(window, Qt::Key_Down);
            }
            wait([&] { return find("remotePrompt")->property("selectedIndex").toInt() == 20; }, "D04 selectedIndex did not advance to 20");
            wait([&] {
                auto* listItem = qobject_cast<QQuickItem*>(find("pickList"));
                auto* target = qobject_cast<QQuickItem*>(find("pick-choice-20"));
                if (!listItem || !target) return false;
                const double contentY = listItem->property("contentY").toDouble();
                const double listH = listItem->height();
                const double itemY = target->y();
                const double itemH = target->height();
                return contentY > 0.0 && itemY >= contentY - 1.0 && itemY + itemH <= contentY + listH + 1.0;
            }, "D04 selected picker item 20 was not scrolled into view");
            QTest::keyClick(window, Qt::Key_Return);
            wait([&] {
                const auto res = rpc("pick.result", {}, longPick).at("pick");
                return res.value("result", "") == "picked" && res.value("id", "") == "choice-20";
            }, "D04 Enter did not pick item 20");
            wait([&] {
                auto* p = find("remotePrompt");
                return !p || !p->property("visible").toBool();
            }, "D04 picker did not close after selection");

            // D05: Main toolbar does not overflow at minimum 760x460 size.
            window->resize(760, 460);
            wait([&] {
                auto* overflow = qobject_cast<QQuickItem*>(find("toolbarOverflowButton"));
                auto* quitBtn = qobject_cast<QQuickItem*>(find("quitButton"));
                return overflow && overflow->isVisible() && quitBtn &&
                       (quitBtn->mapToScene(QPointF(quitBtn->width(), 0)).x() <= static_cast<double>(window->width()) + 0.5);
            }, "D05 toolbar overflowed or overflow button missing at 760x460");
            window->resize(1280, 800);
            wait([&] {
                auto* overflow = qobject_cast<QQuickItem*>(find("toolbarOverflowButton"));
                return window->width() >= 1200 && overflow && !overflow->isVisible();
            }, "toolbar did not restore non-compact layout at 1280x800");

            QSignalSpy closedSpy(&bridge, &Bridge::windowClosedRequested);
            click("quitButton");
            require(closedSpy.count() == 1, "Quit button did not request window exit");
            rpc("quick", {{"mode", "on"}});
            wait([&] { auto* q = qobject_cast<QQuickWindow*>(find("quickWindow")); return q && q->isVisible(); }, "quick window missing before close test");
            window->close();
            wait([&] { return closedSpy.count() == 2; }, "closing main window with Quick open did not request GUI exit");
            rpc("quick", {{"mode", "off"}});
            wait([&] { auto* q = qobject_cast<QQuickWindow*>(find("quickWindow")); return !q || !q->isVisible(); }, "quick window did not close cleanly");
            QTest::qWait(50);
        }
        std::cout<<"PASS: Qt input, panes, modal controls, dashboard and QRhi frame ("<<mode<<")\n";
        return 0;
    } catch(const std::exception&error) {window->grabWindow().save(QString::fromStdString(screenshot+"-failure.png"));std::cerr<<error.what()<<'\n';return 1;}
}
