#include "shellstead/pty_session.hpp"
#include "byte_cast.hpp"
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace shellstead {
namespace {
void checked(GhosttyResult result) {
    if (result != GHOSTTY_SUCCESS) {
        throw std::runtime_error("Ghostty render API failed: " + std::to_string(std::to_underlying(result)));
    }
}

std::uint32_t rgb(GhosttyColorRgb value) noexcept {
    return (static_cast<std::uint32_t>(value.r) << 16U) | (static_cast<std::uint32_t>(value.g) << 8U) | value.b;
}

bool is_printable_ascii(std::string_view text) noexcept {
    if (text.size() != 1) return false;
    const auto byte = static_cast<unsigned char>(text[0]);
    return byte >= 0x20U && byte <= 0x7EU;
}

bool is_default_blank(const PtySession::FrameCell& cell, std::uint32_t default_fg, std::uint32_t default_bg) noexcept {
    return cell.text.empty() && cell.fg == default_fg && cell.bg == default_bg && cell.flags == 0 && cell.wide == 0;
}

std::size_t matching_spaces(std::span<const PtySession::FrameCell> cells, std::size_t start, std::size_t end) noexcept {
    const auto& first = cells[start];
    if (first.wide != 0 || first.text != " ") return 0;
    std::size_t count = 1;
    while (start + count < end) {
        const auto& next = cells[start + count];
        if (next.wide != 0 || next.text != " " || next.fg != first.fg || next.bg != first.bg || next.flags != first.flags) {
            break;
        }
        ++count;
    }
    return count;
}

Json encode_row_cells(std::span<const PtySession::FrameCell> cells) {
    Json line = Json::array();
    for (const auto& cell : cells) {
        line.push_back(Json::array({cell.text, cell.fg, cell.bg, cell.flags, cell.wide}));
    }
    return line;
}

Json encode_row_runs(std::span<const PtySession::FrameCell> cells, std::uint32_t default_fg, std::uint32_t default_bg) {
    const auto reversed = cells | std::views::reverse;
    const auto last_content = std::ranges::find_if_not(reversed, [&](const auto& cell) {
        return is_default_blank(cell, default_fg, default_bg);
    });
    const std::size_t end = static_cast<std::size_t>(std::distance(last_content, reversed.end()));
    Json runs = Json::array();
    std::size_t x = 0;
    while (x < end) {
        const auto& cell = cells[x];
        if (cell.text.empty()) {
            const auto tail = cells.subspan(x + 1, end - x - 1);
            const auto mismatch = std::ranges::find_if_not(tail, [&](const auto& next) {
                return next.text.empty() && next.fg == cell.fg && next.bg == cell.bg &&
                       next.flags == cell.flags && next.wide == cell.wide;
            });
            const std::size_t count = 1 + static_cast<std::size_t>(std::distance(tail.begin(), mismatch));
            if (is_default_blank(cell, default_fg, default_bg)) runs.push_back(Json::array({count}));
            else runs.push_back(Json::array({count, cell.fg, cell.bg, cell.flags, cell.wide}));
            x += count;
            continue;
        }
        if (cell.wide == 0 && is_printable_ascii(cell.text)) {
            const std::size_t space_run = matching_spaces(cells, x, end);
            if (space_run >= 8) {
                if (cell.fg == default_fg && cell.bg == default_bg && cell.flags == 0)
                    runs.push_back(Json::array({space_run, " "}));
                else
                    runs.push_back(Json::array({space_run, " ", cell.fg, cell.bg, cell.flags}));
                x += space_run;
                continue;
            }
            std::string run_text = cell.text;
            std::size_t next_x = x + 1;
            while (next_x < end) {
                const auto& next = cells[next_x];
                if (next.wide != 0 || !is_printable_ascii(next.text) || next.fg != cell.fg ||
                    next.bg != cell.bg || next.flags != cell.flags) {
                    break;
                }
                if (next.text[0] == ' ' && matching_spaces(cells, next_x, end) >= 8) break;
                run_text.push_back(next.text[0]);
                ++next_x;
            }
            if (cell.fg == default_fg && cell.bg == default_bg && cell.flags == 0)
                runs.push_back(Json::array({std::move(run_text)}));
            else
                runs.push_back(Json::array({std::move(run_text), cell.fg, cell.bg, cell.flags}));
            x = next_x;
            continue;
        }
        runs.push_back(Json::array({cell.text, cell.fg, cell.bg, cell.flags, cell.wide}));
        ++x;
    }
    return runs;
}
} // namespace

Json PtySession::frame(std::uint64_t since, FrameFormat format) {
    std::scoped_lock lock(vt_mutex_);
    if (captured_ != revision_) {
        checked(ghostty_render_state_update(render_.get(), vt_.get()));
        GhosttyRenderStateDirty dirty{};
        checked(ghostty_render_state_get(render_.get(), GHOSTTY_RENDER_STATE_DATA_DIRTY, &dirty));
        GhosttyRenderStateColors colors{};
        colors.size = sizeof(colors);
        checked(ghostty_render_state_get(render_.get(), GHOSTTY_RENDER_STATE_DATA_COLORS, &colors));
        const auto new_fg = rgb(colors.foreground);
        const auto new_bg = rgb(colors.background);
        const bool colors_changed = new_fg != default_fg_ || new_bg != default_bg_;
        const bool full = render_rows_.size() != rows_ || dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL || colors_changed;
        render_rows_.resize(rows_);
        row_revisions_.resize(rows_);
        if (colors_changed) {
            default_fg_ = new_fg;
            default_bg_ = new_bg;
            resized_ = revision_;
            for (auto& row : render_rows_) {
                row.legacy_valid = false;
                row.runs_valid = false;
            }
        }
        GhosttyRenderStateCursor cursor{};
        cursor.size = sizeof(cursor);
        checked(ghostty_render_state_get(render_.get(), GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor));
        cursor_ = {{"visible", cursor.visible && cursor.viewport_has_value}, {"blink", cursor.blinking},
            {"style", std::to_underlying(cursor.visual_style)},
            {"x", cursor.viewport_has_value ? cursor.viewport_x : 0},
            {"y", cursor.viewport_has_value ? cursor.viewport_y : 0},
            {"color", rgb(colors.cursor_has_value ? colors.cursor : colors.foreground)}};
        UniqueCHandle<GhosttyRenderStateRowIterator, ghostty_render_state_row_iterator_free> rows;
        UniqueCHandle<GhosttyRenderStateRowCells, ghostty_render_state_row_cells_free> cells;
        checked(ghostty_render_state_row_iterator_new(nullptr, out_ptr(rows)));
        checked(ghostty_render_state_row_cells_new(nullptr, out_ptr(cells)));
        auto* raw_rows = rows.get();
        auto* raw_cells = cells.get();
        checked(ghostty_render_state_get(render_.get(), GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &raw_rows));
        std::string text_scratch(64, '\0');
        while (ghostty_render_state_row_iterator_next(raw_rows)) {
            std::int32_t y = 0;
            bool row_dirty = false;
            checked(ghostty_render_state_row_get(raw_rows, GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &y));
            checked(ghostty_render_state_row_get(raw_rows, GHOSTTY_RENDER_STATE_ROW_DATA_DIRTY, &row_dirty));
            if (y < 0 || std::cmp_greater_equal(y, rows_) || (!full && !row_dirty)) continue;
            checked(ghostty_render_state_row_get(raw_rows, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &raw_cells));
            auto& row = render_rows_[static_cast<std::size_t>(y)];
            row.cells.clear();
            if (row.cells.capacity() < cols_) row.cells.reserve(cols_);
            while (ghostty_render_state_row_cells_next(raw_cells)) {
                GhosttyColorRgb fg = colors.foreground;
                GhosttyColorRgb bg = colors.background;
                ghostty_render_state_row_cells_get(raw_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &fg);
                ghostty_render_state_row_cells_get(raw_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &bg);
                GhosttyStyle style{};
                style.size = sizeof(style);
                checked(ghostty_render_state_row_cells_get(raw_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style));
                GhosttyCell raw{};
                GhosttyCellWide wide{};
                checked(ghostty_render_state_row_cells_get(raw_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw));
                checked(ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide));
                if (text_scratch.capacity() < 64) text_scratch.resize(64);
                text_scratch.resize(text_scratch.capacity());
                GhosttyBuffer buffer{as_u8_ptr(text_scratch.data()), text_scratch.size(), 0};
                auto result = ghostty_render_state_row_cells_get(raw_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buffer);
                if (result == GHOSTTY_OUT_OF_SPACE) {
                    text_scratch.resize(buffer.len);
                    buffer.ptr = as_u8_ptr(text_scratch.data());
                    buffer.cap = text_scratch.size();
                    result = ghostty_render_state_row_cells_get(raw_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buffer);
                }
                checked(result);
                if (style.inverse) std::swap(fg, bg);
                const std::uint8_t flags = static_cast<std::uint8_t>(
                    (style.bold ? 1U : 0U) | (style.italic ? 2U : 0U) | (style.underline ? 4U : 0U) |
                    (style.strikethrough ? 8U : 0U) | (style.faint ? 16U : 0U) | (style.blink ? 32U : 0U));
                std::string cell_text;
                if (!style.invisible && buffer.len > 0) {
                    constexpr std::size_t max_cell_grapheme_bytes = 256;
                    if (buffer.len <= max_cell_grapheme_bytes) {
                        cell_text.assign(text_scratch.data(), buffer.len);
                    } else {
                        std::size_t keep = max_cell_grapheme_bytes;
                        while (keep > 0 && (static_cast<unsigned char>(text_scratch[keep]) & 0xc0U) == 0x80U) --keep;
                        if (keep > 0) cell_text.assign(text_scratch.data(), keep);
                        else cell_text = "\xef\xbf\xbd";
                    }
                }
                row.cells.push_back(FrameCell{
                    std::move(cell_text), rgb(fg), rgb(bg), flags,
                    static_cast<std::uint8_t>(std::to_underlying(wide))});
            }
            row.legacy_valid = false;
            row.runs_valid = false;
            row_revisions_[static_cast<std::size_t>(y)] = revision_;
        }
        checked(ghostty_render_state_clean(render_.get()));
        captured_ = revision_;
    }
    Json changed = Json::array();
    std::size_t frame_bytes = 0;
    constexpr std::size_t max_frame_bytes = 32UZ * 1024UZ * 1024UZ;
    const bool full = since == 0 || since < resized_ || since > revision_;
    for (std::size_t row_idx = 0; row_idx < render_rows_.size(); ++row_idx) {
        auto& row = render_rows_.at(row_idx);
        if (!full && row_revisions_.at(row_idx) <= since) continue;
        if (format == FrameFormat::Runs) {
            if (!row.runs_valid) {
                row.runs_json = encode_row_runs(row.cells, default_fg_, default_bg_);
                row.runs_bytes = row.runs_json.dump().size();
                row.runs_valid = true;
            }
            frame_bytes += row.runs_bytes;
            if (frame_bytes > max_frame_bytes) throw std::runtime_error("frame exceeds response budget");
            changed.push_back({{"y", row_idx}, {"runs", row.runs_json}});
        } else {
            if (!row.legacy_valid) {
                row.legacy_json = encode_row_cells(row.cells);
                row.legacy_bytes = row.legacy_json.dump().size();
                row.legacy_valid = true;
            }
            frame_bytes += row.legacy_bytes;
            if (frame_bytes > max_frame_bytes) throw std::runtime_error("frame exceeds response budget");
            changed.push_back({{"y", row_idx}, {"cells", row.legacy_json}});
        }
    }
    Json result = {{"revision", revision_}, {"cols", cols_}, {"rows", rows_}, {"full", full},
        {"lines", std::move(changed)}, {"cursor", cursor_}};
    if (format == FrameFormat::Runs) {
        result["frameFormat"] = "runs";
        result["defaultFg"] = default_fg_;
        result["defaultBg"] = default_bg_;
    }
    return result;
}

void PtySession::scroll(int delta) {
    std::scoped_lock lock(vt_mutex_);
    GhosttyTerminalScrollViewport value{};
    value.tag = GHOSTTY_SCROLL_VIEWPORT_DELTA;
    value.value.delta = delta;
    ghostty_terminal_scroll_viewport(vt_.get(), value);
    ++revision_;
}

} // namespace shellstead
