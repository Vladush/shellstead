#include "hotkey.hpp"
#include <QCoreApplication>
#include <QSocketNotifier>
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <Carbon/Carbon.h>
#elif defined(SHELLSTEAD_HAVE_X11)
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif

GlobalHotkey::GlobalHotkey(std::function<void()> action, QObject* parent) : QObject(parent), action_(std::move(action)) {
#ifdef Q_OS_WIN
    registered_ = RegisterHotKey(nullptr, 0xA671, MOD_CONTROL | MOD_NOREPEAT, VK_OEM_3);
    if (registered_) QCoreApplication::instance()->installNativeEventFilter(this);
#elif defined(Q_OS_MACOS)
    EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed}; EventHandlerRef handler = nullptr;
    auto callback = +[](EventHandlerCallRef, EventRef, void* context) -> OSStatus { static_cast<GlobalHotkey*>(context)->action_(); return noErr; };
    if (InstallApplicationEventHandler(callback, 1, &type, this, &handler) == noErr) {
        handler_ = handler; EventHotKeyRef key = nullptr; EventHotKeyID id{'agtx', 1};
        registered_ = RegisterEventHotKey(50, controlKey, id, GetApplicationEventTarget(), 0, &key) == noErr;
        platform_ = key;
    }
#elif defined(SHELLSTEAD_HAVE_X11)
    if (qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland") return;
    auto display = XOpenDisplay(nullptr); if (!display) return; platform_ = display;
    const auto key = XKeysymToKeycode(display, XK_grave);
    if (!key) return;
    // A shortcut already owned by another app is a recoverable registration failure.
    static bool grab_failed = false; grab_failed = false;
    const auto previous = XSetErrorHandler(+[](Display*, XErrorEvent*) { grab_failed = true; return 0; });
    for (auto mask : {0, LockMask, Mod2Mask, LockMask | Mod2Mask}) XGrabKey(display, key, ControlMask | mask, DefaultRootWindow(display), False, GrabModeAsync, GrabModeAsync);
    XSync(display, False); XSetErrorHandler(previous);
    if (grab_failed) { XUngrabKey(display, key, AnyModifier, DefaultRootWindow(display)); XFlush(display); return; }
    registered_ = true;
    auto notifier = new QSocketNotifier(ConnectionNumber(display), QSocketNotifier::Read, this); // NOLINT(cppcoreguidelines-owning-memory)
    connect(notifier, &QSocketNotifier::activated, this, [this, display] {
        while (XPending(display)) { XEvent event{}; XNextEvent(display, &event); if (event.type == KeyPress) action_(); }
    });
#endif
}
GlobalHotkey::~GlobalHotkey() {
#ifdef Q_OS_WIN
    if (registered_) { UnregisterHotKey(nullptr, 0xA671); QCoreApplication::instance()->removeNativeEventFilter(this); }
#elif defined(Q_OS_MACOS)
    if (platform_) UnregisterEventHotKey(static_cast<EventHotKeyRef>(platform_));
    if (handler_) RemoveEventHandler(static_cast<EventHandlerRef>(handler_));
#elif defined(SHELLSTEAD_HAVE_X11)
    for (auto notifier : findChildren<QSocketNotifier*>()) notifier->setEnabled(false);
    if (platform_) XCloseDisplay(static_cast<Display*>(platform_));
#endif
}
bool GlobalHotkey::nativeEventFilter(const QByteArray&, void* message, qintptr* result) {
#ifdef Q_OS_WIN
    auto msg = static_cast<MSG*>(message);
    if (msg->message == WM_HOTKEY && msg->wParam == 0xA671) { action_(); if (result) *result = 0; return true; }
#else
    (void)message; (void)result;
#endif
    return false;
}
