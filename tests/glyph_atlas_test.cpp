#include "glyph_atlas.hpp"
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHash>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void capacity_and_reserved_slots() {
    GlyphAtlas atlas;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(12);
    atlas.reset(64, QSize(16, 16), font);

    require(!atlas.isNull(), "atlas image created");
    require(atlas.atlasSize() == 64, "atlas size matches");
    require(atlas.tileSize() == QSize(16, 16), "tile size matches");
    require(atlas.capacity() == 15, "capacity reserves slot 0");
    require(atlas.count() == 1, "initial count includes pinned replacement glyph");
    require(!atlas.needsPreEvictionTouch(), "empty atlas does not need pre-eviction touch");
    require(atlas.image().pixelColor(0, 0) == QColor(Qt::white), "solid white pixel at (0, 0)");
    require(atlas.contains(QString(QChar(0xfffd)), 0), "replacement glyph pinned");
    require(atlas.replacementRect() == QRect(16, 0, 16, 16), "replacement glyph occupies slot 1");
    require(atlas.fullDirty() && atlas.hasPendingUpload(), "reset marks full dirty upload");

    atlas.clearDirty();
    require(!atlas.fullDirty() && !atlas.hasPendingUpload() && atlas.dirtyRects().empty(),
            "clearDirty resets dirty tracking");
}

void lru_eviction_and_touch_protection() {
    GlyphAtlas atlas;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(12);
    atlas.reset(64, QSize(16, 16), font);
    atlas.clearDirty();

    QHash<QString, QRect> initialRects;
    for (int i = 0; i < 14; ++i) {
        const QString ch = QString(QChar('A' + i));
        bool evicted = true;
        const QRect rect = atlas.acquire(ch, 0, 1, &evicted);
        require(!evicted && !rect.isNull(), "initial acquisition fills free slots");
        initialRects.insert(ch, rect);
    }
    require(atlas.count() == 15 && atlas.evictions() == 0, "atlas holds all 14 glyphs without eviction");
    require(atlas.needsPreEvictionTouch(), "full atlas requires pre-eviction touch");
    atlas.clearDirty();

    // Touch A and C..N on frame 2, leaving B as the least recently used evictable glyph.
    atlas.touch(QStringLiteral("A"), 0, 2);
    for (int i = 2; i < 14; ++i) {
        atlas.touch(QString(QChar('A' + i)), 0, 2);
    }

    bool evicted = false;
    const QRect rectO = atlas.acquire(QStringLiteral("O"), 0, 2, &evicted);
    require(evicted && rectO == initialRects.value(QStringLiteral("B")),
            "LRU evicts oldest untouched slot B");
    require(atlas.evictions() == 1 && atlas.count() == 15, "eviction counter and capacity preserved");
    require(!atlas.contains(QStringLiteral("B"), 0), "evicted glyph removed from lookup");
    require(atlas.contains(QStringLiteral("A"), 0) && atlas.contains(QStringLiteral("O"), 0),
            "touched and new glyphs retained");
    require(atlas.contains(QString(QChar(0xfffd)), 0), "pinned replacement glyph survives eviction");
    require(!atlas.fullDirty() && atlas.dirtyRects().size() == 1 && atlas.dirtyRects().front() == rectO,
            "single eviction records exact incremental dirty tile");
}

void recycled_slot_clears_previous_glyph_pixels() {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(13);

    GlyphAtlas reference;
    reference.reset(48, QSize(16, 16), font);
    const QRect refRect = reference.acquire(QStringLiteral("i"), 0, 1);
    const QImage cleanTile = reference.image().copy(refRect);

    GlyphAtlas recycled;
    recycled.reset(48, QSize(16, 16), font); // 3x3 = 9 slots -> 7 evictable after slot 0 & replacement
    const QRect victimRect = recycled.acquire(QStringLiteral("W"), 1, 1);
    require(victimRect == refRect, "first user glyph gets identical slot");
    for (int i = 0; i < 6; ++i) {
        require(!recycled.acquire(QString(QChar('a' + i)), 0, 1).isNull(), "fill remaining slots");
    }
    for (int i = 0; i < 6; ++i) {
        recycled.touch(QString(QChar('a' + i)), 0, 2);
    }

    bool evicted = false;
    const QRect reusedRect = recycled.acquire(QStringLiteral("i"), 0, 2, &evicted);
    require(evicted && reusedRect == victimRect, "victim W evicted into reused slot");
    require(recycled.image().copy(reusedRect) == cleanTile,
            "CompositionMode_Clear leaves zero ghost pixels on reused tile");
}

