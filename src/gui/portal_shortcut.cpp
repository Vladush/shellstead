#include "portal_shortcut.hpp"
#include <QDBusError>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QUuid>
#include <algorithm>
#include <ranges>

namespace {
const QString service = QStringLiteral("org.freedesktop.portal.Desktop");
const QString desktop = QStringLiteral("/org/freedesktop/portal/desktop");
const QString shortcuts = QStringLiteral("org.freedesktop.portal.GlobalShortcuts");
const QString requestInterface = QStringLiteral("org.freedesktop.portal.Request");
const QString sessionInterface = QStringLiteral("org.freedesktop.portal.Session");
const QString shortcutId = QStringLiteral("toggle-quick");
QString token() { return QStringLiteral("shellstead_") + QUuid::createUuid().toString(QUuid::Id128); }
QString senderPath(const QDBusConnection& bus) { return bus.baseService().mid(1).replace('.', '_'); }
bool containsShortcut(const PortalBindings& bindings) {
    return std::ranges::contains(bindings, shortcutId, &PortalBinding::id);
}
}

QDBusArgument& operator<<(QDBusArgument& argument, const PortalBinding& binding) {
    argument.beginStructure(); argument << binding.id << binding.options; argument.endStructure(); return argument;
}
const QDBusArgument& operator>>(const QDBusArgument& argument, PortalBinding& binding) {
    argument.beginStructure(); argument >> binding.id >> binding.options; argument.endStructure(); return argument;
}

PortalShortcut::PortalShortcut(QObject* parent, int timeoutMs,
                                 QString preferredTrigger)
    : QObject(parent), connectionName_(token()),
      busGuard_(connectionName_),
      bus_(QDBusConnection::connectToBus(QDBusConnection::SessionBus, connectionName_)),
      service_(service, bus_, QDBusServiceWatcher::WatchForOwnerChange),
      preferredTrigger_(std::move(preferredTrigger)) {
    qDBusRegisterMetaType<PortalBinding>(); qDBusRegisterMetaType<PortalBindings>();
    timeout_.setSingleShot(true); timeout_.setInterval(timeoutMs);
    connect(&timeout_, &QTimer::timeout, this, [this] { fail(QStringLiteral("Global shortcut portal timed out")); });
    connect(&service_, &QDBusServiceWatcher::serviceOwnerChanged, this,
        [this](const QString&, const QString& oldOwner, const QString& newOwner) {
            if (!started_) return;
            // Initial service auto-start must not restart our in-flight call.
            if (!oldOwner.isEmpty()) {
                clear(false); serviceLost_ = true;
                emit unavailable(QStringLiteral("Global shortcut portal disconnected"));
            }
            if (serviceLost_ && !newOwner.isEmpty()) { serviceLost_ = false; registerHost(); }
        });
    bus_.connect(service, desktop, shortcuts, QStringLiteral("Activated"), this,
        SLOT(activation(QDBusObjectPath,QString,qulonglong,QVariantMap)));
    bus_.connect(service, desktop, shortcuts, QStringLiteral("Deactivated"), this,
        SLOT(deactivation(QDBusObjectPath,QString,qulonglong,QVariantMap)));
    bus_.connect(service, desktop, shortcuts, QStringLiteral("ShortcutsChanged"), this,
        SLOT(shortcutsChanged(QDBusObjectPath,PortalBindings)));
}
PortalShortcut::~PortalShortcut() {
    bus_.disconnect(service, desktop, shortcuts, QStringLiteral("Activated"), this,
        SLOT(activation(QDBusObjectPath,QString,qulonglong,QVariantMap)));
    bus_.disconnect(service, desktop, shortcuts, QStringLiteral("Deactivated"), this,
        SLOT(deactivation(QDBusObjectPath,QString,qulonglong,QVariantMap)));
    bus_.disconnect(service, desktop, shortcuts, QStringLiteral("ShortcutsChanged"), this,
        SLOT(shortcutsChanged(QDBusObjectPath,PortalBindings)));
    clear(true);
}
void PortalShortcut::start() {
    if (started_) return;
    started_ = true;
    if (!bus_.isConnected()) { fail(QStringLiteral("Session bus unavailable")); return; }
    queryPortalVersion();
    registerHost();
}

void PortalShortcut::queryPortalVersion() {
    QDBusMessage message = QDBusMessage::createMethodCall(
        service, desktop, QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("Get"));
    message.setArguments({QStringLiteral("org.freedesktop.portal.GlobalShortcuts"),
                          QStringLiteral("version")});
    // Synchronous call with a short timeout: version discovery is a one-time
    // startup operation and blocking briefly is acceptable.
    QDBusMessage response = bus_.call(message, QDBus::BlockWithGui, 1000);
    if (response.type() == QDBusMessage::ReplyMessage) {
        const QVariantList args = response.arguments();
        if (!args.isEmpty())
            portalVersion_ = args.at(0).toUInt();
    } else {
        portalVersion_ = 1;
    }
    updateCanConfigure();
}

