#include "terminal_item.hpp"
#include "frame_runs.hpp"
#include <QClipboard>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QWheelEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QVector>
#include <algorithm>
#include <utility>

namespace {
constexpr std::uint32_t defaultFgColor = 0xE4E9F2U;
constexpr std::uint32_t defaultBgColor = 0x10151EU;

int ghosttyModsFromQt(Qt::KeyboardModifiers mods) noexcept {
    int bits = 0;
    if (mods & Qt::ShiftModifier) bits |= 1;
#ifdef Q_OS_MACOS
    // Qt calls Command "Control" and the physical Control key "Meta" on macOS.
    if (mods & Qt::MetaModifier) bits |= 2;
    if (mods & Qt::ControlModifier) bits |= 8;
#else
    if (mods & Qt::ControlModifier) bits |= 2;
    if (mods & Qt::MetaModifier) bits |= 8;
#endif
    if (mods & Qt::AltModifier) bits |= 4;
    return bits;
}

std::pair<std::uint32_t, std::uint32_t> frameDefaults(const QVariantMap& frame) {
    bool okFg = false;
    const std::uint32_t fg = frame.value(QStringLiteral("defaultFg")).toUInt(&okFg);
    bool okBg = false;
    const std::uint32_t bg = frame.value(QStringLiteral("defaultBg")).toUInt(&okBg);
    return {okFg ? fg : defaultFgColor, okBg ? bg : defaultBgColor};
}
} // namespace

