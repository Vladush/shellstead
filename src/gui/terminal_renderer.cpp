#include "terminal_item.hpp"
#include "frame_runs.hpp"
#include "glyph_atlas.hpp"
#include <rhi/qrhi.h>
#include <QFile>
#include <QFontDatabase>
#include <QList>
#include <QQuickWindow>
#include <QVarLengthArray>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace {
struct Vertex { float x, y, u, v, r, g, b, a, br, bg, bb, ba; };
struct BatchReleaser {
    void operator()(QRhiResourceUpdateBatch* batch) const noexcept {
        if (batch) batch->release();
    }
};
using UniqueUpdateBatch = std::unique_ptr<QRhiResourceUpdateBatch, BatchReleaser>;
QShader shader(const char* path) {
    QFile file(QString::fromUtf8(path));
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning("Cannot read terminal shader: %s", path);
        return {};
    }
    auto result = QShader::fromSerialized(file.readAll());
    if (!result.isValid()) {
        qWarning("Invalid terminal shader: %s", path);
        return {};
    }
    return result;
}
std::array<float, 4> color(std::uint32_t rgb, float alpha = 1.f) {
    return {
        static_cast<float>((rgb >> 16) & 255U) / 255.f,
        static_cast<float>((rgb >> 8) & 255U) / 255.f,
        static_cast<float>(rgb & 255U) / 255.f,
        alpha};
}
class TerminalRenderer final : public QQuickRhiItemRenderer {
    QRhi* owner_ = nullptr;
    std::unique_ptr<QRhiBuffer> vertices_, uniform_, cursorBuffer_;
    std::unique_ptr<QRhiTexture> texture_;
    std::unique_ptr<QRhiSampler> sampler_;
    std::unique_ptr<QRhiShaderResourceBindings> bindings_;
    std::unique_ptr<QRhiGraphicsPipeline> pipeline_;
    GlyphAtlas atlas_;
    QFont font_;
    QSize cell_{9, 19};
    QSizeF size_;
    double dpr_ = 1.0;
    QVariantMap frame_;
    QPair<qint64, qint64> selection_{-1, -1};
    QVariantList rows_;
    std::vector<std::vector<Vertex>> rowVertices_;
    std::vector<Vertex> packedVertices_;
    std::vector<bool> dirty_;
    bool rebuild_ = true;
    bool packedDirty_ = true;
    bool ready_ = false;
    bool cursorOn_ = true;
    bool viewOnly_ = false;
    bool touchedVisibleForFrame_ = false;
    int fontSize_ = 14;
    int cols_ = 0;
    int rowCount_ = 0;
    std::size_t allocated_ = 0;
    int lastSampleCount_ = 0;
    QList<quint32> lastRenderPassFormat_;
    std::uint32_t defaultFg_ = 0xE4E9F2U;
    std::uint32_t defaultBg_ = 0x10151EU;
    QColor clearColor_{0x10, 0x15, 0x1E};
    std::uint64_t frameCounter_ = 0;
    static constexpr int atlasSize = GlyphAtlas::defaultAtlasSize;

    void resetAtlas() {
        const QSize tile(qMax(4, qCeil(static_cast<double>(cell_.width()) * 2.0 * dpr_) + 2),
                         qMax(4, qCeil(static_cast<double>(cell_.height()) * dpr_) + 2));
        font_ = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font_.setPixelSize(qRound(static_cast<double>(fontSize_) * dpr_));
        atlas_.reset(atlasSize, tile, font_);
        rebuild_ = true;
    }

    void touchVisibleGlyphs() {
        if (touchedVisibleForFrame_) return;
        touchedVisibleForFrame_ = true;
        const auto limit = static_cast<qsizetype>(rowCount_);
        for (qsizetype r = 0; r < limit && r < rows_.size(); ++r) {
            shellstead::gui::visitFrameRow(
                rows_[r].toMap(), cols_, defaultFg_, defaultBg_,
                [this](const shellstead::gui::RowTextCell& cell) {
                    if (cell.wide == 2 || cell.wide == 3) return;
                    if (cell.asciiRun) {
                        for (int i = 0; i < cell.span; ++i) {
                            const QChar ch = cell.text.at(i);
                            if (ch != QLatin1Char(' ')) {
                                atlas_.touch(QString(ch), cell.flags, frameCounter_);
                            }
                        }
                        return;
                    }
                    if (!cell.text.isEmpty() && cell.text != QLatin1Char(' ')) {
                        atlas_.touch(cell.text, cell.flags, frameCounter_);
                    }
                },
                [this](int, int, const QString& cellText, std::uint32_t, std::uint32_t, int flags, int wide) {
                    if (wide == 2 || wide == 3 || cellText.isEmpty() || cellText == QLatin1Char(' ')) return;
                    atlas_.touch(cellText, flags, frameCounter_);
                });
        }
    }

