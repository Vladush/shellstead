#include "terminal_item.hpp"
#include "frame_runs.hpp"
#include <QClipboard>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QFontDatabase>
#include <QFontMetrics>

TerminalItem::TerminalItem(QQuickItem* parent) : QQuickRhiItem(parent) {
    setFlag(ItemAcceptsInputMethod); setAcceptedMouseButtons(Qt::LeftButton); setActiveFocusOnTab(true);
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont); font.setPixelSize(14);
    QFontMetrics metrics(font); cellSize_ = {metrics.horizontalAdvance('M'), metrics.height() + 2};
    resizeTimer_.setSingleShot(true); resizeTimer_.setInterval(40);
    connect(&resizeTimer_, &QTimer::timeout, this, [this] {
        if (!bridge_ || paneId_.isEmpty() || viewOnly_ || !isVisible() ||
            width() < cellSize_.width() || height() < cellSize_.height()) return;
        QSize size(qBound(1, int(width()) / cellSize_.width(), 512), qBound(1, int(height()) / cellSize_.height(), 256));
        if (size == lastSize_) return;
        lastSize_ = size; bridge_->command("shellstead.resize", {{"cols", size.width()}, {"rows", size.height()}}, paneId_);
    });
    blinkTimer_.setInterval(530);
    connect(&blinkTimer_, &QTimer::timeout, this, [this] { cursorOn_ = !cursorOn_; if (frame_.value("cursor").toMap().value("blink").toBool()) update(); });
    blinkTimer_.start();
    connect(this, &QQuickItem::visibleChanged, this, &TerminalItem::scheduleResize);
}
TerminalItem::~TerminalItem() { if (bridge_) bridge_->removeSurface(paneId_); }
void TerminalItem::setFontSize(int size) {
    size = qBound(6, size, 72); if (fontSize_ == size) return; fontSize_ = size;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont); font.setPixelSize(size);
    QFontMetrics metrics(font); cellSize_ = {metrics.horizontalAdvance('M'), metrics.height() + 2};
    scheduleResize(); emit fontSizeChanged(); update();
}
void TerminalItem::setBridge(Bridge* value) {
    if (bridge_ == value) return;
    if (bridge_) { bridge_->removeSurface(paneId_); disconnect(bridge_, nullptr, this, nullptr); }
    bridge_ = value; frame_.clear(); lastSize_ = {};
    if (bridge_) {
        bridge_->addSurface(paneId_); connect(bridge_, &Bridge::frameReceived, this, &TerminalItem::receive);
        connect(bridge_, &Bridge::frameReset, this, [this](const QString& id) {
            if (id != paneId_) return;
            frame_.clear(); lastSize_ = {}; selectionStart_ = selectionEnd_ = {-1, -1}; update(); scheduleResize();
        });
        receive(paneId_, bridge_->cachedFrame(paneId_));
    }
    emit bridgeChanged(); scheduleResize();
}
void TerminalItem::setPaneId(const QString& value) {
    if (value == paneId_) return;
    if (bridge_) bridge_->removeSurface(paneId_);
    paneId_ = value; frame_.clear(); lastSize_ = {};
    if (bridge_) { bridge_->addSurface(paneId_); receive(paneId_, bridge_->cachedFrame(paneId_)); }
    emit paneIdChanged(); update(); scheduleResize();
}
void TerminalItem::receive(const QString& id, const QVariantMap& delta) {
    if (id != paneId_ || delta.isEmpty()) return;
    if (frame_.value(QStringLiteral("revision")) == delta.value(QStringLiteral("revision"))) return;
    auto lines = frame_.value(QStringLiteral("lines")).toList();
    const int count = delta.value(QStringLiteral("rows")).toInt();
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
void TerminalItem::send(const QString& text) {
    if (!viewOnly_ && bridge_ && !paneId_.isEmpty()) bridge_->command("shellstead.input", {{"text", text}}, paneId_);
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
void TerminalItem::sendKey(QKeyEvent* event, int action) {
    if (viewOnly_ || !bridge_ || paneId_.isEmpty()) return;
    auto mods = event->modifiers(); int bits = 0;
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
    bridge_->command("shellstead.key", {{"key",key},{"mods",bits},{"consumed",consumed},
        {"codepoint",unshifted},{"text",text},{"action",action}}, paneId_);
}
void TerminalItem::inputMethodEvent(QInputMethodEvent* event) { send(event->commitString()); event->accept(); }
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
    selectionStart_ = selectionEnd_ = {int(event->position().x()) / cellSize_.width(), int(event->position().y()) / cellSize_.height()};
    update(); event->accept();
}
void TerminalItem::mouseMoveEvent(QMouseEvent* event) { selectionEnd_ = {int(event->position().x()) / cellSize_.width(), int(event->position().y()) / cellSize_.height()}; update(); event->accept(); }
void TerminalItem::mouseReleaseEvent(QMouseEvent* event) { event->accept(); }
void TerminalItem::wheelEvent(QWheelEvent* event) {
    if (bridge_ && !viewOnly_) bridge_->command("shellstead.scroll", {{"rows", -event->angleDelta().y() / 40}}, paneId_);
    event->accept();
}
namespace {
constexpr std::uint32_t defaultFgColor = 0xE4E9F2U;
constexpr std::uint32_t defaultBgColor = 0x10151EU;

std::pair<std::uint32_t, std::uint32_t> frameDefaults(const QVariantMap& frame) {
    bool okFg = false;
    const std::uint32_t fg = frame.value(QStringLiteral("defaultFg")).toUInt(&okFg);
    bool okBg = false;
    const std::uint32_t bg = frame.value(QStringLiteral("defaultBg")).toUInt(&okBg);
    return {okFg ? fg : defaultFgColor, okBg ? bg : defaultBgColor};
}
} // namespace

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
                for (int i = 0; i < count; ++i) out += cellText;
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
                for (int i = lo; i < hi; ++i) text += fill;
            });
        if (y < last / cols) text += QLatin1Char('\n');
    }
    QGuiApplication::clipboard()->setText(text);
}
void TerminalItem::paste() { if (bridge_ && !viewOnly_) bridge_->command("shellstead.paste", {{"text", QGuiApplication::clipboard()->text()}}, paneId_); }
