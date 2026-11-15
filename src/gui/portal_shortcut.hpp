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
    explicit PortalShortcut(QObject* parent = nullptr, int timeoutMs = 120000);
    ~PortalShortcut() override;
    PortalShortcut(const PortalShortcut&) = delete;
    PortalShortcut& operator=(const PortalShortcut&) = delete;
    PortalShortcut(PortalShortcut&&) = delete;
    PortalShortcut& operator=(PortalShortcut&&) = delete;
    void start();
    [[nodiscard]] bool registered() const { return registered_; }
signals:
    void activated(const QString& activationToken);
    void registrationChanged(bool registered);
    void unavailable(const QString& reason);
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
    QString connectionName_;
    QDBusConnection bus_;
    QDBusServiceWatcher service_;
    QTimer timeout_;
    QString requestPath_, sessionPath_;
    Phase phase_ = Phase::Idle;
    quint64 generation_ = 0, requestSerial_ = 0;
    bool started_ = false, registered_ = false, pressed_ = false, serviceLost_ = false;
};
