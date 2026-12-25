#pragma once
#include <QObject>
#include <QAbstractNativeEventFilter>
#include <QLockFile>
#include <QTimer>
#include <functional>
#include <memory>

class GlobalHotkey : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    GlobalHotkey(std::function<void(const QString&)> action, QObject* parent = nullptr);
    ~GlobalHotkey() override;
    GlobalHotkey(const GlobalHotkey&) = delete;
    GlobalHotkey& operator=(const GlobalHotkey&) = delete;
    GlobalHotkey(GlobalHotkey&&) = delete;
    GlobalHotkey& operator=(GlobalHotkey&&) = delete;
    bool nativeEventFilter(const QByteArray&, void*, qintptr*) override;
    [[nodiscard]] bool registered() const { return registered_; }
    [[nodiscard]] QString shortcut() const { return shortcut_; }
    [[nodiscard]] QString triggerDescription() const { return triggerDescription_; }
    [[nodiscard]] bool isPortalBackend() const { return isPortalBackend_; }
    [[nodiscard]] bool canConfigurePortal() const { return canConfigurePortal_; }
    [[nodiscard]] static bool parseKeySequence(const QString& sequence,
                                               Qt::Key* keyOut = nullptr,
                                               Qt::KeyboardModifiers* modOut = nullptr);
    void setShortcut(const QString& sequence);
    bool configurePortalShortcuts(const QString& parentWindow = {});
signals:
    void unavailable(const QString& reason);
    void registrationChanged(bool registered);
    void triggerDescriptionChanged(const QString& description);
    void canConfigurePortalChanged(bool canConfigure);
private:
    struct PlatformState;
    void tryRegister();
    void registerNative();
    void registerNativeX11();
    void registerNativeWin32();
    void registerNativeMacOS();
    void unregisterNative();
    void updatePortalTrigger();
    void onPortalTriggerDescription(const QString& desc);
    void onPortalCanConfigure(bool canConfigure);
    std::function<void(const QString&)> action_;
    std::unique_ptr<QLockFile> ownership_;
    QTimer ownershipTimer_;
    bool registered_ = false;
    std::unique_ptr<PlatformState> platform_;
    QString shortcut_ = QStringLiteral("Ctrl+`");
    QString triggerDescription_;
    bool isPortalBackend_ = false;
    bool canConfigurePortal_ = false;
};
