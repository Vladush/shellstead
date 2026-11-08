#pragma once
#include "shellstead/protocol.hpp"
#include <QObject>
#include <QVariantList>
#include <QVariantMap>
#include <QHash>
#include <deque>
#include <thread>

class Bridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList workspaces READ workspaces NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap selectedSession READ selectedSession NOTIFY stateChanged)
    Q_PROPERTY(QVariantList dashboard READ dashboard NOTIFY stateChanged)
    Q_PROPERTY(QVariantList dialogs READ dialogs NOTIFY stateChanged)
    Q_PROPERTY(QString quickPane READ quickPane NOTIFY stateChanged)
    Q_PROPERTY(bool quickVisible READ quickVisible NOTIFY stateChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY connectionChanged)
    Q_PROPERTY(QString error READ error NOTIFY connectionChanged)
public:
    Bridge(std::string endpoint, std::string token, std::string window, QObject* parent = nullptr);
    ~Bridge() override;
    QVariantList workspaces() const { return workspaces_; }
    QVariantMap selectedSession() const { return selected_; }
    QVariantList dashboard() const { return dashboard_; }
    QVariantList dialogs() const { return dialogs_; }
    QString quickPane() const { return quickPane_; }
    bool quickVisible() const { return quickVisible_; }
    bool connected() const { return connected_; }
    QString error() const { return error_; }
    Q_INVOKABLE void command(const QString& name, const QVariantMap& args = {}, const QString& target = "active");
    Q_INVOKABLE void answer(const QString& id, const QString& choice, const QString& text, bool cancel = false);
    Q_INVOKABLE void toggleQuick();
    void addSurface(const QString& id);
    void removeSurface(const QString& id);
    QVariantMap cachedFrame(const QString& id) const { return cache_.value(id); }
signals:
    void stateChanged();
    void connectionChanged();
    void frameReceived(const QString& id, const QVariantMap& frame);
    void commandFinished(const QString& command, const QVariantMap& response);
private:
    void loop(std::stop_token);
    void apply(shellstead::Json);
    void failure(const QString&);
    std::string endpoint_, token_, window_;
    std::mutex mutex_;
    std::deque<shellstead::Json> commands_;
    std::map<std::string, int> surfaces_;
    std::jthread worker_;
    QVariantList workspaces_, dashboard_, dialogs_;
    QVariantMap selected_;
    QHash<QString, QVariantMap> cache_;
    QString quickPane_, error_;
    bool quickVisible_ = false, connected_ = false;
    std::uint64_t stateRevision_ = 0;
};
