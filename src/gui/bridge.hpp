#pragma once
#include "shellstead/protocol.hpp"
#include <QObject>
#include <QVariantList>
#include <QVariantMap>
#include <QHash>
#include <QSet>
class QSystemTrayIcon;
#include <deque>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <thread>
#include <vector>
class QMenu;
class QTimer;

class Bridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap ui READ ui NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap geometry READ geometry NOTIFY stateChanged)
    Q_PROPERTY(QString windowName READ windowName NOTIFY stateChanged)
    Q_PROPERTY(QVariantList workspaces READ workspaces NOTIFY stateChanged)
    Q_PROPERTY(QVariantList externalPeers READ externalPeers NOTIFY stateChanged)
    Q_PROPERTY(QString runId READ runId NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap selectedSession READ selectedSession NOTIFY stateChanged)
    Q_PROPERTY(QVariantList dashboard READ dashboard NOTIFY stateChanged)
    Q_PROPERTY(QVariantList dialogs READ dialogs NOTIFY stateChanged)
    Q_PROPERTY(QString quickPane READ quickPane NOTIFY stateChanged)
    Q_PROPERTY(bool quickVisible READ quickVisible NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap quickPrefs READ quickPrefs NOTIFY stateChanged)
    Q_PROPERTY(QString quickStatus READ quickStatus NOTIFY stateChanged)
    Q_PROPERTY(bool animationsEnabled READ animationsEnabled NOTIFY animationsEnabledChanged)
    Q_PROPERTY(QString quickShortcutDisplay READ quickShortcutDisplay NOTIFY quickShortcutChanged)
    Q_PROPERTY(bool canConfigureGlobalShortcut READ canConfigureGlobalShortcut NOTIFY quickShortcutChanged)
    Q_PROPERTY(bool globalShortcutActive READ globalShortcutActive NOTIFY quickShortcutChanged)
    Q_PROPERTY(bool trayAvailable READ trayAvailable NOTIFY trayAvailableChanged)
    Q_PROPERTY(bool layerShellActive READ layerShellActive NOTIFY layerShellActiveChanged)
    Q_PROPERTY(bool isWindowsPlatform READ isWindowsPlatform CONSTANT)
    Q_PROPERTY(bool isMacPlatform READ isMacPlatform CONSTANT)
    Q_PROPERTY(bool connected READ connected NOTIFY connectionChanged)
    Q_PROPERTY(QString error READ error NOTIFY connectionChanged)
    Q_PROPERTY(bool webengineAvailable READ webengineAvailable CONSTANT)
    Q_PROPERTY(bool webengineVersionMismatch READ webengineVersionMismatch CONSTANT)
    Q_PROPERTY(bool webengineFailed READ webengineFailed CONSTANT)
    Q_PROPERTY(QString webengineStatus READ webengineStatus CONSTANT)
    Q_PROPERTY(QString webengineVersion READ webengineVersion CONSTANT)
    Q_PROPERTY(QString webOverlayUrl READ webOverlayUrl CONSTANT)
    Q_PROPERTY(bool supportsWindowPositioning READ supportsWindowPositioning CONSTANT)
