#include "hotkey.hpp"
#include "shellstead/raii.hpp"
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

struct GlobalHotkey::PlatformState {
#ifdef SHELLSTEAD_HAVE_PORTAL
    std::unique_ptr<PortalShortcut> portal;
#endif
#ifdef Q_OS_WIN
    GlobalHotkey* owner = nullptr;
    bool hotKeyRegistered = false;
    PlatformState() = default;
    ~PlatformState() {
        if (hotKeyRegistered) {
            UnregisterHotKey(nullptr, 0xA671);
            if (auto* app = QCoreApplication::instance()) app->removeNativeEventFilter(owner);
        }
    }
    PlatformState(const PlatformState&) = delete;
    PlatformState& operator=(const PlatformState&) = delete;
    PlatformState(PlatformState&&) = delete;
    PlatformState& operator=(PlatformState&&) = delete;
#elif defined(Q_OS_MACOS)
    shellstead::UniqueCHandle<EventHandlerRef, RemoveEventHandler> handler;
    shellstead::UniqueCHandle<EventHotKeyRef, UnregisterEventHotKey> hotKey;
#elif defined(SHELLSTEAD_HAVE_X11)
    shellstead::UniqueCHandle<Display*, XCloseDisplay> display;
    std::unique_ptr<QSocketNotifier> notifier;
#endif
};

GlobalHotkey::GlobalHotkey(std::function<void(const QString&)> action, QObject* parent)
    : QObject(parent), action_(std::move(action)), platform_(std::make_unique<PlatformState>()) {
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
        platform_->portal = std::make_unique<PortalShortcut>(this);
        auto* portal = platform_->portal.get();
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
    platform_->owner = this;
    platform_->hotKeyRegistered = registered_;
    if (registered_) {
        if (auto* app = QCoreApplication::instance()) app->installNativeEventFilter(this);
    }
#elif defined(Q_OS_MACOS)
    EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed};
    auto callback = +[](EventHandlerCallRef, EventRef, void* context) -> OSStatus { static_cast<GlobalHotkey*>(context)->action_({}); return noErr; };
    if (InstallApplicationEventHandler(callback, 1, &type, this, shellstead::out_ptr(platform_->handler)) == noErr) {
        EventHotKeyID id{static_cast<OSType>(0x73687374U), 1};
        registered_ = RegisterEventHotKey(50, controlKey, id, GetApplicationEventTarget(), 0, shellstead::out_ptr(platform_->hotKey)) == noErr;
    }
#elif defined(SHELLSTEAD_HAVE_X11)
    if (qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland") return;
    shellstead::UniqueCHandle<Display*, XCloseDisplay> display(XOpenDisplay(nullptr));
    if (!display) return;
    const auto key = XKeysymToKeycode(display.get(), XK_grave);
    if (!key) return;
    // A shortcut already owned by another app is a recoverable registration failure.
    static std::atomic<bool> grab_failed{false};
    static std::atomic<Display*> grab_display{nullptr};
    static std::atomic<XErrorHandler> prev_handler{nullptr};
    grab_failed.store(false, std::memory_order_relaxed);
    grab_display.store(display.get(), std::memory_order_release);
    const auto previous = XSetErrorHandler(+[](Display* dpy, XErrorEvent* ev) -> int {
        if (dpy == grab_display.load(std::memory_order_acquire)) {
            grab_failed.store(true, std::memory_order_relaxed);
            return 0;
        }
        if (const auto chained = prev_handler.load(std::memory_order_acquire)) {
            return chained(dpy, ev);
        }
        return 0;
    });
    prev_handler.store(previous, std::memory_order_release);
    for (auto mask : {0, LockMask, Mod2Mask, LockMask | Mod2Mask}) XGrabKey(display.get(), key, ControlMask | mask, DefaultRootWindow(display.get()), False, GrabModeAsync, GrabModeAsync);
    XSync(display.get(), False); XSetErrorHandler(previous);
    grab_display.store(nullptr, std::memory_order_release);
    prev_handler.store(nullptr, std::memory_order_release);
    if (grab_failed.load(std::memory_order_relaxed)) {
        XUngrabKey(display.get(), key, AnyModifier, DefaultRootWindow(display.get())); XFlush(display.get()); return;
    }
    platform_->display = std::move(display);
    registered_ = true;
    platform_->notifier = std::make_unique<QSocketNotifier>(ConnectionNumber(platform_->display.get()), QSocketNotifier::Read, this);
    auto* rawDisplay = platform_->display.get();
    connect(platform_->notifier.get(), &QSocketNotifier::activated, this, [this, rawDisplay] {
        while (XPending(rawDisplay)) { XEvent event{}; XNextEvent(rawDisplay, &event); if (event.type == KeyPress) action_({}); }
    });
#endif
}
GlobalHotkey::~GlobalHotkey() = default;
bool GlobalHotkey::nativeEventFilter([[maybe_unused]] const QByteArray& eventType,
                                     [[maybe_unused]] void* message,
                                     [[maybe_unused]] qintptr* result) {
#ifdef Q_OS_WIN
    if (eventType != "windows_generic_MSG" || !message) return false;
    auto msg = static_cast<MSG*>(message);
    if (msg->message == WM_HOTKEY && msg->wParam == 0xA671) { action_({}); if (result) *result = 0; return true; }
#endif
    return false;
}
