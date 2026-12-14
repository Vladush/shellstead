#pragma once
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QTimer>
#include <QVariantMap>
#include <cstdint>
#include <memory>
#include <utility>

class QDBusPendingCallWatcher;

struct PortalBinding {
    QString id;
    QVariantMap options;
};
using PortalBindings = QList<PortalBinding>;
Q_DECLARE_METATYPE(PortalBinding)
Q_DECLARE_METATYPE(PortalBindings)
QDBusArgument& operator<<(QDBusArgument&, const PortalBinding&);
const QDBusArgument& operator>>(const QDBusArgument&, PortalBinding&);

// Each instance owns a dedicated bus connection: the host registry must run
// before any other portal call, including calls made by Qt's platform plugin.
class PortalShortcut final : public QObject {
    Q_OBJECT
public:
    explicit PortalShortcut(QObject* parent = nullptr, int timeoutMs = 120000,
                            QString preferredTrigger = QStringLiteral("CTRL+grave"));
    ~PortalShortcut() override;
    PortalShortcut(const PortalShortcut&) = delete;
    PortalShortcut& operator=(const PortalShortcut&) = delete;
    PortalShortcut(PortalShortcut&&) = delete;
    PortalShortcut& operator=(PortalShortcut&&) = delete;
    void start();
    [[nodiscard]] bool registered() const { return registered_; }
    [[nodiscard]] QString triggerDescription() const { return triggerDescription_; }
    [[nodiscard]] QString preferredTrigger() const { return preferredTrigger_; }
    [[nodiscard]] bool canConfigure() const { return canConfigure_; }
    bool configureShortcuts(const QString& parentWindow = {});
    void setPreferredTrigger(const QString& trigger);
signals:
    void activated(const QString& activationToken);
    void registrationChanged(bool registered);
    void unavailable(const QString& reason);
    void triggerDescriptionChanged(const QString& description);
    void canConfigureChanged(bool canConfigure);
private slots:
    void response(uint code, const QVariantMap& results, const QDBusMessage& message);
    void activation(const QDBusObjectPath&, const QString&, qulonglong, const QVariantMap&);
    void deactivation(const QDBusObjectPath&, const QString&, qulonglong, const QVariantMap&);
    void shortcutsChanged(const QDBusObjectPath&, const PortalBindings&);
    void sessionClosed(const QVariantMap&, const QDBusMessage&);
private:
    enum class Phase : std::uint8_t { Idle, Registering, Creating, Binding, Ready, Failed };
    void registerHost();
    void createSession();
    void request(const QString& method, QVariantList arguments, QVariantMap options);
    void disconnectRequest();
    void clear(bool closeRemote);
    void fail(const QString& reason);
    void setRegistered(bool value);
    void close(const QString& path, const QString& interface);
    struct BusConnectionGuard {
        QString name;
        explicit BusConnectionGuard(QString connectionName) noexcept : name(std::move(connectionName)) {}
        ~BusConnectionGuard() { QDBusConnection::disconnectFromBus(name); }
        BusConnectionGuard(const BusConnectionGuard&) = delete;
        BusConnectionGuard& operator=(const BusConnectionGuard&) = delete;
        BusConnectionGuard(BusConnectionGuard&&) = delete;
        BusConnectionGuard& operator=(BusConnectionGuard&&) = delete;
    };
    struct DeleteLater {
        void operator()(QObject* object) const noexcept {
            if (object) object->deleteLater();
        }
    };
    using UniqueWatcher = std::unique_ptr<QDBusPendingCallWatcher, DeleteLater>;

    QString connectionName_;
    BusConnectionGuard busGuard_;
    QDBusConnection bus_;
    QDBusServiceWatcher service_;
    QTimer timeout_;
    UniqueWatcher registerWatcher_;
    UniqueWatcher requestWatcher_;
    QString requestPath_, sessionPath_;
    Phase phase_ = Phase::Idle;
    quint64 generation_ = 0, requestSerial_ = 0;
    bool started_ = false, registered_ = false, pressed_ = false, serviceLost_ = false;
    QString preferredTrigger_;
    QString triggerDescription_;
    quint32 portalVersion_ = 1;
    bool canConfigure_ = false;

    void queryPortalVersion();
    void updateCanConfigure();
};
