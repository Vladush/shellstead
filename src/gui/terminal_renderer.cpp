#include "terminal_item.hpp"
#include <rhi/qrhi.h>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QPainter>
#include <QQuickWindow>
#include <array>
#include <memory>

namespace {
struct Vertex { float x, y, u, v, r, g, b, a, br, bg, bb, ba; };
QShader shader(const char* path) {
    QFile file(QString::fromUtf8(path));
    if (!file.open(QIODevice::ReadOnly)) qFatal("Cannot read terminal shader");
    auto result = QShader::fromSerialized(file.readAll());
    if (!result.isValid()) qFatal("Invalid terminal shader"); return result;
}
std::array<float, 4> color(uint rgb, float alpha = 1.f) {
    return {float((rgb >> 16) & 255) / 255.f, float((rgb >> 8) & 255) / 255.f, float(rgb & 255) / 255.f, alpha};
}
class TerminalRenderer final : public QQuickRhiItemRenderer {
    QRhi* owner_ = nullptr;
    std::unique_ptr<QRhiBuffer> vertices_, uniform_, cursorBuffer_;
    std::unique_ptr<QRhiTexture> texture_;
    std::unique_ptr<QRhiSampler> sampler_;
    std::unique_ptr<QRhiShaderResourceBindings> bindings_;
    std::unique_ptr<QRhiGraphicsPipeline> pipeline_;
    QImage atlas_;
    QHash<QString, QRect> glyphs_;
    QFont font_;
    QSize cell_{9, 19}, tile_;
    QSizeF size_;
    double dpr_ = 1;
    QVariantMap frame_;
    QPair<int,int> selection_{-1,-1};
    QVariantList rows_;
    std::vector<std::vector<Vertex>> rowVertices_;
    std::vector<bool> dirty_;
    bool atlasDirty_ = true, rebuild_ = true, cursorOn_ = true, viewOnly_ = false;
    int cols_ = 0, rowCount_ = 0, allocated_ = 0, glyphCount_ = 0;
    static constexpr int atlasSize = 2048;
    int stride() const { return cols_ * 18 * int(sizeof(Vertex)); }
    void resetAtlas() {
        atlas_ = QImage(atlasSize, atlasSize, QImage::Format_RGBA8888); atlas_.fill(Qt::transparent);
        atlas_.setPixelColor(0, 0, Qt::white);
        glyphs_.clear(); glyphCount_ = 1;
        tile_ = {qMax(4, qCeil(cell_.width() * 2 * dpr_) + 2), qMax(4, qCeil(cell_.height() * dpr_) + 2)};
        font_ = QFontDatabase::systemFont(QFontDatabase::FixedFont); font_.setPixelSize(qRound(14 * dpr_));
        atlasDirty_ = rebuild_ = true;
    }
    QRect glyph(const QString& text, int flags) {
        const auto key = QString::number(flags & 3) + ':' + text;
        auto found = glyphs_.find(key); if (found != glyphs_.end()) return *found;
        const int perRow = atlasSize / tile_.width();
        if ((glyphCount_ / perRow + 1) * tile_.height() > atlasSize) {
            const auto fallback = glyphs_.value("0:\ufffd"); return fallback;
        }
        QRect rect((glyphCount_ % perRow) * tile_.width(), (glyphCount_ / perRow) * tile_.height(), tile_.width(), tile_.height()); ++glyphCount_;
        QPainter painter(&atlas_); auto font = font_; font.setBold(flags & 1); font.setItalic(flags & 2);
        painter.setFont(font); painter.setPen(Qt::white); painter.setClipRect(rect);
        painter.setRenderHint(QPainter::TextAntialiasing);
        painter.drawText(QPointF(rect.x() + 1, rect.y() + 1 + QFontMetricsF(font).ascent()), text);
        painter.end(); glyphs_.insert(key, rect); atlasDirty_ = true; return rect;
    }
    void quad(std::vector<Vertex>& out, QRectF rect, QRectF uv, std::array<float,4> fg, std::array<float,4> bg) {
        const float x = rect.x(), y = rect.y(), right = rect.right(), bottom = rect.bottom();
        const float u = uv.x(), v = uv.y(), ur = uv.right(), vb = uv.bottom();
        auto vertex = [&](float px, float py, float tx, float ty) {
            out.push_back({px, py, tx, ty, fg[0],fg[1],fg[2],fg[3],bg[0],bg[1],bg[2],bg[3]});
        };
        vertex(x,y,u,v); vertex(right,y,ur,v); vertex(x,bottom,u,vb);
        vertex(x,bottom,u,vb); vertex(right,y,ur,v); vertex(right,bottom,ur,vb);
    }
    void solid(std::vector<Vertex>& out, QRectF rect, std::array<float,4> value) {
        quad(out, rect, QRectF(.5 / atlasSize, .5 / atlasSize, 0, 0), value, value);
    }
    void buildRow(int y) {
        auto& out = rowVertices_[y]; out.clear();
        auto cells = rows_.value(y).toMap().value("cells").toList();
        for (int x = 0; x < cells.size() && x < cols_; ++x) {
            auto value = cells[x].toList(); if (value.size() < 5) continue;
            auto text = value[0].toString(); const int flags = value[3].toInt(), wide = value[4].toInt();
            if (wide == 2) continue;
            auto fg = color(value[1].toUInt()), bg = color(value[2].toUInt());
            if (selection_.first >= 0 && y * cols_ + x >= selection_.first && y * cols_ + x <= selection_.second) std::swap(fg,bg);
            if (flags & 16) for (int channel = 0; channel < 3; ++channel) fg[channel] = (fg[channel] + bg[channel]) * .5f;
            const int width = wide == 1 ? 2 : 1;
            QRectF rect(x * cell_.width(), y * cell_.height(), width * cell_.width(), cell_.height());
            if (text.isEmpty() || wide == 3) solid(out, rect, bg);
            else {
                const auto tile = glyph(text, flags);
                QRectF uv((tile.x() + 1.) / atlasSize, (tile.y() + 1.) / atlasSize,
                    width * cell_.width() * dpr_ / atlasSize, cell_.height() * dpr_ / atlasSize);
                quad(out, rect, uv, fg, bg);
            }
            if (flags & 4) solid(out, QRectF(rect.x(), rect.bottom() - 2, rect.width(), 1), fg);
            if (flags & 8) solid(out, QRectF(rect.x(), rect.y() + rect.height() * .55, rect.width(), 1), fg);
        }
    }
protected:
    void synchronize(QQuickRhiItem* item) override {
        auto terminal = static_cast<TerminalItem*>(item);
        auto frame = terminal->frame();
        if (selection_ != terminal->selection()) { selection_ = terminal->selection(); rebuild_ = true; }
        const auto dpr = item->window() ? item->window()->devicePixelRatio() : 1.;
        if (dpr != dpr_ || cell_ != terminal->cellSize() || atlas_.isNull()) {
            dpr_ = dpr; cell_ = terminal->cellSize(); resetAtlas();
        }
        size_ = item->size(); cursorOn_ = terminal->cursorOn(); viewOnly_ = terminal->viewOnly();
        const int cols = frame.value("cols").toInt(), rows = frame.value("rows").toInt();
        if (cols != cols_ || rows != rowCount_) {
            cols_ = cols; rowCount_ = rows; rowVertices_.resize(rows); dirty_.assign(rows, true); rebuild_ = true;
        }
        auto lines = frame.value("lines").toList();
        for (int y = 0; y < rows; ++y) if (rebuild_ || rows_.value(y) != lines.value(y)) dirty_[y] = true;
        rows_ = std::move(lines); frame_ = std::move(frame);
    }
    void initialize(QRhiCommandBuffer*) override {
        if (owner_ == rhi() && pipeline_) return;
        pipeline_.reset(); bindings_.reset(); sampler_.reset(); texture_.reset(); uniform_.reset(); vertices_.reset(); cursorBuffer_.reset();
        owner_ = rhi(); allocated_ = 0; resetAtlas(); glyph(QString(QChar(0xfffd)), 0);
        uniform_.reset(rhi()->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 64));
        cursorBuffer_.reset(rhi()->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, 6 * sizeof(Vertex)));
        texture_.reset(rhi()->newTexture(QRhiTexture::RGBA8, QSize(atlasSize, atlasSize)));
        sampler_.reset(rhi()->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        if (!uniform_->create() || !cursorBuffer_->create() || !texture_->create() || !sampler_->create()) qFatal("RHI resource allocation failed");
        bindings_.reset(rhi()->newShaderResourceBindings());
        bindings_->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage, uniform_.get()),
            QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, texture_.get(), sampler_.get())});
        if (!bindings_->create()) qFatal("RHI bindings failed");
        pipeline_.reset(rhi()->newGraphicsPipeline());
        pipeline_->setShaderStages({{QRhiShaderStage::Vertex, shader(":/shaders/terminal.vert.qsb")}, {QRhiShaderStage::Fragment, shader(":/shaders/terminal.frag.qsb")}});
        QRhiVertexInputLayout layout; layout.setBindings({{sizeof(Vertex)}});
        layout.setAttributes({{0,0,QRhiVertexInputAttribute::Float2,0}, {0,1,QRhiVertexInputAttribute::Float2,8},
            {0,2,QRhiVertexInputAttribute::Float4,16}, {0,3,QRhiVertexInputAttribute::Float4,32}});
        pipeline_->setVertexInputLayout(layout); pipeline_->setShaderResourceBindings(bindings_.get());
        pipeline_->setRenderPassDescriptor(renderTarget()->renderPassDescriptor()); pipeline_->setSampleCount(renderTarget()->sampleCount());
        QRhiGraphicsPipeline::TargetBlend blend; blend.enable = true;
        blend.srcColor = QRhiGraphicsPipeline::SrcAlpha; blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        pipeline_->setTargetBlends({blend});
        if (!pipeline_->create()) qFatal("RHI terminal pipeline failed");
    }
    void render(QRhiCommandBuffer* cb) override {
        auto updates = rhi()->nextResourceUpdateBatch();
        const int bytes = rowCount_ * stride();
        if (bytes > allocated_) {
            vertices_.reset(rhi()->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, bytes));
            if (!vertices_->create()) qFatal("RHI terminal vertex buffer failed"); allocated_ = bytes; rebuild_ = true;
        }
        for (int y = 0; y < rowCount_; ++y) if (rebuild_ || dirty_[y]) {
            buildRow(y); auto& row = rowVertices_[y];
            if (!row.empty()) updates->updateDynamicBuffer(vertices_.get(), y * stride(), int(row.size() * sizeof(Vertex)), row.data());
            dirty_[y] = false;
        }
        rebuild_ = false;
        if (atlasDirty_) { updates->uploadTexture(texture_.get(), atlas_); atlasDirty_ = false; }
        const auto extent = viewOnly_ ? QSizeF(cols_ * cell_.width(), rowCount_ * cell_.height()) : size_;
        QMatrix4x4 projection; projection.ortho(0.f, float(qMax(1., extent.width())), float(qMax(1., extent.height())), 0.f, -1.f, 1.f);
        projection = rhi()->clipSpaceCorrMatrix() * projection;
        updates->updateDynamicBuffer(uniform_.get(), 0, 64, projection.constData());
        std::vector<Vertex> cursor;
        auto data = frame_.value("cursor").toMap();
        if (data.value("visible").toBool() && (!data.value("blink").toBool() || cursorOn_)) {
            QRectF rect(data.value("x").toInt() * cell_.width(), data.value("y").toInt() * cell_.height(), cell_.width(), cell_.height());
            const int style = data.value("style").toInt();
            if (style == 0) rect.setWidth(2);
            if (style == 2) { rect.setY(rect.bottom() - 2); rect.setHeight(2); }
            solid(cursor, rect, color(data.value("color").toUInt(), style == 1 ? .4f : 1.f));
            updates->updateDynamicBuffer(cursorBuffer_.get(), 0, int(cursor.size() * sizeof(Vertex)), cursor.data());
        }
        cb->beginPass(renderTarget(), QColor("#10151e"), {1.f, 0}, updates);
        cb->setGraphicsPipeline(pipeline_.get()); cb->setShaderResources(bindings_.get());
        const auto pixels = renderTarget()->pixelSize(); cb->setViewport({0, 0, float(pixels.width()), float(pixels.height())});
        if (vertices_) for (int y = 0; y < rowCount_; ++y) if (!rowVertices_[y].empty()) {
            const QRhiCommandBuffer::VertexInput input(vertices_.get(), quint32(y * stride()));
            cb->setVertexInput(0, 1, &input); cb->draw(int(rowVertices_[y].size()));
        }
        if (!cursor.empty()) { const QRhiCommandBuffer::VertexInput input(cursorBuffer_.get(), 0); cb->setVertexInput(0, 1, &input); cb->draw(6); }
        cb->endPass();
    }
};
}
QQuickRhiItemRenderer* TerminalItem::createRenderer() { return new TerminalRenderer; }
