// Native Qt integration driver: real QML controls, input events and QRhi rendering.
#include "bridge.hpp"
#include "terminal_item.hpp"
#include "shellstead/ipc.hpp"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>
#include <QClipboard>
#include <iostream>

using shellstead::Json;
int main(int argc,char**argv) {
    if (argc != 5) return 2;
    const std::string endpoint=argv[1],token=shellstead::read_token(argv[2]), screenshot=argv[3], mode=argv[4];
    int count=1; QGuiApplication app(count,argv);QQuickStyle::setStyle("Fusion");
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
        if(!result.value("ok",false))throw std::runtime_error(result.dump());return result.at("result");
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
            wait([&]{return find("remotePrompt")->property("visible").toBool();},"escape prompt missing");
            QTest::keyClick(window,Qt::Key_Escape);
            wait([&]{return rpc("ask.result",{},escape).at("ask").value("result","")=="escaped";},"Escape did not cancel prompt");
            click("dashboardButton");
            wait([&]{return window->property("dashboardVisible").toBool();},"dashboard missing");
            QTest::qWait(250);require(window->grabWindow().save(QString::fromStdString(screenshot+"-dashboard.png")),"dashboard screenshot");
            click("dashboardButton");
        }
        QTest::qWait(250);
        require(window->rendererInterface()->graphicsApi()!=QSGRendererInterface::Software,"software scenegraph cannot test QRhi surface");
        require(window->grabWindow().save(QString::fromStdString(screenshot+".png")),"terminal screenshot");
        std::cout<<"PASS: Qt input, panes, modal controls, dashboard and QRhi frame ("<<mode<<")\n";
        return 0;
    } catch(const std::exception&error) {window->grabWindow().save(QString::fromStdString(screenshot+"-failure.png"));std::cerr<<error.what()<<'\n';return 1;}
}
