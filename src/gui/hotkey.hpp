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
signals:
    void unavailable(const QString& reason);
private:
    struct PlatformState;
    void tryRegister();
    void registerNative();
    std::function<void(const QString&)> action_;
    std::unique_ptr<QLockFile> ownership_;
    QTimer ownershipTimer_;
    bool registered_ = false;
    std::unique_ptr<PlatformState> platform_;
};