TerminalItem::TerminalItem(QQuickItem* parent) : QQuickRhiItem(parent) {
    setFlag(ItemAcceptsInputMethod);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton | Qt::RightButton);
    setActiveFocusOnTab(true);
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont); font.setPixelSize(14);
    QFontMetrics metrics(font); cellSize_ = {qMax(1, metrics.horizontalAdvance('M')), qMax(1, metrics.height() + 2)};
    resizeTimer_.setSingleShot(true); resizeTimer_.setInterval(40);
    connect(&resizeTimer_, &QTimer::timeout, this, [this] {
        const auto* activeBridge = bridge();
        const auto& id = lease_.paneId();
        if (!activeBridge || id.isEmpty() || viewOnly_ || !isVisible() ||
            cellSize_.width() <= 0 || cellSize_.height() <= 0 ||
            width() < cellSize_.width() || height() < cellSize_.height()) return;
        const QSize size(qBound(1, static_cast<int>(width()) / cellSize_.width(), 512),
                         qBound(1, static_cast<int>(height()) / cellSize_.height(), 256));
        if (!activeBridge->connected()) {
            resizePending_ = true;
            return;
        }
        if (!resizePending_ && size == lastSize_) return;
        resizePending_ = false;
        lastSize_ = size; bridge()->command("shellstead.resize", {{"cols", size.width()}, {"rows", size.height()}}, id);
    });
    blinkTimer_.setInterval(530);
    connect(&blinkTimer_, &QTimer::timeout, this, [this] { cursorOn_ = !cursorOn_; if (frame_.value("cursor").toMap().value("blink").toBool()) update(); });
    blinkTimer_.start();
    connect(this, &QQuickItem::visibleChanged, this, &TerminalItem::scheduleResize);
}
void TerminalItem::SurfaceLease::bind(Bridge* bridge, QString paneId) {
    reset();
    bridge_ = bridge;
    paneId_ = std::move(paneId);
    if (bridge_) bridge_->addSurface(paneId_);
}
void TerminalItem::SurfaceLease::reset() {
    auto* previousBridge = bridge_.data();
    const auto previousPane = std::exchange(paneId_, {});
    bridge_.clear();
    if (previousBridge && !previousPane.isEmpty()) previousBridge->removeSurface(previousPane);
}
void TerminalItem::setFontSize(int size) {
    size = qBound(6, size, 72); if (fontSize_ == size) return; fontSize_ = size;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont); font.setPixelSize(size);
    QFontMetrics metrics(font); cellSize_ = {qMax(1, metrics.horizontalAdvance('M')), qMax(1, metrics.height() + 2)};
    resetScrollRemainders();
    scheduleResize(); emit fontSizeChanged(); update();
}
void TerminalItem::setBridge(Bridge* value) {
    if (bridge() == value) return;
    resetScrollRemainders();
    if (auto* previous = bridge()) disconnect(previous, nullptr, this, nullptr);
    const QString id = lease_.paneId();
    lease_.bind(value, id);
    frame_.clear(); lastSize_ = {}; resizePending_ = false;
    if (value) {
        lightTheme_ = value->ui().value(QStringLiteral("theme")).toString() == QStringLiteral("light");
        connect(value, &Bridge::frameReceived, this, &TerminalItem::receive);
        connect(value, &Bridge::connectionChanged, this, [this, value] {
            if (value->connected() && resizePending_) scheduleResize();
        });
        connect(value, &Bridge::stateChanged, this, [this, value] {
            const bool light = value->ui().value(QStringLiteral("theme")).toString() == QStringLiteral("light");
            if (light != lightTheme_) {
                lightTheme_ = light;
                update();
            }
        });
        connect(value, &Bridge::frameReset, this, [this](const QString& resetId) {
            if (resetId.isEmpty() || resetId != lease_.paneId()) return;
            resetScrollRemainders();
            frame_.clear(); lastSize_ = {}; resizePending_ = false; selectionStart_ = selectionEnd_ = {-1, -1}; update(); scheduleResize();
        });
        receive(id, value->cachedFrame(id));
    } else {
        lightTheme_ = false;
    }
    emit bridgeChanged(); scheduleResize();
}
void TerminalItem::setPaneId(const QString& value) {
    if (value == lease_.paneId()) return;
    resetScrollRemainders();
    Bridge* activeBridge = bridge();
    lease_.bind(activeBridge, value);
    frame_.clear(); lastSize_ = {};
    if (activeBridge) receive(value, activeBridge->cachedFrame(value));
    emit paneIdChanged(); update(); scheduleResize();
}
void TerminalItem::receive(const QString& id, const QVariantMap& delta) {
    if (id.isEmpty() || id != lease_.paneId() || delta.isEmpty()) return;
    if (frame_.value(QStringLiteral("revision")) == delta.value(QStringLiteral("revision"))) return;
    const int cols = qBound(0, delta.value(QStringLiteral("cols")).toInt(), 32767);
    const int count = qBound(0, delta.value(QStringLiteral("rows")).toInt(), 32767);
    if (static_cast<qint64>(cols) * count > 1'000'000LL) return;
    auto lines = frame_.value(QStringLiteral("lines")).toList();
    if (delta.value(QStringLiteral("full")).toBool() || lines.size() != count) {
        lines.clear();
        lines.reserve(count);
        for (int i = 0; i < count; ++i) {
            lines.append(QVariantMap{{QStringLiteral("y"), i}});
        }
    }
    for (const auto& entry : delta.value(QStringLiteral("lines")).toList()) {
        const int y = entry.toMap().value(QStringLiteral("y")).toInt();
        if (y >= 0 && y < lines.size()) {
            lines[y] = entry;
        }
    }
    const auto prevDefaultFg = frame_.value(QStringLiteral("defaultFg"));
    const auto prevDefaultBg = frame_.value(QStringLiteral("defaultBg"));
    frame_ = delta;
    frame_[QStringLiteral("lines")] = lines;
    if (!frame_.contains(QStringLiteral("defaultFg")) && prevDefaultFg.isValid()) {
        frame_[QStringLiteral("defaultFg")] = prevDefaultFg;
    }
    if (!frame_.contains(QStringLiteral("defaultBg")) && prevDefaultBg.isValid()) {
        frame_[QStringLiteral("defaultBg")] = prevDefaultBg;
    }
    update();
}
void TerminalItem::scheduleResize() { resizeTimer_.start(); }
void TerminalItem::geometryChange(const QRectF& now, const QRectF& old) { QQuickRhiItem::geometryChange(now, old); scheduleResize(); }
void TerminalItem::send(const QString& text) const {
    if (!viewOnly_ && bridge() && !lease_.paneId().isEmpty())
        bridge()->command("shellstead.input", {{"text", text}}, lease_.paneId());
}
void TerminalItem::keyPressEvent(QKeyEvent* event) {
    if (viewOnly_) { event->ignore(); return; }
    const auto mods = event->modifiers(); const int key = event->key();
#ifdef Q_OS_MACOS
    if ((mods & Qt::ControlModifier) && key == Qt::Key_C) { copy(); return; }
    if ((mods & Qt::ControlModifier) && key == Qt::Key_V) { paste(); return; }
#else
    if ((mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier) && key == Qt::Key_C) { copy(); return; }
    if ((mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier) && key == Qt::Key_V) { paste(); return; }
#endif
    pressed_.insert(key); sendKey(event, event->isAutoRepeat() ? 2 : 1); event->accept();
}
void TerminalItem::keyReleaseEvent(QKeyEvent* event) {
    if (event->isAutoRepeat() || !pressed_.remove(event->key())) return;
    sendKey(event, 0); event->accept();
}
void TerminalItem::sendKey(QKeyEvent* event, int action) const {
    if (viewOnly_ || !bridge() || lease_.paneId().isEmpty()) return;
    const auto mods = event->modifiers();
    const int bits = ghosttyModsFromQt(mods);
    const int code = event->key(); QString key;
    if ((code >= Qt::Key_A && code <= Qt::Key_Z) || (code >= Qt::Key_0 && code <= Qt::Key_9)) key = QChar(code);
    else if (code >= Qt::Key_F1 && code <= Qt::Key_F25) key = QString("F%1").arg(code - Qt::Key_F1 + 1);
    else {
        static const QHash<int,QString> keys = {
            {Qt::Key_Return,"Enter"},{Qt::Key_Enter,"Enter"},{Qt::Key_Backspace,"Backspace"},
            {Qt::Key_Tab,"Tab"},{Qt::Key_Backtab,"Tab"},{Qt::Key_Escape,"Escape"},
            {Qt::Key_Up,"Up"},{Qt::Key_Down,"Down"},{Qt::Key_Left,"Left"},{Qt::Key_Right,"Right"},
            {Qt::Key_Home,"Home"},{Qt::Key_End,"End"},{Qt::Key_Insert,"Insert"},{Qt::Key_Delete,"Delete"},
            {Qt::Key_PageUp,"PageUp"},{Qt::Key_PageDown,"PageDown"},{Qt::Key_Space,"Space"}};
        key = keys.value(code); if (key.isEmpty() && code >= 32 && code < 127) key = QChar(code);
    }
    auto text = event->text();
    if (!text.isEmpty() && (text.front().unicode() < 32 || text.front().unicode() == 127)) text.clear();
    uint unshifted = 0;
    if (code >= Qt::Key_A && code <= Qt::Key_Z) unshifted = code - Qt::Key_A + 'a';
    else if (code >= 32 && code < 127) unshifted = code;
    // AltGr produces text, rather than a Control+Alt shortcut.
    int consumed = mods & Qt::GroupSwitchModifier ? 6 : 0;
    bridge()->command("shellstead.key", {{"key",key},{"mods",bits},{"consumed",consumed},
        {"codepoint",unshifted},{"text",text},{"action",action}}, lease_.paneId());
}
void TerminalItem::inputMethodEvent(QInputMethodEvent* event) {
    if (!event->commitString().isEmpty()) send(event->commitString());
    event->accept();
}
QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImEnabled) return !viewOnly_;
    if (query == Qt::ImCursorRectangle) {
        auto cursor = frame_.value("cursor").toMap();
        return QRectF(cursor.value("x").toInt() * cellSize_.width(), cursor.value("y").toInt() * cellSize_.height(), cellSize_.width(), cellSize_.height());
    }
    return QQuickRhiItem::inputMethodQuery(query);
}
void TerminalItem::mousePressEvent(QMouseEvent* event) {
    if (!viewOnly_) { forceActiveFocus(); emit activated(); }
    if (event->button() == Qt::RightButton) {
        emit contextMenuRequested(event->position().x(), event->position().y());
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        if (bridge() && !viewOnly_) {
            const auto* clipboard = QGuiApplication::clipboard();
            QString text = clipboard->supportsSelection() ? clipboard->text(QClipboard::Selection) : QString{};
            if (text.isEmpty()) text = clipboard->text(QClipboard::Clipboard);
            if (!text.isEmpty()) bridge()->command("shellstead.paste", {{"text", text}}, lease_.paneId());
        }
        event->accept();
        return;
    }
    if (cellSize_.width() > 0 && cellSize_.height() > 0) {
        selectionStart_ = selectionEnd_ = {static_cast<int>(event->position().x()) / cellSize_.width(),
                                           static_cast<int>(event->position().y()) / cellSize_.height()};
        update();
    }
    event->accept();
}
void TerminalItem::mouseMoveEvent(QMouseEvent* event) {
    if ((event->buttons() & Qt::LeftButton) && cellSize_.width() > 0 && cellSize_.height() > 0) {
        selectionEnd_ = {static_cast<int>(event->position().x()) / cellSize_.width(),
                         static_cast<int>(event->position().y()) / cellSize_.height()};
        update();
    }
    event->accept();
}
void TerminalItem::mouseReleaseEvent(QMouseEvent* event) { event->accept(); }
void TerminalItem::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || cellSize_.width() < 1 || cellSize_.height() < 1) {
        event->accept();
        return;
    }
    const int cols = frame_.value(QStringLiteral("cols")).toInt();
    const auto lines = frame_.value(QStringLiteral("lines")).toList();
    const int y = static_cast<int>(event->position().y()) / cellSize_.height();
    if (cols < 1 || y < 0 || std::cmp_greater_equal(y, lines.size())) {
        event->accept();
        return;
    }
    QVector<QChar> chars(cols, QLatin1Char(' '));
    const auto [defaultFg, defaultBg] = frameDefaults(frame_);
    shellstead::gui::visitFrameRow(
        lines[y].toMap(), cols, defaultFg, defaultBg,
        [&](const shellstead::gui::RowTextCell& cell) {
            if (cell.asciiRun) {
                for (int i = 0; i < cell.span && std::cmp_less(i, cell.text.size()) && cell.col + i < cols; ++i) {
                    if (cell.col + i >= 0) chars[cell.col + i] = cell.text.at(i);
                }
                return;
            }
            if (cell.wide != 2 && cell.col >= 0 && cell.col < cols && !cell.text.isEmpty())
                chars[cell.col] = cell.text.at(0);
        },
        [&](int startCol, int count, const QString& cellText, std::uint32_t, std::uint32_t, int, int wide) {
            if (wide == 2 || cellText.isEmpty()) return;
            const QChar ch = cellText.at(0);
            for (int i = qMax(0, startCol); i < qMin(cols, startCol + count); ++i) chars[i] = ch;
        });
    const auto isWordChar = [](QChar ch) {
        return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-') ||
               ch == QLatin1Char('.') || ch == QLatin1Char('/');
    };
    const int x = qBound(0, static_cast<int>(event->position().x()) / cellSize_.width(), cols - 1);
    int startCol = x;
    int endCol = x;
    if (isWordChar(chars[x])) {
        while (startCol > 0 && isWordChar(chars[startCol - 1])) --startCol;
        while (endCol + 1 < cols && isWordChar(chars[endCol + 1])) ++endCol;
    }
    selectionStart_ = {startCol, y};
    selectionEnd_ = {endCol, y};
    update();
    event->accept();
}
void TerminalItem::wheelEvent(QWheelEvent* event) {
    if (viewOnly_) {
        event->ignore();
        return;
    }
    if (event->phase() == Qt::ScrollBegin) resetScrollRemainders();
    auto resetOnReversal = [](int& remainder, int delta) noexcept {
        if ((remainder > 0 && delta < 0) || (remainder < 0 && delta > 0)) remainder = 0;
    };
    int rows = 0;
    const QPoint pixelDelta = event->pixelDelta();
    // On X11, pixelDelta() is driver-specific and unreliable; prefer angleDelta().
    const bool usePixelDelta = !pixelDelta.isNull() && QGuiApplication::platformName() != QLatin1String("xcb");
    if (usePixelDelta) {
        scrollRemainderAngle_ = 0;
        const int pxY = pixelDelta.y();
        if (pxY != 0) {
            resetOnReversal(scrollRemainderPx_, pxY);
            scrollRemainderPx_ += pxY;
            const int step = qMax(1, cellSize_.height());
            const int whole = scrollRemainderPx_ / step;
            scrollRemainderPx_ -= whole * step;
            rows = -whole;
        }
    } else if (const int angleY = event->angleDelta().y(); angleY != 0) {
        scrollRemainderPx_ = 0;
        resetOnReversal(scrollRemainderAngle_, angleY);
        scrollRemainderAngle_ += angleY;
        constexpr int kAngleStep = 40;
        const int whole = scrollRemainderAngle_ / kAngleStep;
        scrollRemainderAngle_ -= whole * kAngleStep;
        rows = -whole;
    }
    if (event->phase() == Qt::ScrollEnd) resetScrollRemainders();
    if (rows != 0) {
        Bridge* activeBridge = bridge();
        if (activeBridge && activeBridge->supportsSemanticWheel() && !lease_.paneId().isEmpty()) {
            const double dpr = devicePixelRatio();
            const auto position = event->position();
            const double x = std::max(0.0, position.x() * dpr);
            const double y = std::max(0.0, position.y() * dpr);
            const double cellWidth = std::clamp(cellSize_.width() * dpr, 1.0, 512.0);
            const double cellHeight = std::clamp(cellSize_.height() * dpr, 1.0, 512.0);
            const int mods = ghosttyModsFromQt(event->modifiers());
            if (mods == 0 && (selectionStart_.x() >= 0 || selectionEnd_.x() >= 0)) {
                // Unmodified app-routed wheel clears local selection (Ghostty parity);
                // Shift+wheel and legacy scroll keep the user's selection.
                selectionStart_ = selectionEnd_ = {-1, -1};
                update();
            }
            int remaining = std::clamp(rows, -2048, 2048);
            while (remaining != 0) {
                const int chunk = std::clamp(remaining, -256, 256);
                activeBridge->command(QStringLiteral("shellstead.wheel"),
                    {{QStringLiteral("rows"), chunk}, {QStringLiteral("x"), x}, {QStringLiteral("y"), y},
                     {QStringLiteral("cellWidth"), cellWidth}, {QStringLiteral("cellHeight"), cellHeight},
                     {QStringLiteral("mods"), mods}},
                    lease_.paneId());
                remaining -= chunk;
            }
        } else {
            scrollByRows(rows);
        }
    }
    event->accept();
}