void PortalShortcut::updateCanConfigure() {
    const bool canConfigure = (portalVersion_ >= 2 && phase_ == Phase::Ready &&
                               !sessionPath_.isEmpty());
    if (canConfigure != canConfigure_) {
        canConfigure_ = canConfigure;
        emit canConfigureChanged(canConfigure);
    }
}
void PortalShortcut::registerHost() {
    phase_ = Phase::Registering;
    const auto generation = ++generation_;
    // Sandboxed applications are identified by the portal itself.
    if (QFile::exists(QStringLiteral("/.flatpak-info")) || qEnvironmentVariableIsSet("SNAP")) {
        createSession(); return;
    }
    auto message = QDBusMessage::createMethodCall(service, desktop,
        QStringLiteral("org.freedesktop.host.portal.Registry"), QStringLiteral("Register"));
    message.setArguments({QStringLiteral("io.github.vladush.Shellstead"), QVariantMap{}});
    registerWatcher_ = UniqueWatcher(
        std::make_unique<QDBusPendingCallWatcher>(bus_.asyncCall(message), this).release());
    auto* watcher = registerWatcher_.get();
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation] {
        const QDBusPendingReply<> reply = *watcher;
        if (watcher == registerWatcher_.get()) registerWatcher_.reset();
        if (generation != generation_) return;
        // Older portals predate Registry. Other errors must not be masked.
        if (reply.isError() && reply.error().type() != QDBusError::UnknownMethod
            && reply.error().type() != QDBusError::UnknownInterface) {
            fail(reply.error().message()); return;
        }
        createSession();
    });
    timeout_.start();
}
void PortalShortcut::createSession() {
    phase_ = Phase::Creating;
    const auto sessionToken = token();
    sessionPath_ = desktop + QStringLiteral("/session/") + senderPath(bus_) + '/' + sessionToken;
    bus_.connect(service, sessionPath_, sessionInterface, QStringLiteral("Closed"), this,
        SLOT(sessionClosed(QVariantMap,QDBusMessage)));
    request(QStringLiteral("CreateSession"), {}, {{QStringLiteral("session_handle_token"), sessionToken}});
}
void PortalShortcut::request(const QString& method, QVariantList arguments, QVariantMap options) {
    const auto requestToken = token();
    requestPath_ = desktop + QStringLiteral("/request/") + senderPath(bus_) + '/' + requestToken;
    const auto serial = ++requestSerial_;
    const auto generation = generation_;
    options.insert(QStringLiteral("handle_token"), requestToken);
    // Subscribe before sending: a portal may emit Response before the method reply.
    if (!bus_.connect(service, requestPath_, requestInterface, QStringLiteral("Response"), this,
        SLOT(response(uint,QVariantMap,QDBusMessage)))) {
        fail(QStringLiteral("Could not subscribe to the shortcut portal")); return;
    }
    arguments.append(options);
    auto message = QDBusMessage::createMethodCall(service, desktop, shortcuts, method);
    message.setArguments(arguments);
    requestWatcher_ = UniqueWatcher(
        std::make_unique<QDBusPendingCallWatcher>(bus_.asyncCall(message), this).release());
    auto* watcher = requestWatcher_.get();
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, serial, generation] {
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (watcher == requestWatcher_.get()) requestWatcher_.reset();
        if (generation != generation_ || serial != requestSerial_ || requestPath_.isEmpty()) return;
        if (reply.isError()) { fail(reply.error().message()); return; }
        if (reply.value().path() != requestPath_) {
            disconnectRequest(); requestPath_ = reply.value().path();
            if (!bus_.connect(service, requestPath_, requestInterface, QStringLiteral("Response"), this,
                SLOT(response(uint,QVariantMap,QDBusMessage)))) fail(QStringLiteral("Could not subscribe to portal response"));
        }
    });
    timeout_.start();
}
void PortalShortcut::response(uint code, const QVariantMap& results, const QDBusMessage& message) {
    if (message.path() != requestPath_) return;
    disconnectRequest(); timeout_.stop();
    if (code != 0) {
        fail(code == 1 ? QStringLiteral("Global shortcut request cancelled") : QStringLiteral("Global shortcut request denied")); return;
    }
    if (phase_ == Phase::Creating) {
        // Session handles have used this token-derived path since the portal's
        // first GlobalShortcuts version. Accept string or object-path replies.
        const auto handleValue = results.value(QStringLiteral("session_handle"));
        const QString sessionHandle = handleValue.userType() == qMetaTypeId<QDBusObjectPath>()
            ? handleValue.value<QDBusObjectPath>().path()
            : handleValue.toString();
        if (sessionHandle != sessionPath_) {
            fail(QStringLiteral("Invalid shortcut portal session handle")); return;
        }
        phase_ = Phase::Binding;
        const PortalBindings bindings{{shortcutId, {{QStringLiteral("description"), QStringLiteral("Show or hide Quick Terminal")},
            {QStringLiteral("preferred_trigger"), preferredTrigger_}}}};
        request(QStringLiteral("BindShortcuts"), {QVariant::fromValue(QDBusObjectPath(sessionPath_)),
            QVariant::fromValue(bindings), QString{}}, {});
    } else if (phase_ == Phase::Binding) {
        const auto shortcuts = qdbus_cast<PortalBindings>(results.value(QStringLiteral("shortcuts")));
        if (!containsShortcut(shortcuts)) {
            fail(QStringLiteral("Quick Terminal shortcut was not bound")); return;
        }
        // Extract trigger_description from the bound shortcut's options.
        for (const auto& binding : shortcuts) {
            if (binding.id == shortcutId) {
                const QString desc = binding.options.value(QStringLiteral("trigger_description")).toString();
                if (!desc.isEmpty() && desc != triggerDescription_) {
                    triggerDescription_ = desc;
                    emit triggerDescriptionChanged(triggerDescription_);
                }
                break;
            }
        }
        phase_ = Phase::Ready; setRegistered(true);
        updateCanConfigure();
    }
}
void PortalShortcut::activation(const QDBusObjectPath& session, const QString& id, qulonglong, const QVariantMap& options) {
    if (!registered_ || pressed_ || session.path() != sessionPath_ || id != shortcutId) return;
    pressed_ = true; emit activated(options.value(QStringLiteral("activation_token")).toString());
}
void PortalShortcut::deactivation(const QDBusObjectPath& session, const QString& id, qulonglong, const QVariantMap&) {
    if (session.path() == sessionPath_ && id == shortcutId) pressed_ = false;
}
void PortalShortcut::shortcutsChanged(const QDBusObjectPath& session, const PortalBindings& bindings) {
    if (phase_ != Phase::Ready || session.path() != sessionPath_) return;
    pressed_ = false;
    const bool nowRegistered = containsShortcut(bindings);
    if (nowRegistered != registered_) {
        setRegistered(nowRegistered);
    }
    // Re-extract trigger_description on rebind (DE settings may have changed it).
    for (const auto& binding : bindings) {
        if (binding.id == shortcutId) {
            const QString desc = binding.options.value(QStringLiteral("trigger_description")).toString();
            if (!desc.isEmpty() && desc != triggerDescription_) {
                triggerDescription_ = desc;
                emit triggerDescriptionChanged(triggerDescription_);
            }
            break;
        }
    }
    updateCanConfigure();
}
void PortalShortcut::sessionClosed(const QVariantMap&, const QDBusMessage& message) {
    if (message.path() != sessionPath_) return;
    clear(false); phase_ = Phase::Failed; emit unavailable(QStringLiteral("Global shortcut session closed"));
}

