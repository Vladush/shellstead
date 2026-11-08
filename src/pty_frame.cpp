#include "shellstead/pty_session.hpp"
#include <stdexcept>

namespace shellstead {
namespace {
void checked(GhosttyResult result) {
    if (result != GHOSTTY_SUCCESS) throw std::runtime_error("Ghostty render API failed: " + std::to_string(result));
}
std::uint32_t rgb(GhosttyColorRgb value) {
    return (static_cast<std::uint32_t>(value.r) << 16) | (static_cast<std::uint32_t>(value.g) << 8) | value.b;
}
}
Json PtySession::frame(std::uint64_t since) {
    std::lock_guard lock(vt_mutex_);
    if (captured_ != revision_) {
        checked(ghostty_render_state_update(render_, vt_));
        GhosttyRenderStateDirty dirty{};
        checked(ghostty_render_state_get(render_, GHOSTTY_RENDER_STATE_DATA_DIRTY, &dirty));
        const bool full = render_rows_.size() != rows_ || dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL;
        render_rows_.resize(rows_); row_revisions_.resize(rows_);
        GhosttyRenderStateColors colors{}; colors.size = sizeof(colors);
        checked(ghostty_render_state_get(render_, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors));
        GhosttyRenderStateCursor cursor{}; cursor.size = sizeof(cursor);
        checked(ghostty_render_state_get(render_, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor));
        cursor_ = {{"visible", cursor.visible && cursor.viewport_has_value}, {"blink", cursor.blinking},
            {"style", static_cast<int>(cursor.visual_style)}, {"x", cursor.viewport_has_value ? cursor.viewport_x : 0},
            {"y", cursor.viewport_has_value ? cursor.viewport_y : 0},
            {"color", rgb(colors.cursor_has_value ? colors.cursor : colors.foreground)}};
        GhosttyRenderStateRowIterator rows = nullptr;
        GhosttyRenderStateRowCells cells = nullptr;
        struct Cleanup {
            GhosttyRenderStateRowIterator& rows; GhosttyRenderStateRowCells& cells;
            ~Cleanup() { if (cells) ghostty_render_state_row_cells_free(cells); if (rows) ghostty_render_state_row_iterator_free(rows); }
        } cleanup{rows, cells};
        checked(ghostty_render_state_row_iterator_new(nullptr, &rows));
        checked(ghostty_render_state_row_cells_new(nullptr, &cells));
        checked(ghostty_render_state_get(render_, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &rows));
        while (ghostty_render_state_row_iterator_next(rows)) {
            std::int32_t y = 0; bool row_dirty = false;
            checked(ghostty_render_state_row_get(rows, GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &y));
            checked(ghostty_render_state_row_get(rows, GHOSTTY_RENDER_STATE_ROW_DATA_DIRTY, &row_dirty));
            if (y < 0 || y >= rows_ || (!full && !row_dirty)) continue;
            checked(ghostty_render_state_row_get(rows, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells));
            Json line = Json::array();
            while (ghostty_render_state_row_cells_next(cells)) {
                GhosttyColorRgb fg = colors.foreground, bg = colors.background;
                ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &fg);
                ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &bg);
                GhosttyStyle style{}; style.size = sizeof(style);
                checked(ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style));
                GhosttyCell raw{}; GhosttyCellWide wide{};
                checked(ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw));
                checked(ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide));
                std::string text(64, '\0');
                GhosttyBuffer buffer{reinterpret_cast<std::uint8_t*>(text.data()), text.size(), 0};
                auto result = ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buffer);
                if (result == GHOSTTY_OUT_OF_SPACE) {
                    text.resize(buffer.len); buffer.ptr = reinterpret_cast<std::uint8_t*>(text.data()); buffer.cap = text.size();
                    result = ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buffer);
                }
                checked(result); text.resize(buffer.len);
                if (style.inverse) std::swap(fg, bg);
                const int flags = (style.bold ? 1 : 0) | (style.italic ? 2 : 0) | (style.underline ? 4 : 0) |
                    (style.strikethrough ? 8 : 0) | (style.faint ? 16 : 0) | (style.blink ? 32 : 0);
                if (style.invisible) text.clear();
                line.push_back(Json::array({text, rgb(fg), rgb(bg), flags, static_cast<int>(wide)}));
            }
            render_rows_[y] = std::move(line); row_revisions_[y] = revision_;
        }
        checked(ghostty_render_state_clean(render_)); captured_ = revision_;
    }
    Json changed = Json::array();
    const bool full = since == 0 || since < resized_ || since > revision_;
    for (std::size_t y = 0; y < render_rows_.size(); ++y)
        if (full || row_revisions_[y] > since) changed.push_back({{"y", y}, {"cells", render_rows_[y]}});
    return {{"revision", revision_}, {"cols", cols_}, {"rows", rows_}, {"full", full},
            {"lines", std::move(changed)}, {"cursor", cursor_}};
}
void PtySession::scroll(int delta) {
    std::lock_guard lock(vt_mutex_);
    GhosttyTerminalScrollViewport value{};
    value.tag = GHOSTTY_SCROLL_VIEWPORT_DELTA; value.value.delta = delta;
    ghostty_terminal_scroll_viewport(vt_, value); ++revision_;
}
}
