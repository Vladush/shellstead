#pragma once
#include <QFont>
#include <QHash>
#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>
#include <cstdint>
#include <list>
#include <vector>

class GlyphAtlas {
public:
    static constexpr int defaultAtlasSize = 2048;

    GlyphAtlas() = default;
    ~GlyphAtlas() = default;
    GlyphAtlas(const GlyphAtlas&) = delete;
    GlyphAtlas& operator=(const GlyphAtlas&) = delete;
    GlyphAtlas(GlyphAtlas&&) = delete;
    GlyphAtlas& operator=(GlyphAtlas&&) = delete;

    void reset(int atlasSize, QSize tileSize, const QFont& font);

    [[nodiscard]] bool isNull() const noexcept { return image_.isNull(); }
    [[nodiscard]] int atlasSize() const noexcept { return atlasSize_; }
    [[nodiscard]] QSize tileSize() const noexcept { return tile_; }
    [[nodiscard]] int capacity() const noexcept { return capacity_; }
    [[nodiscard]] int count() const noexcept { return static_cast<int>(entries_.size()); }
    [[nodiscard]] bool needsPreEvictionTouch() const noexcept { return nextSlot_ >= maxSlots_; }

    [[nodiscard]] bool contains(const QString& text, int flags) const;
    void touch(const QString& text, int flags, std::uint64_t frame);
    [[nodiscard]] QRect lookup(const QString& text, int flags, std::uint64_t frame);
    [[nodiscard]] QRect acquire(const QString& text, int flags, std::uint64_t frame, bool* evicted = nullptr);

    [[nodiscard]] QRect replacementRect() const noexcept { return replacementRect_; }
    [[nodiscard]] const QImage& image() const noexcept { return image_; }
    [[nodiscard]] bool hasPendingUpload() const noexcept { return fullDirty_ || !dirtyRects_.empty(); }
    [[nodiscard]] bool fullDirty() const noexcept { return fullDirty_; }
    [[nodiscard]] const std::vector<QRect>& dirtyRects() const noexcept { return dirtyRects_; }
    void clearDirty() noexcept;

    [[nodiscard]] std::uint64_t evictions() const noexcept { return evictions_; }
    [[nodiscard]] std::uint64_t fallbackHits() const noexcept { return fallbackHits_; }

    [[nodiscard]] static QString makeKey(const QString& text, int flags);

private:
    struct Entry {
        QRect rect;
        int slot = 0;
        std::uint64_t lastUsedFrame = 0;
        bool pinned = false;
        std::list<QString>::iterator lruPos;
    };

    [[nodiscard]] QRect slotRect(int slot) const noexcept;
    void rasterizeInto(const QRect& rect, const QString& text, int flags, bool clearFirst);
    void markDirtyRect(const QRect& rect);

    QImage image_;
    QHash<QString, Entry> entries_;
    std::list<QString> lru_;
    QFont font_;
    QSize tile_{10, 20};
    QRect replacementRect_;
    int atlasSize_ = defaultAtlasSize;
    int perRow_ = 1;
    int maxSlots_ = 2;
    int capacity_ = 1;
    int nextSlot_ = 1;
    bool fullDirty_ = false;
    std::vector<QRect> dirtyRects_;
    std::uint64_t evictions_ = 0;
    std::uint64_t fallbackHits_ = 0;
};

