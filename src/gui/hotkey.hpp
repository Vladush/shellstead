#pragma once
#include <QObject>
#include <QAbstractNativeEventFilter>
#include <functional>

class GlobalHotkey : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    GlobalHotkey(std::function<void()> action, QObject* parent = nullptr);
    ~GlobalHotkey() override;
    GlobalHotkey(const GlobalHotkey&) = delete;
    GlobalHotkey& operator=(const GlobalHotkey&) = delete;
    GlobalHotkey(GlobalHotkey&&) = delete;
    GlobalHotkey& operator=(GlobalHotkey&&) = delete;
    bool nativeEventFilter(const QByteArray&, void*, qintptr*) override;
    bool registered() const { return registered_; }
private:
    std::function<void()> action_;
    bool registered_ = false;
    void* platform_ = nullptr;
    void* handler_ = nullptr;
};