double TerminalItem::devicePixelRatio() const {
    const auto* quickWindow = window();
    return quickWindow ? quickWindow->devicePixelRatio() : 1.0;
}

void TerminalItem::scrollByRows(int rows) {
    if (bridge() && !lease_.paneId().isEmpty())
        bridge()->command("shellstead.scroll", {{"rows", rows}}, lease_.paneId());
}

QString TerminalItem::visibleText() const {
    const int cols = frame_.value(QStringLiteral("cols")).toInt();
    const auto lines = frame_.value(QStringLiteral("lines")).toList();
    if (cols < 1 || lines.isEmpty()) return {};
    const auto [defaultFg, defaultBg] = frameDefaults(frame_);
    QString out;
    out.reserve(lines.size() * 32);
    for (const auto& entry : lines) {
        shellstead::gui::visitFrameRow(
            entry.toMap(), cols, defaultFg, defaultBg,
            [&](const shellstead::gui::RowTextCell& cell) {
                if (cell.wide != 2) out += cell.text;
            },
            [&](int, int count, const QString& cellText, std::uint32_t, std::uint32_t, int, int wide) {
                if (wide == 2 || cellText.isEmpty()) return;
                out += cellText.repeated(count);
            });
        out += QLatin1Char('\n');
    }
    return out;
}

