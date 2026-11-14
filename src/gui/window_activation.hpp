#pragma once

#include <QWindow>

namespace shellstead {

inline void activate_window_preserving_state(QWindow* window) {
    if (window == nullptr) return;
    Qt::WindowStates states = window->windowStates();
    if (states.testFlag(Qt::WindowMinimized)) {
        states.setFlag(Qt::WindowMinimized, false);
        window->setWindowStates(states);
    }
    if (!window->isVisible()) {
        window->setVisible(true);
    }
    if (!window->isActive()) {
        window->raise();
        window->requestActivate();
    }
}

} // namespace shellstead