    QRect acquireGlyph(const QString& text, int flags) {
        if (const QRect hit = atlas_.lookup(text, flags, frameCounter_); !hit.isNull()) {
            return hit;
        }
        if (atlas_.needsPreEvictionTouch()) {
            touchVisibleGlyphs();
        }
        return atlas_.acquire(text, flags, frameCounter_);
    }

    static void quad(std::vector<Vertex>& out, QRectF rect, QRectF uv,
                     std::array<float, 4> fg, std::array<float, 4> bg) {
        const auto x = static_cast<float>(rect.x());
        const auto y = static_cast<float>(rect.y());
        const auto right = static_cast<float>(rect.right());
        const auto bottom = static_cast<float>(rect.bottom());
        const auto u = static_cast<float>(uv.x());
        const auto v = static_cast<float>(uv.y());
        const auto ur = static_cast<float>(uv.right());
        const auto vb = static_cast<float>(uv.bottom());
        auto vertex = [&](float px, float py, float tx, float ty) {
            out.push_back({px, py, tx, ty, fg[0], fg[1], fg[2], fg[3], bg[0], bg[1], bg[2], bg[3]});
        };
        vertex(x, y, u, v);
        vertex(right, y, ur, v);
        vertex(x, bottom, u, vb);
        vertex(x, bottom, u, vb);
        vertex(right, y, ur, v);
        vertex(right, bottom, ur, vb);
    }

    static void solid(std::vector<Vertex>& out, QRectF rect, std::array<float, 4> value) {
        const double uvHalf = 0.5 / atlasSize;
        quad(out, rect, QRectF(uvHalf, uvHalf, 0.0, 0.0), value, value);
    }

    [[nodiscard]] std::pair<std::array<float, 4>, std::array<float, 4>> resolvedColors(
        std::uint32_t fgRgb, std::uint32_t bgRgb, int flags, bool selected) const {
        auto fg = color(fgRgb);
        auto bg = color(bgRgb);
        if (selected) std::swap(fg, bg);
        if ((flags & 16) != 0) {
            for (std::size_t channel = 0; channel < 3; ++channel) {
                fg.at(channel) = (fg.at(channel) + bg.at(channel)) * 0.5f;
            }
        }
        return {fg, bg};
    }

    template <typename EmitFn>
    void splitBySelection(int y, int x, int count, EmitFn onSlice) const {
        if (count <= 0) return;
        const qint64 rowBase = static_cast<qint64>(y) * cols_;
        const qint64 runStart = rowBase + x;
        const qint64 runEnd = runStart + count;
        if (selection_.first < 0 || selection_.second < runStart || selection_.first >= runEnd) {
            onSlice(x, count, false);
            return;
        }
        const qint64 selLo = qMax(runStart, selection_.first);
        const qint64 selHi = qMin(runEnd, selection_.second + 1);
        if (runStart < selLo) onSlice(x, static_cast<int>(selLo - runStart), false);
        if (selLo < selHi) onSlice(x + static_cast<int>(selLo - runStart), static_cast<int>(selHi - selLo), true);
        if (selHi < runEnd) onSlice(x + static_cast<int>(selHi - runStart), static_cast<int>(runEnd - selHi), false);
    }