void TerminalItem::copy() {
    if (selectionStart_.x() < 0) return;
    const int cols = frame_.value(QStringLiteral("cols")).toInt();
    if (cols < 1) return;
    int first = selectionStart_.y() * cols + selectionStart_.x();
    int last = selectionEnd_.y() * cols + selectionEnd_.x();
    if (first > last) std::swap(first, last);
    const auto [defaultFg, defaultBg] = frameDefaults(frame_);
    QString text;
    const auto lines = frame_.value(QStringLiteral("lines")).toList();
    for (int y = qMax(0, first / cols); y < lines.size() && y <= last / cols; ++y) {
        const int rowFirst = (y == first / cols) ? (first % cols) : 0;
        const int rowLast = (y == last / cols) ? (last % cols) : (cols - 1);
        shellstead::gui::visitFrameRow(
            lines[y].toMap(), cols, defaultFg, defaultBg,
            [&](const shellstead::gui::RowTextCell& cell) {
                if (cell.asciiRun) {
                    const int lo = qMax(cell.col, rowFirst);
                    const int hi = qMin(cell.col + cell.span, rowLast + 1);
                    if (lo < hi) {
                        text += QStringView(cell.text).mid(
                            static_cast<qsizetype>(lo - cell.col),
                            static_cast<qsizetype>(hi - lo));
                    }
                    return;
                }
                if (cell.wide == 2 || cell.col < rowFirst || cell.col > rowLast) return;
                text += cell.text.isEmpty() ? QStringLiteral(" ") : cell.text;
            },
            [&](int x, int count, const QString& cellText, std::uint32_t, std::uint32_t, int, int wide) {
                if (wide == 2) return;
                const int lo = qMax(x, rowFirst);
                const int hi = qMin(x + count, rowLast + 1);
                if (lo >= hi) return;
                const QString fill = cellText.isEmpty() ? QStringLiteral(" ") : cellText;
                text += fill.repeated(hi - lo);
            });
        if (y < last / cols) text += QLatin1Char('\n');
    }
    QGuiApplication::clipboard()->setText(text);
}
void TerminalItem::paste() { if (bridge() && !viewOnly_) bridge()->command("shellstead.paste", {{"text", QGuiApplication::clipboard()->text()}}, lease_.paneId()); }
void TerminalItem::selectAllVisible() {
    const int cols = frame_.value(QStringLiteral("cols")).toInt();
    const int rows = frame_.value(QStringLiteral("rows")).toInt();
    if (cols < 1 || rows < 1) return;
    selectionStart_ = {0, 0};
    selectionEnd_ = {cols - 1, rows - 1};
    update();
}
