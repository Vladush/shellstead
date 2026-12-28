#pragma once
#include "bridge.hpp"
#include <QQuickRhiItem>
#include <QTimer>
#include <QPointer>
#include <QSet>

class TerminalItem : public QQuickRhiItem {
    Q_OBJECT
    Q_PROPERTY(int fontSize READ fontSize WRITE setFontSize NOTIFY fontSizeChanged)
    Q_PROPERTY(Bridge* bridge READ bridge WRITE setBridge NOTIFY bridgeChanged)
    Q_PROPERTY(QString paneId READ paneId WRITE setPaneId NOTIFY paneIdChanged)
    Q_PROPERTY(bool viewOnly READ viewOnly WRITE setViewOnly NOTIFY viewOnlyChanged)
public:
    struct AtlasStats {
        int count = 0;
        int capacity = 0;
        std::uint64_t evictions = 0;
        std::uint64_t fallbackHits = 0;
    };

    explicit TerminalItem(QQuickItem* parent = nullptr);
    [[nodiscard]] int fontSize() const { return fontSize_; }
    void setFontSize(int size);
    [[nodiscard]] Bridge* bridge() const { return lease_.bridge(); }
    void setBridge(Bridge*);
    [[nodiscard]] QString paneId() const { return lease_.paneId(); }
    void setPaneId(const QString&);
    [[nodiscard]] bool viewOnly() const { return viewOnly_; }
    void setViewOnly(bool value) {
        if (viewOnly_ == value) return;
        viewOnly_ = value;
        resetScrollRemainders();
        if (!viewOnly_) scheduleResize();
        emit viewOnlyChanged();
    }
    [[nodiscard]] QColor clearColor() const noexcept {
        return lightTheme_ ? QColor(0xF4, 0xF6, 0xF9) : QColor(0x10, 0x15, 0x1E);
    }
    [[nodiscard]] QVariantMap frame() const { return frame_; }
    [[nodiscard]] QSize cellSize() const { return cellSize_; }
    [[nodiscard]] bool cursorOn() const { return cursorOn_; }
    [[nodiscard]] QPair<qint64, qint64> selection() const {
        const qint64 cols = qBound(0, frame_.value("cols").toInt(), 32767);
        if (selectionStart_.x() < 0 || selectionStart_ == selectionEnd_) return {-1, -1};
        const qint64 first = static_cast<qint64>(selectionStart_.y()) * cols + selectionStart_.x();
        const qint64 last = static_cast<qint64>(selectionEnd_.y()) * cols + selectionEnd_.x();
        return first < last ? QPair<qint64, qint64>{first, last} : QPair<qint64, qint64>{last, first};
    }
    [[nodiscard]] AtlasStats atlasStats() const noexcept { return atlasStats_; }
    void setAtlasStats(AtlasStats stats) noexcept { atlasStats_ = stats; }
    Q_INVOKABLE void copy();
    Q_INVOKABLE void paste();
    Q_INVOKABLE void selectAllVisible();
    Q_INVOKABLE [[nodiscard]] QString visibleText() const;
signals:
    void fontSizeChanged();
    void bridgeChanged();
    void paneIdChanged();
    void viewOnlyChanged();
    void activated();
    void contextMenuRequested(qreal x, qreal y);
protected:
    QQuickRhiItemRenderer* createRenderer() override;
    void geometryChange(const QRectF&, const QRectF&) override;
    void keyPressEvent(QKeyEvent*) override;
    void keyReleaseEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    [[nodiscard]] QVariant inputMethodQuery(Qt::InputMethodQuery) const override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    virtual void scrollByRows(int rows);
    [[nodiscard]] virtual double devicePixelRatio() const;
private:
    void receive(const QString&, const QVariantMap&);
    void send(const QString&) const;
    void sendKey(QKeyEvent*, int action) const;
    void resetScrollRemainders() noexcept { scrollRemainderPx_ = 0; scrollRemainderAngle_ = 0; }
    QSet<int> pressed_;
    void scheduleResize();
    class SurfaceLease {
    public:
        SurfaceLease() = default;
        ~SurfaceLease() { reset(); }
        SurfaceLease(const SurfaceLease&) = delete;
        SurfaceLease& operator=(const SurfaceLease&) = delete;
        SurfaceLease(SurfaceLease&&) = delete;
        SurfaceLease& operator=(SurfaceLease&&) = delete;
        void bind(Bridge* bridge, QString paneId);
        void reset();
        [[nodiscard]] Bridge* bridge() const noexcept { return bridge_; }
        [[nodiscard]] const QString& paneId() const noexcept { return paneId_; }
    private:
        QPointer<Bridge> bridge_;
        QString paneId_;
    };
    QVariantMap frame_;
    QSize cellSize_{9, 19}, lastSize_;
    int fontSize_ = 14;
    int scrollRemainderPx_ = 0;
    int scrollRemainderAngle_ = 0;
    bool viewOnly_ = false, cursorOn_ = true, lightTheme_ = false, resizePending_ = false;
    QTimer resizeTimer_, blinkTimer_;
    QPoint selectionStart_{-1, -1}, selectionEnd_{-1, -1};
    AtlasStats atlasStats_;
    // Declare last so ~SurfaceLease() runs before frame_ and timers are destroyed.
    SurfaceLease lease_;
};