    void emitSolidSpan(std::vector<Vertex>& out, int y, int x, int count,
                       std::uint32_t fgRgb, std::uint32_t bgRgb, int flags) const {
        splitBySelection(y, x, count, [&](int sx, int scount, bool selected) {
            const auto [fg, bg] = resolvedColors(fgRgb, bgRgb, flags, selected);
            const QRectF rect(sx * cell_.width(), y * cell_.height(),
                              scount * cell_.width(), cell_.height());
            solid(out, rect, bg);
            if ((flags & 4) != 0) solid(out, QRectF(rect.x(), rect.bottom() - 2.0, rect.width(), 1.0), fg);
            if ((flags & 8) != 0) solid(out, QRectF(rect.x(), rect.y() + rect.height() * 0.55, rect.width(), 1.0), fg);
        });
    }

    void emitGlyphCell(std::vector<Vertex>& out, int y, int x, int width, const QString& text,
                       std::uint32_t fgRgb, std::uint32_t bgRgb, int flags) {
        const qint64 cellIdx = static_cast<qint64>(y) * cols_ + x;
        const bool selected = selection_.first >= 0
            && cellIdx >= selection_.first
            && cellIdx <= selection_.second;
        const auto [fg, bg] = resolvedColors(fgRgb, bgRgb, flags, selected);
        const QRectF rect(x * cell_.width(), y * cell_.height(),
                          width * cell_.width(), cell_.height());
        const QRect tile = acquireGlyph(text, flags);
        const double maxU = static_cast<double>(qMax(1, tile.width() - 2));
        const double maxV = static_cast<double>(qMax(1, tile.height() - 2));
        const QRectF uv(
            (static_cast<double>(tile.x()) + 1.0) / atlasSize,
            (static_cast<double>(tile.y()) + 1.0) / atlasSize,
            qMin(static_cast<double>(width * cell_.width()) * dpr_, maxU) / atlasSize,
            qMin(static_cast<double>(cell_.height()) * dpr_, maxV) / atlasSize);
        quad(out, rect, uv, fg, bg);
        if ((flags & 4) != 0) solid(out, QRectF(rect.x(), rect.bottom() - 2.0, rect.width(), 1.0), fg);
        if ((flags & 8) != 0) solid(out, QRectF(rect.x(), rect.y() + rect.height() * 0.55, rect.width(), 1.0), fg);
    }