public:
    Bridge(std::string endpoint, std::string token, std::string window,
           bool webengineEnabled = false, QString webOverlayUrl = {},
           QString webengineStatus = {}, QString webengineVersion = {},
           bool webengineVersionMismatch = false, bool webengineFailed = false,
           QString guiLayoutPath = {}, std::string readyFile = {}, std::string tokenFile = {},
           QObject* parent = nullptr);
    ~Bridge() override;
    Bridge(const Bridge&) = delete;
    Bridge& operator=(const Bridge&) = delete;
    Bridge(Bridge&&) = delete;
    Bridge& operator=(Bridge&&) = delete;
    QVariantMap ui() const { return ui_; }
    QVariantMap geometry() const { return geometry_; }
    QString windowName() const { return windowName_; }
    QVariantList workspaces() const { return workspaces_; }
    QVariantList externalPeers() const { return externalPeers_; }
    QString runId() const { return runId_; }
    QVariantMap selectedSession() const { return selected_; }
    QVariantList dashboard() const { return dashboard_; }
    QVariantList dialogs() const { return dialogs_; }
    QString quickPane() const { return quickPane_; }
    bool quickVisible() const { return quickVisible_; }
    QVariantMap quickPrefs() const { return quickPrefs_; }
    QString quickStatus() const { return quickStatus_; }
    bool animationsEnabled() const { return animationsEnabled_; }
    QString quickShortcutDisplay() const;
    bool canConfigureGlobalShortcut() const { return canConfigureGlobalShortcut_; }
    bool globalShortcutActive() const { return globalShortcutActive_; }
    bool trayAvailable() const { return trayAvailable_; }
    bool layerShellActive() const { return layerShellActive_; }
    bool isWindowsPlatform() const {
#ifdef Q_OS_WIN
        return true;
#else
        return false;
#endif
    }
    bool isMacPlatform() const {
#ifdef Q_OS_MACOS
        return true;
#else
        return false;
#endif
    }
    void setAnimationsEnabled(bool enabled);
    void setQuickShortcutDisplay(const QString& display);
    void setCanConfigureGlobalShortcut(bool canConfigure);
    void setGlobalShortcutActive(bool active);
    void setLayerShellActive(bool active);
    bool connected() const { return connected_; }
    bool supportsSemanticWheel() const noexcept { return semanticWheel_.load(); }
    void setSupportsSemanticWheelForTest(bool value) noexcept { semanticWheel_.store(value); }
    void setCommandCaptureForTest(bool enabled) noexcept { captureCommands_.store(enabled); }
    QVariantList capturedCommandsForTest() const;
    void clearCapturedCommandsForTest();
    QString error() const { return error_; }
    bool webengineAvailable() const { return webengineEnabled_; }
    bool webengineVersionMismatch() const { return webengineVersionMismatch_; }
    bool webengineFailed() const { return webengineFailed_; }
    QString webengineStatus() const { return webengineStatus_; }
    QString webengineVersion() const { return webengineVersion_; }
    QString webOverlayUrl() const { return webOverlayUrl_; }
    bool supportsWindowPositioning() const { return !platform_.starts_with("wayland"); }
    Q_INVOKABLE void command(const QString& name, const QVariantMap& args = {}, const QString& target = "active");
    Q_INVOKABLE void answer(const QString& id, const QString& choice, const QString& text, bool cancel = false);
    Q_INVOKABLE void toggleQuick();
    Q_INVOKABLE void updateQuickPrefs(const QVariantMap& patch);
    Q_INVOKABLE void promoteQuick(const QString& name = {}, const QString& workspace = {});
    Q_INVOKABLE void closeQuick();
    Q_INVOKABLE void requestWindowActivation();
    Q_INVOKABLE void requestConfigureGlobalShortcut();
    Q_INVOKABLE void positionQuickWindow(QObject* windowObj, int widthPercent, int heightPercent,
                                         const QString& align, bool followCursorScreen) const;
    Q_INVOKABLE void quit();
    Q_INVOKABLE void shutdownAndQuit();
    Q_INVOKABLE QString fileUrl(const QString& path) const;
    Q_INVOKABLE QVariantMap loadGuiLayout() const;
    Q_INVOKABLE void saveGuiLayout(const QVariantMap& state);
    Q_INVOKABLE static QString formatUnreadBadge(int count);
    Q_INVOKABLE static QString agentChipText(const QVariantMap& session, const QString& titleMode = QStringLiteral("smart"));
    Q_INVOKABLE static bool isSessionExited(const QVariantMap& session);
    Q_INVOKABLE static int sessionUnreadCount(const QVariantMap& session);
    void addSurface(const QString& id);
    void removeSurface(const QString& id);
    QVariantMap cachedFrame(const QString& id) const { return cache_.value(id).frame; }
    QVariantMap diagnostics() const;
