#include "layer_shell.hpp"

#include <QGuiApplication>
#include <QLibrary>
#include <QMargins>
#include <QQuickWindow>
#include <QRect>
#include <QWindow>

namespace shellstead {

#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
namespace {

bool isWaylandPlatform() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland"),
                                                      Qt::CaseInsensitive);
}

bool isGnomeDesktop() {
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    return desktop.contains(QStringLiteral("GNOME"), Qt::CaseInsensitive);
}

} // namespace
#endif

bool layer_shell_available() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return false;
#else
    if (!isWaylandPlatform())
        return false;
    if (isGnomeDesktop())
        return false;
    return true;
#endif
}

bool configure_quick_layer_shell(QQuickWindow* window,
                                 [[maybe_unused]] const QuickLayerOptions& opts) {
    if (!window || !layer_shell_available())
        return false;

#if defined(SHELLSTEAD_HAVE_LAYERSHELL)
    // --- Compile-time path: link against LayerShellQt::Interface ---
    LayerShellQt::Window* layerShell = LayerShellQt::Window::get(window);

    layerShell->setLayer(LayerShellQt::Window::LayerTop);

    LayerShellQt::Window::Anchors anchors = LayerShellQt::Window::AnchorTop;
    if (opts.align == QStringLiteral("left"))
        anchors = static_cast<LayerShellQt::Window::Anchors>(
            anchors | LayerShellQt::Window::AnchorLeft);
    else if (opts.align == QStringLiteral("right"))
        anchors = static_cast<LayerShellQt::Window::Anchors>(
            anchors | LayerShellQt::Window::AnchorRight);
    layerShell->setAnchors(anchors);

    layerShell->setExclusionZone(-1);

    layerShell->setKeyboardInteractivity(
        LayerShellQt::Window::KeyboardInteractivityOnDemand);

    layerShell->setScope(QStringLiteral("shellstead-quick"));

    if (opts.explicitScreen) {
        layerShell->setScreenConfiguration(
            LayerShellQt::Window::ScreenFromQWindow);
        layerShell->setWindowScreen(opts.explicitScreen);
    } else if (opts.followCursorScreen) {
        layerShell->setScreenConfiguration(
            LayerShellQt::Window::ScreenFromCompositor);
    } else {
        layerShell->setScreenConfiguration(LayerShellQt::Window::ScreenFromQWindow);
    }

    layerShell->setWantsToBeOnActiveScreen(true);
    layerShell->setActivateOnShow(true);

    QMargins margins(0, 0, 0, 0);
    if (opts.align == QStringLiteral("center") && opts.widthPx > 0) {
        const QRect available = opts.explicitScreen
                                    ? opts.explicitScreen->availableGeometry()
                                    : QGuiApplication::primaryScreen()->availableGeometry();
        const int extra = available.width() - opts.widthPx;
        if (extra > 0)
            margins.setLeft(extra / 2);
    }
    layerShell->setMargins(margins);

#else
    // --- Runtime fallback ---
    // Attempt to load the LayerShellQtInterface library. If headers are not
    // available at compile time, we cannot safely resolve symbols without
    // reinterpret_cast/C-style casts (both disallowed by clang-tidy), so we
    // return false gracefully.
    QLibrary lib(QStringLiteral("LayerShellQtInterface"), 6);
    if (!lib.load())
        return false;
    return false;
#endif

    return true;
}

} // namespace shellstead