    void buildRow(int y) {
        auto& out = rowVertices_[static_cast<std::size_t>(y)];
        out.clear();
        const QVariantMap rowMap = rows_.value(y).toMap();
        shellstead::gui::visitFrameRow(
            rowMap, cols_, defaultFg_, defaultBg_,
            [&](const shellstead::gui::RowTextCell& cell) {
                if (cell.wide == 2) return;
                if (cell.asciiRun) {
                    int i = 0;
                    while (i < cell.span) {
                        if (cell.text.at(i) == QLatin1Char(' ')) {
                            int end = i + 1;
                            while (end < cell.span && cell.text.at(end) == QLatin1Char(' ')) ++end;
                            emitSolidSpan(out, y, cell.col + i, end - i, cell.fg, cell.bg, cell.flags);
                            i = end;
                        } else {
                            emitGlyphCell(out, y, cell.col + i, 1, QString(cell.text.at(i)),
                                          cell.fg, cell.bg, cell.flags);
                            ++i;
                        }
                    }
                    return;
                }
                const int width = (cell.wide == 1) ? 2 : 1;
                if (cell.text.isEmpty() || cell.text == QLatin1Char(' ') || cell.wide == 3) {
                    emitSolidSpan(out, y, cell.col, width, cell.fg, cell.bg, cell.flags);
                } else {
                    emitGlyphCell(out, y, cell.col, width, cell.text, cell.fg, cell.bg, cell.flags);
                }
            },
            [&](int x, int count, const QString&, std::uint32_t fgRgb, std::uint32_t bgRgb, int flags, int wide) {
                if (wide == 2) return;
                emitSolidSpan(out, y, x, count, fgRgb, bgRgb, flags);
            });
    }

protected:
    void synchronize(QQuickRhiItem* item) override {
        auto* terminal = qobject_cast<TerminalItem*>(item);
        if (!terminal) return;
        auto frame = terminal->frame();
        if (selection_ != terminal->selection()) {
            selection_ = terminal->selection();
            rebuild_ = true;
        }
        const double dpr = item->window() ? qMax(0.25, item->window()->devicePixelRatio()) : 1.0;
        if (fontSize_ != terminal->fontSize() || dpr != dpr_ || cell_ != terminal->cellSize() || atlas_.isNull()) {
            fontSize_ = terminal->fontSize();
            dpr_ = dpr;
            cell_ = terminal->cellSize();
            resetAtlas();
        }
        size_ = item->size();
        cursorOn_ = terminal->cursorOn();
        viewOnly_ = terminal->viewOnly();

        const QColor themeClear = terminal->clearColor();
        const auto fgIt = frame.constFind(QStringLiteral("defaultFg"));
        const std::uint32_t newDefaultFg = (fgIt != frame.constEnd()) ? fgIt->toUInt() : (frame.isEmpty() ? (themeClear.lightness() > 128 ? 0x17202EU : 0xE4E9F2U) : defaultFg_);
        const auto bgIt = frame.constFind(QStringLiteral("defaultBg"));
        const std::uint32_t newDefaultBg = (bgIt != frame.constEnd()) ? bgIt->toUInt() : (frame.isEmpty() ? (themeClear.rgb() & 0xFFFFFFU) : defaultBg_);
        clearColor_ = (bgIt != frame.constEnd()) ? QColor::fromRgb(newDefaultBg) : themeClear;
        if (newDefaultFg != defaultFg_ || newDefaultBg != defaultBg_) {
            defaultFg_ = newDefaultFg;
            defaultBg_ = newDefaultBg;
            rebuild_ = true;
        }

        const int cols = qBound(0, frame.value(QStringLiteral("cols")).toInt(), 32767);
        int rows = qBound(0, frame.value(QStringLiteral("rows")).toInt(), 32767);
        if (static_cast<qint64>(cols) * rows > 1'000'000LL) rows = 0;
        if (cols != cols_ || rows != rowCount_) {
            cols_ = cols;
            rowCount_ = rows;
            rowVertices_.resize(static_cast<std::size_t>(rows));
            dirty_.assign(static_cast<std::size_t>(rows), true);
            rebuild_ = true;
            packedDirty_ = true;
        }
        auto lines = frame.value(QStringLiteral("lines")).toList();
        for (int y = 0; y < rows; ++y) {
            if (rebuild_ || rows_.value(y) != lines.value(y)) {
                dirty_[static_cast<std::size_t>(y)] = true;
            }
        }
        rows_ = std::move(lines);
        frame_ = std::move(frame);
        terminal->setAtlasStats({atlas_.count(), atlas_.capacity(), atlas_.evictions(), atlas_.fallbackHits()});
    }

