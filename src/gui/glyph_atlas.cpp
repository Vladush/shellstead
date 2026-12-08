#include "glyph_atlas.hpp"
#include <QColor>
#include <QFontMetricsF>
#include <QPainter>
#include <QPointF>
#include <QtGlobal>
#include <algorithm>
#include <ranges>

namespace {
constexpr qsizetype maxIncrementalDirtyRects = 64;
constexpr qsizetype maxGraphemeUtf16Length = 32;

QString boundedGlyphText(const QString& text) {
    if (text.size() <= maxGraphemeUtf16Length) return text;
    return QString(QChar(0xfffd));
}
}

QString GlyphAtlas::makeKey(const QString& text, int flags) {
    const QString bounded = boundedGlyphText(text);
    return QString::number(flags & 3) + ':' + bounded;
}

void GlyphAtlas::reset(int atlasSize, QSize tileSize, const QFont& font) {
    atlasSize_ = qMax(16, atlasSize);
    const int half = qMax(4, atlasSize_ / 2);
    tile_ = QSize(qBound(4, tileSize.width(), half), qBound(4, tileSize.height(), half));
    perRow_ = qMax(1, atlasSize_ / tile_.width());
    const int perCol = qMax(1, atlasSize_ / tile_.height());
    maxSlots_ = qMax(2, perRow_ * perCol);
    capacity_ = maxSlots_ - 1; // Slot 0 is reserved for the solid-fill pixel at (0, 0).
    font_ = font;

    image_ = QImage(atlasSize_, atlasSize_, QImage::Format_RGBA8888);
    image_.fill(Qt::transparent);
    for (int py = 0; py < 2; ++py) {
        for (int px = 0; px < 2; ++px) {
            image_.setPixelColor(px, py, Qt::white);
        }
    }

    entries_.clear();
    lru_.clear();
    dirtyRects_.clear();
    nextSlot_ = 1;
    evictions_ = 0;
    fallbackHits_ = 0;

    const QString replacementText(QChar(0xfffd));
    const QString key = makeKey(replacementText, 0);
    const int slot = nextSlot_++;
    replacementRect_ = slotRect(slot);
    rasterizeInto(replacementRect_, replacementText, 0, false);
    lru_.push_front(key);
    entries_.insert(key, Entry{replacementRect_, slot, 0, true, lru_.begin()});
    fullDirty_ = true;
}

bool GlyphAtlas::contains(const QString& text, int flags) const {
    return entries_.contains(makeKey(text, flags));
}

void GlyphAtlas::touch(const QString& text, int flags, std::uint64_t frame) {
    auto it = entries_.find(makeKey(text, flags));
    if (it == entries_.end()) return;
    if (it->lastUsedFrame < frame) it->lastUsedFrame = frame;
    lru_.splice(lru_.begin(), lru_, it->lruPos);
}

QRect GlyphAtlas::lookup(const QString& text, int flags, std::uint64_t frame) {
    auto it = entries_.find(makeKey(text, flags));
    if (it == entries_.end()) return {};
    if (it->lastUsedFrame < frame) it->lastUsedFrame = frame;
    lru_.splice(lru_.begin(), lru_, it->lruPos);
    return it->rect;
}

QRect GlyphAtlas::acquire(const QString& text, int flags, std::uint64_t frame, bool* evicted) {
    if (evicted) *evicted = false;
    const QString key = makeKey(text, flags);
    if (auto it = entries_.find(key); it != entries_.end()) {
        if (it->lastUsedFrame < frame) it->lastUsedFrame = frame;
        lru_.splice(lru_.begin(), lru_, it->lruPos);
        return it->rect;
    }

    if (nextSlot_ < maxSlots_) {
        const int slot = nextSlot_++;
        const QRect rect = slotRect(slot);
        rasterizeInto(rect, boundedGlyphText(text), flags, false);
        lru_.push_front(key);
        entries_.insert(key, Entry{rect, slot, frame, false, lru_.begin()});
        markDirtyRect(rect);
        return rect;
    }

    const auto reverseView = lru_ | std::views::reverse;
    const auto rit = std::ranges::find_if(reverseView, [&](const QString& candidate) {
        const auto victim = entries_.find(candidate);
        return victim != entries_.end() && !victim->pinned && victim->lastUsedFrame < frame;
    });
    if (rit != reverseView.end()) {
        auto victim = entries_.find(*rit);
        const int slot = victim->slot;
        const QRect rect = victim->rect;
        const auto pos = victim->lruPos;
        entries_.erase(victim);
        lru_.erase(pos);

        rasterizeInto(rect, boundedGlyphText(text), flags, true);
        lru_.push_front(key);
        entries_.insert(key, Entry{rect, slot, frame, false, lru_.begin()});
        ++evictions_;
        if (evicted) *evicted = true;
        markDirtyRect(rect);
        return rect;
    }

    ++fallbackHits_;
    return replacementRect_;
}

void GlyphAtlas::clearDirty() noexcept {
    fullDirty_ = false;
    dirtyRects_.clear();
}

QRect GlyphAtlas::slotRect(int slot) const noexcept {
    return QRect((slot % perRow_) * tile_.width(), (slot / perRow_) * tile_.height(),
                 tile_.width(), tile_.height());
}

void GlyphAtlas::rasterizeInto(const QRect& rect, const QString& text, int flags, bool clearFirst) {
    QPainter painter(&image_);
    if (clearFirst) {
        painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.fillRect(rect, Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }
    QFont font = font_;
    font.setBold((flags & 1) != 0);
    font.setItalic((flags & 2) != 0);
    painter.setFont(font);
    painter.setPen(Qt::white);
    painter.setClipRect(rect);
    painter.setRenderHint(QPainter::TextAntialiasing);
    const qreal x = static_cast<qreal>(rect.x()) + 1.0;
    const qreal y = static_cast<qreal>(rect.y()) + 1.0 + QFontMetricsF(font).ascent();
    painter.drawText(QPointF(x, y), text);
    painter.end();
}

void GlyphAtlas::markDirtyRect(const QRect& rect) {
    if (fullDirty_) return;
    if (static_cast<qsizetype>(dirtyRects_.size()) >= maxIncrementalDirtyRects) {
        fullDirty_ = true;
        dirtyRects_.clear();
        return;
    }
    dirtyRects_.push_back(rect);
}