void oversubscribed_frame_uses_replacement_then_recovers() {
    GlyphAtlas atlas;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(12);
    atlas.reset(32, QSize(16, 16), font); // 2x2 = 4 slots -> slot 0, slot 1 (\ufffd), slots 2..3 (A, B)

    require(!atlas.acquire(QStringLiteral("A"), 0, 1).isNull(), "acquire A");
    require(!atlas.acquire(QStringLiteral("B"), 0, 1).isNull(), "acquire B");
    require(atlas.needsPreEvictionTouch(), "mini atlas full");

    bool evicted = true;
    const QRect fallback = atlas.acquire(QStringLiteral("C"), 0, 1, &evicted);
    require(!evicted && fallback == atlas.replacementRect(),
            "same-frame active glyphs are never evicted; fallback to replacement glyph");
    require(atlas.fallbackHits() == 1, "fallback hit recorded");
    require(atlas.contains(QStringLiteral("A"), 0) && atlas.contains(QStringLiteral("B"), 0)
                && !atlas.contains(QStringLiteral("C"), 0),
            "active glyphs preserved on oversubscribed frame");

    atlas.touch(QStringLiteral("B"), 0, 2);
    const QRect rectC = atlas.acquire(QStringLiteral("C"), 0, 2, &evicted);
    require(evicted && rectC != atlas.replacementRect(),
            "atlas recovers via LRU eviction on next frame once A becomes stale");
    require(!atlas.contains(QStringLiteral("A"), 0) && atlas.contains(QStringLiteral("B"), 0)
                && atlas.contains(QStringLiteral("C"), 0),
            "evicted A and kept B/C on recovery frame");
    require(atlas.fallbackHits() == 1, "no further fallback hits after recovery");
}

void dirty_rects_collapse_and_style_flags_distinct() {
    GlyphAtlas atlas;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(12);
    atlas.reset(GlyphAtlas::defaultAtlasSize, QSize(16, 20), font);
    atlas.clearDirty();

    const QRect normal = atlas.acquire(QStringLiteral("X"), 0, 1);
    const QRect bold = atlas.acquire(QStringLiteral("X"), 1, 1);
    const QRect italic = atlas.acquire(QStringLiteral("X"), 2, 1);
    const QRect boldItalic = atlas.acquire(QStringLiteral("X"), 3, 1);
    const QRect underlinedNormal = atlas.acquire(QStringLiteral("X"), 4, 1);
    require(normal != bold && normal != italic && normal != boldItalic
                && bold != italic && bold != boldItalic && italic != boldItalic,
            "bold and italic masks share distinct glyph slots");
    require(underlinedNormal == normal, "underline bit shares glyph tile with normal style");
    require(atlas.dirtyRects().size() == 4, "four unique style acquisitions produce four dirty tiles");

    for (int i = 0; i < 60; ++i) {
        require(!atlas.acquire(QStringLiteral("G%1").arg(i), 0, 1).isNull(), "fill incremental dirty list");
    }
    require(!atlas.fullDirty() && atlas.dirtyRects().size() == 64, "64 dirty tiles stay incremental");

    require(!atlas.acquire(QStringLiteral("OVERFLOW"), 0, 1).isNull(), "65th dirty tile triggers collapse");
    require(atlas.fullDirty() && atlas.dirtyRects().empty() && atlas.hasPendingUpload(),
            ">64 dirty tiles collapse to fullDirty");

    atlas.clearDirty();
    require(!atlas.hasPendingUpload(), "clearDirty clears pending upload");
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    try {
        capacity_and_reserved_slots();
        lru_eviction_and_touch_protection();
        recycled_slot_clears_previous_glyph_pixels();
        oversubscribed_frame_uses_replacement_then_recovers();
        dirty_rects_collapse_and_style_flags_distinct();
        std::cout << "PASS: GlyphAtlas capacity, LRU eviction, tile clearing, fallback recovery and dirty rects\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
