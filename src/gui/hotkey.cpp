#include "hotkey.hpp"
#include <QCoreApplication>
#include <QSocketNotifier>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QDir>
#include <atomic>
#ifdef SHELLSTEAD_HAVE_PORTAL
#include "portal_shortcut.hpp"
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <Carbon/Carbon.h>
#elif defined(SHELLSTEAD_HAVE_X11)
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif

GlobalHotkey::GlobalHotkey(std::function<void(const QString&)> action, QObject* parent) : QObject(parent), action_(std::move(action)) {
    // The first GUI owns the shortcut and routes Quick to its logical window.
    // Other GUIs take over after it exits; denial never opens a prompt per window.
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (!directory.isEmpty() && QDir().mkpath(directory)) {
        ownership_ = std::make_unique<QLockFile>(directory + QStringLiteral("/shellstead-global-shortcut.lock"));
        ownership_->setStaleLockTime(0); // Live owners remain valid regardless of age.
    }
    ownershipTimer_.setInterval(1000);
    connect(&ownershipTimer_, &QTimer::timeout, this, &GlobalHotkey::tryRegister);
    ownershipTimer_.start();
    QTimer::singleShot(0, this, &GlobalHotkey::tryRegister);
}
void GlobalHotkey::tryRegister() {
    if (!ownership_) {
        ownershipTimer_.stop(); emit unavailable(QStringLiteral("Shortcut ownership directory unavailable")); return;
    }
    if (!ownership_->tryLock(0)) {
        if (ownership_->error() != QLockFile::LockFailedError) {
            ownershipTimer_.stop(); emit unavailable(QStringLiteral("Could not acquire shortcut ownership"));
        }
        return;
    }
    ownershipTimer_.stop();
#ifdef SHELLSTEAD_HAVE_PORTAL
    if (QGuiApplication::platformName().startsWith(QStringLiteral("wayland")) || qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland") {
        auto* portal = new PortalShortcut(this); // NOLINT(cppcoreguidelines-owning-memory)
        connect(portal, &PortalShortcut::registrationChanged, this, [this](bool registered) { registered_ = registered; });
        connect(portal, &PortalShortcut::unavailable, this, &GlobalHotkey::unavailable);
        connect(portal, &PortalShortcut::activated, this, [this](const QString& token) { action_(token); });
        portal->start(); return;
    }
#endif
    registerNative();
    if (!registered_) {
        ownership_->unlock();
        emit unavailable(QStringLiteral("Native global shortcut unavailable or already in use"));
    }
}
void GlobalHotkey::registerNative() {
#ifdef Q_OS_WIN
    registered_ = RegisterHotKey(nullptr, 0xA671, MOD_CONTROL | MOD_NOREPEAT, VK_OEM_3);
    if (registered_) {
        if (auto* app = QCoreApplication::instance()) app->installNativeEventFilter(this);
    }
#elif defined(Q_OS_MACOS)
    EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed}; EventHandlerRef handler = nullptr;
    auto callback = +[](EventHandlerCallRef, EventRef, void* context) -> OSStatus { static_cast<GlobalHotkey*>(context)->action_({}); return noErr; };
    if (InstallApplicationEventHandler(callback, 1, &type, this, &handler) == noErr) {
        handler_ = handler; EventHotKeyRef key = nullptr; EventHotKeyID id{static_cast<OSType>(0x73687374U), 1};
        registered_ = RegisterEventHotKey(50, controlKey, id, GetApplicationEventTarget(), 0, &key) == noErr;
        platform_ = key;
    }
#elif defined(SHELLSTEAD_HAVE_X11)
    if (qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland") return;
    auto display = XOpenDisplay(nullptr); if (!display) return;
    const auto key = XKeysymToKeycode(display, XK_grave);
    if (!key) { XCloseDisplay(display); return; }
    // A shortcut already owned by another app is a recoverable registration failure.
    static std::atomic<bool> grab_failed{false}; grab_failed.store(false, std::memory_order_relaxed);
    const auto previous = XSetErrorHandler(+[](Display*, XErrorEvent*) { grab_failed.store(true, std::memory_order_relaxed); return 0; });
    for (auto mask : {0, LockMask, Mod2Mask, LockMask | Mod2Mask}) XGrabKey(display, key, ControlMask | mask, DefaultRootWindow(display), False, GrabModeAsync, GrabModeAsync);
    XSync(display, False); XSetErrorHandler(previous);
    if (grab_failed.load(std::memory_order_relaxed)) {
        XUngrabKey(display, key, AnyModifier, DefaultRootWindow(display)); XFlush(display); XCloseDisplay(display); return;
    }
    platform_ = display;
    registered_ = true;
    auto notifier = new QSocketNotifier(ConnectionNumber(display), QSocketNotifier::Read, this); // NOLINT(cppcoreguidelines-owning-memory)
    connect(notifier, &QSocketNotifier::activated, this, [this, display] {
        while (XPending(display)) { XEvent event{}; XNextEvent(display, &event); if (event.type == KeyPress) action_({}); }
    });
#endif
}
GlobalHotkey::~GlobalHotkey() {
    // Retire the portal connection before releasing the ownership lock.
#ifdef SHELLSTEAD_HAVE_PORTAL
    for (auto* portal : findChildren<PortalShortcut*>()) delete portal; // NOLINT(cppcoreguidelines-owning-memory)
#endif
#ifdef Q_OS_WIN
    if (registered_) {
        UnregisterHotKey(nullptr, 0xA671);
        if (auto* app = QCoreApplication::instance()) app->removeNativeEventFilter(this);
    }
#elif defined(Q_OS_MACOS)
    if (platform_) UnregisterEventHotKey(static_cast<EventHotKeyRef>(platform_));
    if (handler_) RemoveEventHandler(static_cast<EventHandlerRef>(handler_));
#elif defined(SHELLSTEAD_HAVE_X11)
    for (auto notifier : findChildren<QSocketNotifier*>()) notifier->setEnabled(false);
    if (platform_) XCloseDisplay(static_cast<Display*>(platform_));
#endif
}
bool GlobalHotkey::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) {
#ifdef Q_OS_WIN
    if (eventType != "windows_generic_MSG" || !message) return false;
    auto msg = static_cast<MSG*>(message);
    if (msg->message == WM_HOTKEY && msg->wParam == 0xA671) { action_({}); if (result) *result = 0; return true; }
#else
    (void)eventType; (void)message; (void)result;
#endif
    return false;
}
