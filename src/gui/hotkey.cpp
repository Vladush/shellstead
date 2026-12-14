#include "hotkey.hpp"
#include "shellstead/raii.hpp"
#include <QCoreApplication>
#include <QKeySequence>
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
        connect(portal, &PortalShortcut::triggerDescriptionChanged, this, &GlobalHotkey::onPortalTriggerDescription);
        connect(portal, &PortalShortcut::canConfigureChanged, this, &GlobalHotkey::onPortalCanConfigure);
        connect(portal, &PortalShortcut::activated, this, [this](const QString& token) { action_(token); });
        isPortalBackend_ = true;
        portal->start(); return;
    }
#endif
    registerNative();
    isPortalBackend_ = false;
    if (!registered_) {
        ownership_->unlock();
        emit unavailable(QStringLiteral("Native global shortcut unavailable or already in use"));
    }
}
void GlobalHotkey::registerNative() {
#if defined(Q_OS_WIN)
    registerNativeWin32();
#elif defined(Q_OS_MACOS)
    registerNativeMacOS();
#elif defined(SHELLSTEAD_HAVE_X11)
    registerNativeX11();
#else
    registered_ = false;
#endif
    if (!registered_) {
        ownership_->unlock();
        emit unavailable(QStringLiteral("Native global shortcut unavailable or already in use"));
    }
}

// Helper: parse a QKeySequence string into a Qt::Key and modifier flags.
static void parseKeySequence(const QString& sequence, int* keyOut,
                             Qt::KeyboardModifier* modOut) {
    QKeySequence seq(sequence);
    if (seq.isEmpty()) {
        if (keyOut) *keyOut = 0;
        if (modOut) *modOut = Qt::NoModifier;
        return;
    }
    const int encoded = seq[0];
    if (keyOut) *keyOut = encoded & 0xFFFF;
    if (modOut)
        *modOut = static_cast<Qt::KeyboardModifier>(encoded & 0xFF000000);
}

void GlobalHotkey::unregisterNative() {
#if defined(Q_OS_WIN)
    if (platform_->hotKeyRegistered) {
        UnregisterHotKey(nullptr, 0xA671);
        platform_->hotKeyRegistered = false;
        if (auto* app = QCoreApplication::instance()) app->removeNativeEventFilter(this);
    }
#elif defined(Q_OS_MACOS)
    // platform_->hotKey and handler are RAII-managed; re-registration
    // replaces them. old handles are cleaned up when PlatformState is destroyed.
    registered_ = false;
#elif defined(SHELLSTEAD_HAVE_X11)
    if (platform_->display) {
        int key = 0;
        Qt::KeyboardModifier mods = Qt::NoModifier;
        parseKeySequence(shortcut_, &key, &mods);
        // Best-effort ungrab: map Qt::Key back to X11 keysym for the grave key.
        KeySym keysym = 0;
        switch (static_cast<Qt::Key>(key)) {
            case Qt::Key_QuoteLeft: keysym = XK_grave; break;
            default: keysym = XStringToKeysym(QKeySequence(shortcut_).toString().toLatin1().constData()); break;
        }
        if (keysym) {
            const auto kc = XKeysymToKeycode(platform_->display.get(), keysym);
            if (kc) XUngrabKey(platform_->display.get(), kc, AnyModifier,
                               DefaultRootWindow(platform_->display.get()));
        }
        platform_->notifier.reset();
        platform_->display.reset();
    }
#endif
    registered_ = false;
}

