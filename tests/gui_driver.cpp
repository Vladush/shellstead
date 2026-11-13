// Native Qt integration driver: real QML controls, input events and QRhi rendering.
#include "bridge.hpp"
#include "terminal_item.hpp"
#include "shellstead/ipc.hpp"
#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>
#include <QClipboard>
#include <QScreen>
#include <array>
#include <fstream>
#include <mutex>
#include <iostream>
#include <span>

using shellstead::Json;
int main(int argc,char**argv) {
    if (argc != 5) return 2;
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
    const std::string endpoint=args[1],token=shellstead::read_token(args[2]), screenshot=args[3], mode=args[4];
    int count=1; std::array<char*, 2> qt_argv{args[0], nullptr}; QApplication app(count,qt_argv.data());QQuickStyle::setStyle("Fusion");
    qmlRegisterType<TerminalItem>("Shellstead",1,0,"TerminalSurface");
    qmlRegisterUncreatableType<Bridge>("Shellstead",1,0,"Bridge","Provided by application");
    Bridge bridge(endpoint,token,"");QQmlApplicationEngine engine;engine.rootContext()->setContextProperty("controller",&bridge);
    engine.load(QUrl("qrc:/src/gui/qml/Main.qml"));if(engine.rootObjects().isEmpty())return 3;
    auto window=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
    auto require=[](bool condition,const char* message){if(!condition)throw std::runtime_error(message);};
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
    try {
        wait([&]{return bridge.connected()&&!bridge.selectedSession().isEmpty();},"GUI did not attach");
        require(QTest::qWaitForWindowExposed(window),"window not exposed");window->requestActivate();
        wait([&]{auto t=qobject_cast<TerminalItem*>(find("primaryTerminal"));return t&&!t->frame().isEmpty();},"terminal frame missing");
        auto terminal=qobject_cast<TerminalItem*>(find("primaryTerminal"));
        terminal->forceActiveFocus();
        if(mode=="performance") {
#ifdef Q_OS_WIN
            throw std::runtime_error("performance output generator currently requires a POSIX shell");
#else
            using Clock=std::chrono::steady_clock;
            struct Swaps {std::mutex mutex;std::vector<Clock::time_point> times;};
            auto swaps=std::make_shared<Swaps>();
            auto connection=QObject::connect(window,&QQuickWindow::frameSwapped,window,[swaps] {
                std::lock_guard lock(swaps->mutex);swaps->times.push_back(Clock::now());
            },Qt::DirectConnection);
            auto text=[&] {
                return terminal->visibleText();
            };
            auto waitFine=[&](auto condition) {
                const auto deadline=Clock::now()+std::chrono::seconds(8);
                while(!condition()) {require(Clock::now()<deadline,"performance sample timed out");QTest::qWait(1);}
            };
            auto stats=[](std::vector<double> values) {
                if(values.empty())throw std::runtime_error("no performance samples");
                std::sort(values.begin(),values.end());
                return Json{{"samples",values.size()},{"median_ms",values[values.size()/2]},
                    {"p95_ms",values[std::size_t(.95*static_cast<double>(values.size()-1))]},{"max_ms",values.back()}};
            };
            std::vector<double> merged,swapped;
            for(int i=0;i<12;++i) {
                const auto suffix=std::to_string(1000+i);
                rpc("session.type",{{"text","printf 'PERF_%s\\n' "+suffix}});
                waitFine([&]{return text().contains(QString::fromStdString(suffix));});
                const auto began=Clock::now();QTest::keyClick(window,Qt::Key_Return);
                waitFine([&]{return text().contains(QString::fromStdString("PERF_"+suffix));});
                const auto applied=Clock::now();
                std::size_t count = 0;
                {std::lock_guard lock(swaps->mutex);count=swaps->times.size();}
                window->update();
                waitFine([&]{std::lock_guard lock(swaps->mutex);return swaps->times.size()>count;});
                Clock::time_point swap;
                {std::lock_guard lock(swaps->mutex);swap=swaps->times[count];}
                if(i>=2) { // two warmups
                    merged.push_back(std::chrono::duration<double,std::milli>(applied-began).count());
                    swapped.push_back(std::chrono::duration<double,std::milli>(swap-began).count());
                }
            }
            rpc("session.type",{{"text","i=0; while [ \"$i\" -lt 10000 ]; do printf 'SCROLL_%06d\\n' \"$i\"; i=$((i+1)); sleep 0.005; done\n"}});
            waitFine([&]{return text().contains("SCROLL_000001");});
            QTest::qWait(500);
            {std::lock_guard lock(swaps->mutex);swaps->times.clear();}
            const auto began=Clock::now();QTest::qWait(6000);
            std::vector<double> intervals;std::size_t count = 0;
            {std::lock_guard lock(swaps->mutex);count=swaps->times.size();
                for(std::size_t i=1;i<count;++i)intervals.push_back(std::chrono::duration<double,std::milli>(swaps->times[i]-swaps->times[i-1]).count());}
            const auto seconds=std::chrono::duration<double>(Clock::now()-began).count();
            QObject::disconnect(connection);
            Json report={{"method","10 Enter-key samples after 2 warmups: GUI marker merge and next Qt frameSwapped callback. Six-second scrolling swap cadence after warmup. Callbacks are not compositor presentation or photon latency."},
                {"platform",QGuiApplication::platformName().toStdString()},
                {"screen_refresh_hz",window->screen()->refreshRate()},{"device_pixel_ratio",window->devicePixelRatio()},
                {"window_width",window->width()},{"window_height",window->height()},
                {"cols",terminal->frame().value("cols").toInt()},{"rows",terminal->frame().value("rows").toInt()},
                {"enter_to_gui_merge",stats(merged)},{"enter_to_next_swap",stats(swapped)},
                {"scroll_swap_intervals",stats(intervals)},{"scroll_swaps",count},{"scroll_seconds",seconds},
                {"scroll_swaps_per_second",static_cast<double>(count)/seconds},
                {"cache_entries",bridge.diagnostics().value("cacheEntries").toInt()},
                {"pending_updates",bridge.diagnostics().value("pendingUpdates").toInt()}};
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
            rpc("quick",{{"mode","off"}});window->requestActivate();
            // QML fuzzy picker: type filter and click the surviving choice.
            auto pick=rpc("pick.open",{{"items",Json::array({{{"id","alpha"},{"label","Alpha"}},{{"id","beta"},{"label","Beta"}}})}}).at("id").get<std::string>();
            wait([&]{return find("remotePrompt")->property("visible").toBool();},"picker not visible");
            find("remoteQuery")->setProperty("text","bt");
            wait([&]{return find("pick-beta")&&find("pick-beta")->property("visible").toBool();},"filtered item missing");
            require(!find("pick-alpha")->property("visible").toBool(),"fuzzy filter mismatch");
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
        std::cout<<"PASS: Qt input, panes, modal controls, dashboard and QRhi frame ("<<mode<<")\n";
        return 0;
    } catch(const std::exception&error) {window->grabWindow().save(QString::fromStdString(screenshot+"-failure.png"));std::cerr<<error.what()<<'\n';return 1;}
}
