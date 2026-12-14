#pragma once

#include <QQuickWindow>
#include <QScreen>
#include <QString>

namespace shellstead {

struct QuickLayerOptions {
    int widthPx = 800;
    int heightPx = 440;
    QString align = QStringLiteral("center");
    bool followCursorScreen = true;
    QScreen* explicitScreen = nullptr;
};

// Returns true if LayerShellQt (zwlr-layer-shell-v1) can be used on this
// platform/session. On non-Unix platforms always returns false.
bool layer_shell_available();

// Attaches a zwlr-layer-shell-v1 surface to |window| for a Yakuake-style
// quick visor. Returns false gracefully (no crash) when LayerShellQt is
// unavailable, on non-Wayland platforms, on GNOME (no zwlr-layer-shell-v1),
// or when the wayland-shell-integration plugin is missing.
bool configure_quick_layer_shell(QQuickWindow* window, const QuickLayerOptions& opts);

} // namespace shellstead
