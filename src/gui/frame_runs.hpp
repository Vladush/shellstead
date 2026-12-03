#pragma once
#include <QMetaType>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <cstdint>

namespace shellstead::gui {

struct RowTextCell {
    int col = 0;
    int span = 1;
    QString text;
    bool asciiRun = false;
    std::uint32_t fg = 0;
    std::uint32_t bg = 0;
    int flags = 0;
    int wide = 0;
};

template <typename OnSpan, typename OnBlank>
inline void visitFrameRow(const QVariantMap& row, int cols, std::uint32_t defaultFg,
                          std::uint32_t defaultBg, OnSpan onSpan, OnBlank onBlank) {
    if (cols <= 0) return;
    const auto runsIt = row.constFind(QStringLiteral("runs"));
    if (runsIt != row.constEnd()) {
        int x = 0;
        const auto runs = runsIt->toList();
        for (const auto& item : runs) {
            if (x >= cols) break;
            const auto run = item.toList();
            if (run.isEmpty()) continue;
            if (run[0].typeId() == QMetaType::QString) {
                const auto text = run[0].toString();
                if (run.size() == 1 || run.size() == 4) {
                    const int len = static_cast<int>(qMin<qsizetype>(text.size(), cols - x));
                    if (len > 0) {
                        const std::uint32_t fg = run.size() == 4 ? run[1].toUInt() : defaultFg;
                        const std::uint32_t bg = run.size() == 4 ? run[2].toUInt() : defaultBg;
                        const int flags = run.size() == 4 ? run[3].toInt() : 0;
                        onSpan(RowTextCell{x, len, text.left(len), true, fg, bg, flags, 0});
                        x += len;
                    }
                } else if (run.size() >= 5) {
                    onSpan(RowTextCell{x, 1, text, false, run[1].toUInt(), run[2].toUInt(),
                                       run[3].toInt(), run[4].toInt()});
                    ++x;
                }
            } else {
                const int count = qMin(run[0].toInt(), cols - x);
                if (count <= 0) continue;
                QString text;
                std::uint32_t fg = defaultFg;
                std::uint32_t bg = defaultBg;
                int flags = 0;
                int wide = 0;
                if (run.size() == 2) {
                    text = run[1].toString();
                } else if (run.size() >= 5) {
                    if (run[1].typeId() == QMetaType::QString) {
                        text = run[1].toString();
                        fg = run[2].toUInt();
                        bg = run[3].toUInt();
                        flags = run[4].toInt();
                        if (run.size() >= 6) wide = run[5].toInt();
                    } else {
                        fg = run[1].toUInt();
                        bg = run[2].toUInt();
                        flags = run[3].toInt();
                        wide = run[4].toInt();
                    }
                }
                onBlank(x, count, text, fg, bg, flags, wide);
                x += count;
            }
        }
        if (x < cols) onBlank(x, cols - x, QString{}, defaultFg, defaultBg, 0, 0);
        return;
    }

    const auto cells = row.value(QStringLiteral("cells")).toList();
    int x = 0;
    const int limit = static_cast<int>(qMin<qsizetype>(cells.size(), cols));
    for (; x < limit; ++x) {
        const auto value = cells[x].toList();
        if (value.size() < 5) continue;
        onSpan(RowTextCell{x, 1, value[0].toString(), false, value[1].toUInt(),
                           value[2].toUInt(), value[3].toInt(), value[4].toInt()});
    }
    if (x < cols) onBlank(x, cols - x, QString{}, defaultFg, defaultBg, 0, 0);
}

} // namespace shellstead::gui