#if defined(Q_OS_WIN)
void GlobalHotkey::registerNativeWin32() {
    int key = 0;
    Qt::KeyboardModifier mods = Qt::NoModifier;
    parseKeySequence(shortcut_, &key, &mods);
    UINT vk = VK_OEM_3;
    switch (static_cast<Qt::Key>(key)) {
        case Qt::Key_QuoteLeft: vk = VK_OEM_3; break;
        case Qt::Key_F1: vk = VK_F1; break;
        case Qt::Key_F2: vk = VK_F2; break;
        case Qt::Key_F3: vk = VK_F3; break;
        case Qt::Key_F4: vk = VK_F4; break;
        case Qt::Key_F5: vk = VK_F5; break;
        case Qt::Key_F6: vk = VK_F6; break;
        case Qt::Key_F7: vk = VK_F7; break;
        case Qt::Key_F8: vk = VK_F8; break;
        case Qt::Key_F9: vk = VK_F9; break;
        case Qt::Key_F10: vk = VK_F10; break;
        case Qt::Key_F11: vk = VK_F11; break;
        case Qt::Key_F12: vk = VK_F12; break;
        case Qt::Key_Space: vk = VK_SPACE; break;
        case Qt::Key_Tab: vk = VK_TAB; break;
        default:
            if (key >= static_cast<int>(Qt::Key_A) && key <= static_cast<int>(Qt::Key_Z))
                vk = 'A' + (key - static_cast<int>(Qt::Key_A));
            else if (key >= static_cast<int>(Qt::Key_0) && key <= static_cast<int>(Qt::Key_9))
                vk = '0' + (key - static_cast<int>(Qt::Key_0));
            break;
    }
    UINT modifiers = 0;
    if (mods & Qt::ControlModifier) modifiers |= MOD_CONTROL;
    if (mods & Qt::AltModifier) modifiers |= MOD_ALT;
    if (mods & Qt::ShiftModifier) modifiers |= MOD_SHIFT;
    if (mods & Qt::MetaModifier) modifiers |= MOD_WIN;
    modifiers |= MOD_NOREPEAT;
    registered_ = RegisterHotKey(nullptr, 0xA671, modifiers, vk);
    platform_->owner = this;
    platform_->hotKeyRegistered = registered_;
    if (registered_) {
        if (auto* app = QCoreApplication::instance()) app->installNativeEventFilter(this);
    }
}
#elif defined(Q_OS_MACOS)
void GlobalHotkey::registerNativeMacOS() {
    int key = 0;
    Qt::KeyboardModifier mods = Qt::NoModifier;
    parseKeySequence(shortcut_, &key, &mods);
    UInt32 keyCode = 50;
    switch (static_cast<Qt::Key>(key)) {
        case Qt::Key_QuoteLeft: keyCode = 50; break;
        case Qt::Key_F1: keyCode = 122; break;
        case Qt::Key_F2: keyCode = 120; break;
        case Qt::Key_F3: keyCode = 99; break;
        case Qt::Key_F4: keyCode = 118; break;
        case Qt::Key_F5: keyCode = 96; break;
        case Qt::Key_F6: keyCode = 97; break;
        case Qt::Key_F7: keyCode = 98; break;
        case Qt::Key_F8: keyCode = 100; break;
        case Qt::Key_F9: keyCode = 101; break;
        case Qt::Key_F10: keyCode = 109; break;
        case Qt::Key_F11: keyCode = 103; break;
        case Qt::Key_F12: keyCode = 111; break;
        case Qt::Key_Space: keyCode = 49; break;
        case Qt::Key_Tab: keyCode = 48; break;
        default: keyCode = 50; break;
    }
    EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed};
    auto callback = +[](EventHandlerCallRef, EventRef, void* context) -> OSStatus {
        static_cast<GlobalHotkey*>(context)->action_({}); return noErr;
    };
    if (InstallApplicationEventHandler(callback, 1, &type, this, shellstead::out_ptr(platform_->handler)) == noErr) {
        EventHotKeyID id{static_cast<OSType>(0x73687374U), 1};
        UInt32 macMods = 0;
        if (mods & Qt::ControlModifier) macMods |= controlKey;
        if (mods & Qt::AltModifier) macMods |= optionKey;
        if (mods & Qt::ShiftModifier) macMods |= shiftKey;
        if (mods & Qt::MetaModifier) macMods |= cmdKey;
        registered_ = RegisterEventHotKey(keyCode, macMods, id, GetApplicationEventTarget(), 0,
                                          shellstead::out_ptr(platform_->hotKey)) == noErr;
    }
}
#elif defined(SHELLSTEAD_HAVE_X11)
void GlobalHotkey::registerNativeX11() {
    if (qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland") return;
    shellstead::UniqueCHandle<Display*, XCloseDisplay> display(XOpenDisplay(nullptr));
    if (!display) return;
    int key = 0;
    Qt::KeyboardModifier mods = Qt::NoModifier;
    parseKeySequence(shortcut_, &key, &mods);
    KeySym keysym = 0;
    switch (static_cast<Qt::Key>(key)) {
        case Qt::Key_QuoteLeft: keysym = XK_grave; break;
        case Qt::Key_F1: keysym = XK_F1; break;
        case Qt::Key_F2: keysym = XK_F2; break;
        case Qt::Key_F3: keysym = XK_F3; break;
        case Qt::Key_F4: keysym = XK_F4; break;
        case Qt::Key_F5: keysym = XK_F5; break;
        case Qt::Key_F6: keysym = XK_F6; break;
        case Qt::Key_F7: keysym = XK_F7; break;
        case Qt::Key_F8: keysym = XK_F8; break;
        case Qt::Key_F9: keysym = XK_F9; break;
        case Qt::Key_F10: keysym = XK_F10; break;
        case Qt::Key_F11: keysym = XK_F11; break;
        case Qt::Key_F12: keysym = XK_F12; break;
        case Qt::Key_Space: keysym = XK_space; break;
        case Qt::Key_Tab: keysym = XK_Tab; break;
        default:
            keysym = XStringToKeysym(QKeySequence(shortcut_).toString().toLatin1().constData());
            break;
    }
    if (!keysym) return;
    const auto keycode = XKeysymToKeycode(display.get(), keysym);
    if (!keycode) return;
    static std::atomic<bool> grab_failed{false};
    static std::atomic<Display*> grab_display{nullptr};
    static std::atomic<XErrorHandler> prev_handler{nullptr};
    grab_failed.store(false, std::memory_order_relaxed);
    grab_display.store(display.get(), std::memory_order_release);
    unsigned int baseMod = 0;
    if (mods & Qt::ControlModifier) baseMod |= ControlMask;
    if (mods & Qt::AltModifier) baseMod |= Mod1Mask;
    if (mods & Qt::ShiftModifier) baseMod |= ShiftMask;
    if (mods & Qt::MetaModifier) baseMod |= Mod4Mask;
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
    for (auto mask : {0, LockMask, Mod2Mask, LockMask | Mod2Mask})
        XGrabKey(display.get(), keycode, baseMod | mask, DefaultRootWindow(display.get()),
                 False, GrabModeAsync, GrabModeAsync);
    XSync(display.get(), False); XSetErrorHandler(previous);
    grab_display.store(nullptr, std::memory_order_release);
    prev_handler.store(nullptr, std::memory_order_release);
    if (grab_failed.load(std::memory_order_relaxed)) {
        XUngrabKey(display.get(), keycode, AnyModifier, DefaultRootWindow(display.get()));
        XFlush(display.get());
        return;
    }
    platform_->display = std::move(display);
    registered_ = true;
    platform_->notifier = std::make_unique<QSocketNotifier>(
        ConnectionNumber(platform_->display.get()), QSocketNotifier::Read, this);
    auto* rawDisplay = platform_->display.get();
    connect(platform_->notifier.get(), &QSocketNotifier::activated, this,
            [this, rawDisplay] {
                while (XPending(rawDisplay)) {
                    XEvent event{};
                    XNextEvent(rawDisplay, &event);
                    if (event.type == KeyPress) action_({});
                }
            });
}
#endif

void GlobalHotkey::setShortcut(const QString& sequence) {
    const QString normalized = sequence.isEmpty() ? QStringLiteral("Ctrl+`") : sequence;
    if (normalized == shortcut_) return;

    // Unregister the prior native hotkey while keeping QLockFile ownership.
    unregisterNative();

    shortcut_ = normalized;

    if (!isPortalBackend_) {
        registerNative();
    }
#ifdef SHELLSTEAD_HAVE_PORTAL
    else if (platform_->portal) {
        // Wayland portal: update stored preferredTrigger for future sessions,
        // without tearing down the active session.
        platform_->portal->setPreferredTrigger(shortcut_);
        updatePortalTrigger();
    }
#endif

    emit triggerDescriptionChanged(triggerDescription_);
}

void GlobalHotkey::updatePortalTrigger() {
#ifdef SHELLSTEAD_HAVE_PORTAL
    if (platform_->portal)
        platform_->portal->setPreferredTrigger(shortcut_);
#endif
}

void GlobalHotkey::onPortalTriggerDescription(const QString& desc) {
    if (desc != triggerDescription_) {
        triggerDescription_ = desc;
        emit triggerDescriptionChanged(triggerDescription_);
    }
}

void GlobalHotkey::onPortalCanConfigure(bool canConfigure) {
    if (canConfigure != canConfigurePortal_) {
        canConfigurePortal_ = canConfigure;
        emit canConfigurePortalChanged(canConfigure);
    }
}

bool GlobalHotkey::configurePortalShortcuts(const QString& parentWindow) {
#ifdef SHELLSTEAD_HAVE_PORTAL
    if (!isPortalBackend_ || !platform_->portal) return false;
    return platform_->portal->configureShortcuts(parentWindow);
#else
    Q_UNUSED(parentWindow);
    return false;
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
