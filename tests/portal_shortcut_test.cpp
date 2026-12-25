// Runs against a real, isolated session bus and an adversarial fake portal.
#include "portal_shortcut.hpp"
#include "hotkey.hpp"
#include "test_support.hpp"
#include <QDBusMetaType>
#include <QDBusVirtualObject>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <iostream>
#include <span>

namespace {
using shellstead::test::require;
const QString service = QStringLiteral("org.freedesktop.portal.Desktop");
const QString desktop = QStringLiteral("/org/freedesktop/portal/desktop");
const QString shortcuts = QStringLiteral("org.freedesktop.portal.GlobalShortcuts");
template<class Predicate> void wait(Predicate predicate, const char* message) {
    require(QTest::qWaitFor(predicate, 4000), message);
}

class FakePortal final : public QDBusVirtualObject {
public:
    QDBusConnection bus = QDBusConnection::sessionBus();
    QStringList calls, closed;
    QString session, pendingRequest;
    QString registryError;
    uint createCode = 0, bindCode = 0;
    uint portalVersion = 1;
    bool holdCreate = false, holdBind = false, emptyBinding = false, invalidSession = false;
    bool alternateRequest = false, earlyResponse = true;
    bool configureShortcutsCalled = false;
    QString configuredParentWindow;
    PortalBindings bindings;
    int creates = 0, binds = 0;
    [[nodiscard]] QString introspect(const QString&) const override { return {}; }
    void signal(const QString& path, const QString& interface, const QString& member, const QVariantList& args) const {
        auto message = QDBusMessage::createSignal(path, interface, member);
        message.setArguments(args); require(bus.send(message), "send fake portal signal");
    }
    void respond(const QString& path, uint code, const QVariantMap& results) const {
        signal(path, QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"), {code, results});
    }
    void key(const QString& path, const QString& id, bool down) const {
        signal(desktop, shortcuts, down ? QStringLiteral("Activated") : QStringLiteral("Deactivated"),
            {QVariant::fromValue(QDBusObjectPath(path)), id, QVariant::fromValue(qulonglong{123}),
             QVariantMap{{QStringLiteral("activation_token"), QStringLiteral("fixture-token")}}});
    }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        calls.append(message.member());
        if (message.member() == "Register") {
            require(message.arguments().at(0).toString() == "io.github.vladush.Shellstead", "stable portal app id");
            connection.send(registryError.isEmpty() ? message.createReply() : message.createErrorReply(registryError, "fixture registry error"));
            return true;
        }
        // org.freedesktop.DBus.Properties.Get for version discovery
        if (message.member() == "Get" && message.interface() == QStringLiteral("org.freedesktop.DBus.Properties")) {
            const auto args = message.arguments();
            const QString iface = args.at(0).toString();
            const QString prop = args.at(1).toString();
            if (iface == QStringLiteral("org.freedesktop.portal.GlobalShortcuts") && prop == QStringLiteral("version")) {
                connection.send(message.createReply(QVariant(portalVersion)));
                return true;
            }
            connection.send(message.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.InvalidArgs"), "unknown property"));
            return true;
        }
        if (message.member() == "ConfigureShortcuts") {
            configureShortcutsCalled = true;
            const auto args = message.arguments();
            configuredParentWindow = args.at(1).toString();
            connection.send(message.createReply());
            return true;
        }
        if (message.member() == "Close") {
            closed.append(message.path()); connection.send(message.createReply()); return true;
        }
        require(message.member() == "CreateSession" || message.member() == "BindShortcuts", "unexpected portal method");
        const auto options = qdbus_cast<QVariantMap>(message.arguments().last());
        const auto sender = message.service().mid(1).replace('.', '_');
        auto requestPath = desktop + "/request/" + sender + '/' + options.value("handle_token").toString();
        if (alternateRequest) requestPath += "_alternate";
        pendingRequest = requestPath;
        uint code = 0;
        bool hold = false;
        QVariantMap results;
        if (message.member() == "CreateSession") {
            ++creates;
            session = desktop + "/session/" + sender + '/' + options.value("session_handle_token").toString();
            code = createCode; hold = holdCreate;
            results.insert("session_handle", invalidSession ? QStringLiteral("invalid") : session);
        } else {
            ++binds;
            require(qdbus_cast<QDBusObjectPath>(message.arguments().at(0)).path() == session, "bind owns created session");
            bindings = qdbus_cast<PortalBindings>(message.arguments().at(1));
            require(bindings.size() == 1 && bindings.front().id == "toggle-quick", "one stable shortcut id");
            require(bindings.front().options.value("preferred_trigger") == "CTRL+grave", "XDG trigger syntax");
            require(!bindings.front().options.value("description").toString().isEmpty(), "human-readable shortcut description");
            code = bindCode; hold = holdBind;
            // Include trigger_description in the bound shortcut options.
            PortalBindings responseBindings = bindings;
            for (auto& b : responseBindings) {
                if (b.id == QStringLiteral("toggle-quick")) {
                    b.options.insert(QStringLiteral("trigger_description"),
                                     QStringLiteral("Ctrl+Backquote"));
                    break;
                }
            }
            results.insert("shortcuts", QVariant::fromValue(emptyBinding ? PortalBindings{} : responseBindings));
        }
        if (!hold && earlyResponse && !alternateRequest) respond(requestPath, code, results);
        connection.send(message.createReply(QVariant::fromValue(QDBusObjectPath(requestPath))));
        if (!hold && (!earlyResponse || alternateRequest)) QTimer::singleShot(30, this,
            [this, requestPath, code, results] { respond(requestPath, code, results); });
        return true;
    }
    void reset() {
        calls.clear(); closed.clear(); session.clear(); pendingRequest.clear(); registryError.clear();
        createCode = bindCode = 0; portalVersion = 1; holdCreate = holdBind = emptyBinding = invalidSession = alternateRequest = false;
        earlyResponse = true; bindings.clear(); creates = binds = 0;
        configureShortcutsCalled = false; configuredParentWindow.clear();
    }
};

void success_and_signal_filtering(FakePortal& fake) {
    QString session;
    {
        PortalShortcut portal;
        QSignalSpy activated(&portal, &PortalShortcut::activated);
        portal.start(); portal.start(); // idempotent; a session can only bind once
        wait([&] { return portal.registered(); }, "portal bound with Response before method reply");
        require(fake.calls.mid(1, 3) == QStringList{"Register", "CreateSession", "BindShortcuts"}, "host identity precedes portal calls");
        require(fake.creates == 1 && fake.binds == 1, "one session and binding");
        session = fake.session;
        fake.key(session + "_other", "toggle-quick", true);
        fake.key(session, "unrelated", true);
        fake.key(session, "toggle-quick", true);
        fake.key(session, "toggle-quick", true);
        wait([&] { return activated.size() == 1; }, "activation delivered exactly once per press");
        require(activated.at(0).at(0).toString() == "fixture-token", "activation token preserved");
        fake.key(session, "toggle-quick", false); fake.key(session, "toggle-quick", true);
        wait([&] { return activated.size() == 2; }, "release permits next activation");
        fake.signal(desktop, shortcuts, "ShortcutsChanged", {QVariant::fromValue(QDBusObjectPath(session)), QVariant::fromValue(PortalBindings{})});
        wait([&] { return !portal.registered(); }, "removed binding disables activation");
        fake.key(session, "toggle-quick", true);
        fake.signal(desktop, shortcuts, "ShortcutsChanged", {QVariant::fromValue(QDBusObjectPath(session)), QVariant::fromValue(fake.bindings)});
        wait([&] { return portal.registered(); }, "restored binding enables activation");
        require(activated.size() == 2, "removed shortcut does not activate");
    }
    wait([&] { return fake.closed.contains(session); }, "destruction closes portal session");
}

void failures_and_cleanup(FakePortal& fake) {
    for (int scenario = 0; scenario < 7; ++scenario) {
        fake.reset();
        fake.createCode = scenario == 0 ? 1 : 0;
        fake.bindCode = scenario == 1 ? 2 : 0;
        fake.emptyBinding = scenario == 2;
        fake.invalidSession = scenario == 3;
        fake.holdCreate = scenario == 4;
        fake.holdBind = scenario == 5;
        if (scenario == 6) fake.registryError = "org.freedesktop.DBus.Error.AccessDenied";
        PortalShortcut portal(nullptr, 200);
        QSignalSpy unavailable(&portal, &PortalShortcut::unavailable);
        portal.start();
        wait([&] { return !unavailable.empty(); }, "denial/malformed response/timeout reported");
        require(!portal.registered(), "failure never reports registered");
        if (scenario == 6) require(fake.creates == 0, "registry denial is not bypassed");
        else wait([&] { return fake.closed.contains(fake.session); }, "failed session closed");
        if (scenario == 4 || scenario == 5) {
            wait([&] { return fake.closed.contains(fake.pendingRequest); }, "timeout closes pending request");
            fake.respond(fake.pendingRequest, 0, {{"session_handle", fake.session}, {"shortcuts", QVariant::fromValue(fake.bindings)}});
            QTest::qWait(30);
            require(!portal.registered(), "late timeout response ignored");
        }
    }
    fake.reset(); fake.holdBind = true;
    {
        PortalShortcut portal; portal.start();
        wait([&] { return fake.binds == 1; }, "pending bind reached");
    }
    wait([&] { return fake.closed.contains(fake.pendingRequest) && fake.closed.contains(fake.session); }, "destruction cancels dialog and session");
}

void compatibility_and_restart(FakePortal& fake) {
    fake.reset(); fake.registryError = "org.freedesktop.DBus.Error.UnknownMethod"; fake.alternateRequest = true;
    PortalShortcut portal; portal.start();
    wait([&] { return portal.registered(); }, "old registry and alternate request paths supported");
    const auto staleSession = fake.session;
    QSignalSpy activated(&portal, &PortalShortcut::activated);
    require(fake.bus.unregisterService(service), "stop fake portal");
    wait([&] { return !portal.registered(); }, "portal disappearance clears registration");
    fake.reset(); require(fake.bus.registerService(service), "restart fake portal");
    wait([&] { return portal.registered(); }, "portal restart re-registers identity and shortcut");
    require(fake.calls.mid(0, 3) == QStringList{"Register", "CreateSession", "BindShortcuts"}, "registry repeated after restart");
    fake.key(staleSession, "toggle-quick", true);
    fake.key(fake.session, "toggle-quick", true);
    wait([&] { return activated.size() == 1; }, "stale session signal rejected after restart");
    fake.signal(fake.session, "org.freedesktop.portal.Session", "Closed", {QVariantMap{}});
    wait([&] { return !portal.registered(); }, "portal-initiated close handled");
}

void single_owner_and_takeover(FakePortal& fake) {
    fake.reset();
    int firstActions = 0, secondActions = 0;
    auto first = std::make_unique<GlobalHotkey>([&](const QString&) { ++firstActions; });
    auto second = std::make_unique<GlobalHotkey>([&](const QString&) { ++secondActions; });
    wait([&] { return first->registered() || second->registered(); }, "one GUI owns global shortcut");
    require(first->registered() != second->registered() && fake.creates == 1, "multiple GUIs create only one portal session");
    const bool firstOwner = first->registered();
    fake.key(fake.session, "toggle-quick", true);
    wait([&] { return firstActions + secondActions == 1; }, "shortcut routes to only the owner");
    if (firstOwner) first.reset(); else second.reset();
    wait([&] { return firstOwner ? second->registered() : first->registered(); }, "remaining GUI takes ownership after owner exits");
    require(fake.creates == 2, "takeover creates one fresh session");
    fake.key(fake.session, "toggle-quick", true);
    wait([&] { return firstActions == 1 && secondActions == 1; }, "shortcut routes to successor");
}

void cross_process_owner_and_takeover(const QString& program, FakePortal& fake) {
    fake.reset();
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QString readyPath = runtimeDir + QStringLiteral("/child-hotkey.ready");
    const QString stopPath = runtimeDir + QStringLiteral("/child-hotkey.run");
    QFile::remove(readyPath);
    {
        QFile stopFile(stopPath);
        require(stopFile.open(QIODevice::WriteOnly), "create child run marker");
    }
    QProcess child;
    child.start(program, {QStringLiteral("--hold-hotkey"), readyPath, stopPath});
    require(child.waitForStarted(4000), "child hotkey process started");
    wait([&] { return QFile::exists(readyPath); }, "child process acquired portal shortcut lock");
    require(fake.creates == 1, "child registered one portal session");

    GlobalHotkey parent([](const QString&) {});
    QTest::qWait(150);
    require(!parent.registered() && fake.creates == 1, "second GUI process respects lock without creating a duplicate portal session");

    require(QFile::remove(stopPath), "signal child hotkey process to exit");
    require(child.waitForFinished(4000) && child.exitCode() == 0, "child hotkey process exited cleanly");
    wait([&] { return parent.registered(); }, "second GUI process acquires shortcut ownership after first process exits");
    require(fake.creates == 2, "cross-process takeover creates one fresh session");
}

void test_trigger_description(FakePortal& fake) {
    fake.reset();
    PortalShortcut portal;
    QSignalSpy descSpy(&portal, &PortalShortcut::triggerDescriptionChanged);
    portal.start();
    wait([&] { return portal.registered(); }, "portal registered");
    require(portal.triggerDescription() == QStringLiteral("Ctrl+Backquote"),
            "trigger_description extracted from BindShortcuts response");
    require(descSpy.size() == 1, "triggerDescriptionChanged emitted once");
    PortalBindings newBindings{{QStringLiteral("toggle-quick"), {
        {QStringLiteral("description"), QStringLiteral("Show or hide Quick Terminal")},
        {QStringLiteral("preferred_trigger"), QStringLiteral("F12")},
        {QStringLiteral("trigger_description"), QStringLiteral("F12")}
    }}};
    fake.signal(desktop, shortcuts, "ShortcutsChanged",
        {QVariant::fromValue(QDBusObjectPath(fake.session)), QVariant::fromValue(newBindings)});
    wait([&] { return descSpy.size() == 2; }, "triggerDescriptionChanged on ShortcutsChanged");
    require(portal.triggerDescription() == QStringLiteral("F12"),
            "trigger_description updated on ShortcutsChanged");
}

void test_configure_shortcuts_v2(FakePortal& fake) {
    fake.reset();
    fake.portalVersion = 2;
    PortalShortcut portal;
    QSignalSpy canConfigureSpy(&portal, &PortalShortcut::canConfigureChanged);
    portal.start();
    wait([&] { return portal.canConfigure(); }, "canConfigure is true on v2");
    require(portal.canConfigure(), "canConfigure is true on v2");
    require(canConfigureSpy.size() >= 1, "canConfigureChanged emitted");
    require(portal.configureShortcuts(QStringLiteral("x11:1234")),
            "configureShortcuts returns true on v2");
    wait([&] { return fake.configureShortcutsCalled; }, "ConfigureShortcuts was called");
    require(fake.configuredParentWindow == QStringLiteral("x11:1234"),
            "parentWindow forwarded to ConfigureShortcuts");
}

void test_can_configure_v1(FakePortal& fake) {
    fake.reset();
    fake.portalVersion = 1;
    PortalShortcut portal;
    portal.start();
    wait([&] { return portal.registered(); }, "portal registered on v1");
    require(!portal.canConfigure(), "canConfigure is false on v1");
    require(!portal.configureShortcuts(), "configureShortcuts returns false on v1");
    require(!fake.configureShortcutsCalled, "ConfigureShortcuts not called on v1");
}

void test_global_hotkey_set_shortcut(FakePortal& fake) {
    fake.reset();
    GlobalHotkey hotkey([](const QString&) {});
    wait([&] { return hotkey.registered(); }, "hotkey registered");
    require(hotkey.isPortalBackend(), "using portal backend on wayland");
    require(hotkey.shortcut() == QStringLiteral("Ctrl+`"),
            "default shortcut is Ctrl+`");
    hotkey.setShortcut(QStringLiteral("F12"));
    require(hotkey.shortcut() == QStringLiteral("F12"), "setShortcut to F12");
    hotkey.setShortcut(QStringLiteral("Ctrl+Shift+A"));
    require(hotkey.shortcut() == QStringLiteral("Ctrl+Shift+A"),
            "setShortcut to Ctrl+Shift+A");
    hotkey.setShortcut(QStringLiteral("Ctrl+`"));
    require(hotkey.shortcut() == QStringLiteral("Ctrl+`"),
            "setShortcut back to Ctrl+`");
}

void test_parse_key_sequence() {
    Qt::Key key = Qt::Key_unknown;
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    require(GlobalHotkey::parseKeySequence(QStringLiteral("Ctrl+`"), &key, &mods) &&
                key == Qt::Key_QuoteLeft && mods == Qt::ControlModifier,
            "Ctrl+` should parse");
    require(GlobalHotkey::parseKeySequence(QStringLiteral("Ctrl+Shift+~"), &key, &mods) &&
                key == Qt::Key_AsciiTilde && mods.testFlag(Qt::ControlModifier),
            "Ctrl+Shift+~ should parse");
    require(GlobalHotkey::parseKeySequence(QStringLiteral("F1"), &key, &mods) &&
                key == Qt::Key_F1 && mods == Qt::NoModifier,
            "bare F1 should parse");
    require(!GlobalHotkey::parseKeySequence(QStringLiteral("A"), &key, &mods),
            "bare A must be rejected");
    require(!GlobalHotkey::parseKeySequence(QStringLiteral("Space"), &key, &mods),
            "bare Space must be rejected");
    require(!GlobalHotkey::parseKeySequence(QStringLiteral("Ctrl+K, Ctrl+C"), &key, &mods),
            "multi-chord shortcut must be rejected");
}

}

int main(int argc, char** argv) {
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
    if (args.size() == 4 && std::string(args.subspan(1, 1).front()) == "--hold-hotkey") {
        QGuiApplication app(argc, argv);
        qDBusRegisterMetaType<PortalBinding>(); qDBusRegisterMetaType<PortalBindings>();
        GlobalHotkey hotkey([](const QString&) {});
        if (!QTest::qWaitFor([&] { return hotkey.registered(); }, 4000)) return 2;
        const QString readyPath = QString::fromLocal8Bit(args.subspan(2, 1).front());
        const QString stopPath = QString::fromLocal8Bit(args.subspan(3, 1).front());
        QFile marker(readyPath);
        if (!marker.open(QIODevice::WriteOnly)) return 3;
        marker.write("ready\n"); marker.close();
        QTimer stopPoll;
        stopPoll.setInterval(25);
        QObject::connect(&stopPoll, &QTimer::timeout, &app, [&] {
            if (!QFile::exists(stopPath)) app.quit();
        });
        stopPoll.start();
        return app.exec();
    }
    QTemporaryDir runtime;
    if (!runtime.isValid()) return 1;
    qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
    qputenv("XDG_SESSION_TYPE", "wayland");
    QGuiApplication app(argc, argv);
    qDBusRegisterMetaType<PortalBinding>(); qDBusRegisterMetaType<PortalBindings>();
    try {
        FakePortal fake;
        require(fake.bus.isConnected(), "private session bus connected");
        require(fake.bus.registerService(service), "private portal service name");
        require(fake.bus.registerVirtualObject(desktop, &fake, QDBusConnection::SubPath), "fake portal registered");
        success_and_signal_filtering(fake);
        failures_and_cleanup(fake);
        compatibility_and_restart(fake);
        single_owner_and_takeover(fake);
        cross_process_owner_and_takeover(QCoreApplication::applicationFilePath(), fake);
        test_trigger_description(fake);
        test_configure_shortcuts_v2(fake);
        test_can_configure_v1(fake);
        test_global_hotkey_set_shortcut(fake);
        test_parse_key_sequence();
        fake.bus.unregisterObject(desktop, QDBusConnection::UnregisterTree);
        fake.bus.unregisterService(service);
        std::cout << "PASS: portal registration, races, cancellation, timeout, restart, signal filtering and cross-process GUI ownership takeover\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