    void initialize(QRhiCommandBuffer*) override {
        if (!rhi() || !renderTarget()) {
            ready_ = false;
            return;
        }
        auto* currentRenderPass = renderTarget()->renderPassDescriptor();
        const int currentSamples = renderTarget()->sampleCount();
        const QList<quint32> currentFormat = currentRenderPass ? currentRenderPass->serializedFormat() : QList<quint32>{};
        const bool sameRhi = (owner_ == rhi());
        if (sameRhi && ready_ && pipeline_ && lastSampleCount_ == currentSamples &&
            lastRenderPassFormat_ == currentFormat && !rhi()->isDeviceLost()) {
            return;
        }
        if (!sameRhi || !ready_ || !uniform_ || !cursorBuffer_ || !texture_ || !sampler_ || !bindings_) {
            pipeline_.reset();
            bindings_.reset();
            sampler_.reset();
            texture_.reset();
            uniform_.reset();
            vertices_.reset();
            cursorBuffer_.reset();
            owner_ = rhi();
            allocated_ = 0;
            ready_ = false;
            resetAtlas();
            uniform_.reset(rhi()->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 64));
            cursorBuffer_.reset(rhi()->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, 6 * static_cast<int>(sizeof(Vertex))));
            texture_.reset(rhi()->newTexture(QRhiTexture::RGBA8, QSize(atlasSize, atlasSize)));
            sampler_.reset(rhi()->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                             QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
            if (!uniform_ || !cursorBuffer_ || !texture_ || !sampler_ ||
                !uniform_->create() || !cursorBuffer_->create() || !texture_->create() || !sampler_->create()) {
                qWarning("RHI resource allocation failed");
                return;
            }
            bindings_.reset(rhi()->newShaderResourceBindings());
            if (!bindings_) {
                qWarning("RHI bindings allocation failed");
                return;
            }
            bindings_->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage, uniform_.get()),
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, texture_.get(), sampler_.get())});
            if (!bindings_->create()) {
                qWarning("RHI bindings failed");
                return;
            }
        } else {
            pipeline_.reset();
        }
        const QShader vertShader = shader(":/shaders/terminal.vert.qsb");
        const QShader fragShader = shader(":/shaders/terminal.frag.qsb");
        if (!vertShader.isValid() || !fragShader.isValid() || !currentRenderPass) {
            ready_ = false;
            return;
        }
        pipeline_.reset(rhi()->newGraphicsPipeline());
        if (!pipeline_) {
            qWarning("RHI terminal pipeline allocation failed");
            ready_ = false;
            return;
        }
        pipeline_->setShaderStages({
            {QRhiShaderStage::Vertex, vertShader},
            {QRhiShaderStage::Fragment, fragShader}});
        QRhiVertexInputLayout layout;
        layout.setBindings({{sizeof(Vertex)}});
        layout.setAttributes({
            {0, 0, QRhiVertexInputAttribute::Float2, 0},
            {0, 1, QRhiVertexInputAttribute::Float2, 8},
            {0, 2, QRhiVertexInputAttribute::Float4, 16},
            {0, 3, QRhiVertexInputAttribute::Float4, 32}});
        pipeline_->setVertexInputLayout(layout);
        pipeline_->setShaderResourceBindings(bindings_.get());
        pipeline_->setRenderPassDescriptor(currentRenderPass);
        pipeline_->setSampleCount(currentSamples);
        QRhiGraphicsPipeline::TargetBlend blend;
        blend.enable = true;
        blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
        blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        pipeline_->setTargetBlends({blend});
        if (!pipeline_->create()) {
            qWarning("RHI terminal pipeline failed");
            pipeline_.reset();
            ready_ = false;
            return;
        }
        lastSampleCount_ = currentSamples;
        lastRenderPassFormat_ = currentFormat;
        ready_ = true;
    }

    void render(QRhiCommandBuffer* cb) override {
        if (!ready_ || !rhi() || !renderTarget() || !pipeline_ || !bindings_) return;
        const auto pixels = renderTarget()->pixelSize();
        if (pixels.isEmpty()) return;
        ++frameCounter_;
        touchedVisibleForFrame_ = false;
        bool anyRowRebuilt = rebuild_ || packedDirty_;
        for (int y = 0; y < rowCount_; ++y) {
            const auto rowIdx = static_cast<std::size_t>(y);
            if (rebuild_ || dirty_[rowIdx]) {
                buildRow(y);
                dirty_[rowIdx] = false;
                anyRowRebuilt = true;
            }
        }
        rebuild_ = false;

        std::size_t totalVerts = 0;
        constexpr std::size_t maxVertexBytes = 64UZ * 1024UZ * 1024UZ;
        bool overBudget = false;
        for (int y = 0; y < rowCount_; ++y) {
            const auto count = rowVertices_[static_cast<std::size_t>(y)].size();
            if (count > (maxVertexBytes / sizeof(Vertex)) - totalVerts) {
                overBudget = true;
                break;
            }
            totalVerts += count;
        }
        const std::size_t bytes = totalVerts * sizeof(Vertex);
        bool drawVertices = totalVerts > 0 && !overBudget;
        if (overBudget) {
            qWarning("Terminal vertex buffer exceeds budget");
            vertices_.reset();
            allocated_ = 0;
            packedVertices_.clear();
            packedDirty_ = false;
        } else if (bytes > allocated_) {
            vertices_.reset(rhi()->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, static_cast<quint32>(bytes)));
            if (!vertices_ || !vertices_->create()) {
                qWarning("RHI terminal vertex buffer failed");
                vertices_.reset();
                allocated_ = 0;
                drawVertices = false;
            } else {
                allocated_ = bytes;
                anyRowRebuilt = true;
            }
        }
        UniqueUpdateBatch updates(rhi()->nextResourceUpdateBatch());
        if (!updates) {
            qWarning("RHI resource update batch exhausted");
            return;
        }
        if (drawVertices && vertices_ && anyRowRebuilt) {
            packedVertices_.clear();
            packedVertices_.reserve(totalVerts);
            for (int y = 0; y < rowCount_; ++y) {
                const auto& row = rowVertices_[static_cast<std::size_t>(y)];
                packedVertices_.insert(packedVertices_.end(), row.begin(), row.end());
            }
            if (!packedVertices_.empty()) {
                updates->updateDynamicBuffer(vertices_.get(), 0,
                                             static_cast<quint32>(packedVertices_.size() * sizeof(Vertex)),
                                             packedVertices_.data());
            }
            packedDirty_ = false;
        } else if (!drawVertices) {
            packedDirty_ = false;
        }

        if (atlas_.fullDirty()) {
            updates->uploadTexture(texture_.get(), atlas_.image());
            atlas_.clearDirty();
        } else if (atlas_.hasPendingUpload()) {
            const auto& rects = atlas_.dirtyRects();
            QVarLengthArray<QRhiTextureUploadEntry, 16> entries;
            entries.reserve(static_cast<qsizetype>(rects.size()));
            std::vector<QImage> ownedTiles;
            ownedTiles.reserve(rects.size());
            for (const QRect& rect : rects) {
                ownedTiles.push_back(atlas_.image().copy(rect));
                QRhiTextureSubresourceUploadDescription subDesc(ownedTiles.back());
                subDesc.setDestinationTopLeft(rect.topLeft());
                entries.append(QRhiTextureUploadEntry(0, 0, subDesc));
            }
            QRhiTextureUploadDescription desc;
            desc.setEntries(entries.cbegin(), entries.cend());
            updates->uploadTexture(texture_.get(), desc);
            atlas_.clearDirty();
        }

        const auto extent = viewOnly_ ? QSizeF(cols_ * cell_.width(), rowCount_ * cell_.height()) : size_;
        QMatrix4x4 projection;
        projection.ortho(0.f, static_cast<float>(qMax(1.0, extent.width())),
                         static_cast<float>(qMax(1.0, extent.height())), 0.f, -1.f, 1.f);
        projection = rhi()->clipSpaceCorrMatrix() * projection;
        updates->updateDynamicBuffer(uniform_.get(), 0, 64, projection.constData());

        std::vector<Vertex> cursor;
        const auto data = frame_.value(QStringLiteral("cursor")).toMap();
        if (data.value(QStringLiteral("visible")).toBool()
            && (!data.value(QStringLiteral("blink")).toBool() || cursorOn_)) {
            QRectF rect(data.value(QStringLiteral("x")).toInt() * cell_.width(),
                        data.value(QStringLiteral("y")).toInt() * cell_.height(),
                        cell_.width(), cell_.height());
            const int style = data.value(QStringLiteral("style")).toInt();
            if (style == 0) rect.setWidth(2.0);
            if (style == 2) {
                rect.setY(rect.bottom() - 2.0);
                rect.setHeight(2.0);
            }
            solid(cursor, rect, color(data.value(QStringLiteral("color")).toUInt(), style == 1 ? 0.4f : 1.f));
            updates->updateDynamicBuffer(cursorBuffer_.get(), 0,
                                         static_cast<quint32>(cursor.size() * sizeof(Vertex)), cursor.data());
        }

        cb->beginPass(renderTarget(), clearColor_, {1.f, 0}, updates.release());
        cb->setGraphicsPipeline(pipeline_.get());
        cb->setShaderResources(bindings_.get());
        cb->setViewport({0, 0, static_cast<float>(pixels.width()), static_cast<float>(pixels.height())});
        if (drawVertices && vertices_ && !packedVertices_.empty()) {
            const QRhiCommandBuffer::VertexInput input(vertices_.get(), 0);
            cb->setVertexInput(0, 1, &input);
            cb->draw(static_cast<quint32>(packedVertices_.size()));
        }
        if (!cursor.empty()) {
            const QRhiCommandBuffer::VertexInput input(cursorBuffer_.get(), 0);
            cb->setVertexInput(0, 1, &input);
            cb->draw(6);
        }
        cb->endPass();
    }
};
} // namespace
QQuickRhiItemRenderer* TerminalItem::createRenderer() { return new TerminalRenderer; } // NOLINT(cppcoreguidelines-owning-memory)