signals:
    void stateChanged();
    void windowActivationRequested();
    void windowClosedRequested();
    void connectionChanged();
    void frameReceived(const QString& id, const QVariantMap& frame);
    void frameReset(const QString& id);
    void commandFinished(const QString& command, const QVariantMap& response);
    void animationsEnabledChanged();
    void quickShortcutChanged();
    void trayAvailableChanged();
    void layerShellActiveChanged();
    void configureGlobalShortcutRequested();
    void quickActivationTokenReceived(const QString& token);
private:
    void loop(std::stop_token);
    void commandLoop(std::stop_token);
    bool deliver(std::stop_token, std::function<void()>);
    void beginEpoch(std::uint64_t);
    void resetForNewRun();
    void apply(shellstead::Json, std::uint64_t, const std::map<std::string, std::uint64_t, std::less<>>&);
    void dropFrame(const QString&, bool resetSurface);
    void trimCache();
    void failure(const QString&);
    std::string endpoint_, token_, window_, clientId_, platform_, readyFile_, tokenFile_;
    std::uint64_t attachGeneration_ = 0;
    mutable std::mutex mutex_;
    std::condition_variable_any commandCv_;
    std::deque<shellstead::Json> commands_;
    struct Subscription { int references = 0; std::uint64_t generation = 0, revision = 0; bool owned = false; };
    std::map<std::string, Subscription, std::less<>> surfaces_;
    std::atomic<std::uint64_t> epoch_{0};
    std::atomic<int> pendingUpdates_{0};
    QVariantList workspaces_, externalPeers_, dashboard_, dialogs_;
    QVariantMap selected_, ui_, geometry_, quickPrefs_;
    QString windowName_, runId_;
    std::unique_ptr<QTimer> metadataCoalesceTimer_;
    std::chrono::steady_clock::time_point lastMetadataEmit_;
    int lastTotalUnread_ = 0;
    std::unique_ptr<QMenu> trayMenu_;
    std::unique_ptr<QSystemTrayIcon> tray_;
    std::unique_ptr<QTimer> trayRetryTimer_;
    int trayRetryCount_ = 0;
    static constexpr int trayMaxRetries_ = 30;
    QSet<QString> seenNotifications_;
    struct CachedFrame {
        QVariantMap frame;
        std::vector<qsizetype> rowSizes;
        qsizetype baseBytes = 0;
        qsizetype bytes = 0;
        std::uint64_t touched = 0;
    };
    QHash<QString, CachedFrame> cache_;
    QSet<QString> ownedPanes_;
    qsizetype cacheBytes_ = 0;
    std::uint64_t nextGeneration_ = 0, cacheClock_ = 0; // GUI thread only
    static constexpr qsizetype cacheEntryLimit_ = 32, cacheByteLimit_ = static_cast<qsizetype>(16) * 1024 * 1024;
    QString quickPane_, quickStatus_ = QStringLiteral("idle"), quickShortcutDisplay_;
    QString error_, webOverlayUrl_, webengineStatus_, webengineVersion_, guiLayoutPath_;
    bool webengineEnabled_ = false, webengineVersionMismatch_ = false, webengineFailed_ = false;
    bool quickVisible_ = false, shuttingDown_ = false;
    bool animationsEnabled_ = true, canConfigureGlobalShortcut_ = false, globalShortcutActive_ = false;
    bool trayAvailable_ = false, layerShellActive_ = false;
    std::atomic<bool> connected_{false};
    std::atomic<bool> semanticWheel_{false};
    std::atomic<bool> captureCommands_{false};
    // Test hook: captures commands before transient filtering/coalescing so unit
    // tests can inspect exactly what a widget would enqueue. Never affects the wire.
    QVariantList capturedCommands_; // guarded by mutex_
    std::uint64_t stateRevision_ = 0, activation_ = 0, lastQuickActivationSeq_ = 0;
    bool activationInitialized_ = false;
    std::jthread worker_;
    std::jthread commandWorker_;
};