bool PortalShortcut::configureShortcuts(const QString& parentWindow) {
    if (!canConfigure_) return false;
    QVariantMap options;
    // parent_window is for parenting the configuration dialog; empty means no parent.
    auto message = QDBusMessage::createMethodCall(service, desktop,
        QStringLiteral("org.freedesktop.portal.GlobalShortcuts"),
        QStringLiteral("ConfigureShortcuts"));
    message.setArguments({QVariant::fromValue(QDBusObjectPath(sessionPath_)),
                          QVariant::fromValue(parentWindow),
                          QVariant::fromValue(options)});
    // ConfigureShortcuts (v2) is fire-and-forget: no request handle out-arg.
    bus_.asyncCall(message);
    updateCanConfigure();
    return true;
}

void PortalShortcut::setPreferredTrigger(const QString& trigger) {
    if (trigger == preferredTrigger_) return;
    preferredTrigger_ = trigger;
}
void PortalShortcut::setRegistered(bool value) {
    if (registered_ == value) return;
    registered_ = value; emit registrationChanged(value);
}
void PortalShortcut::close(const QString& path, const QString& interface) {
    if (!path.isEmpty()) bus_.asyncCall(QDBusMessage::createMethodCall(service, path, interface, QStringLiteral("Close")));
}
void PortalShortcut::disconnectRequest() {
    if (requestPath_.isEmpty()) return;
    bus_.disconnect(service, requestPath_, requestInterface, QStringLiteral("Response"), this,
        SLOT(response(uint,QVariantMap,QDBusMessage)));
    requestPath_.clear();
}
void PortalShortcut::clear(bool closeRemote) {
    ++generation_; ++requestSerial_; timeout_.stop();
    if (closeRemote) { close(requestPath_, requestInterface); close(sessionPath_, sessionInterface); }
    disconnectRequest();
    if (!sessionPath_.isEmpty()) bus_.disconnect(service, sessionPath_, sessionInterface, QStringLiteral("Closed"), this,
        SLOT(sessionClosed(QVariantMap,QDBusMessage)));
    sessionPath_.clear(); pressed_ = false; phase_ = Phase::Idle; setRegistered(false);
    canConfigure_ = false; emit canConfigureChanged(false);
}
void PortalShortcut::fail(const QString& reason) {
    clear(true); phase_ = Phase::Failed; emit unavailable(reason);
}
