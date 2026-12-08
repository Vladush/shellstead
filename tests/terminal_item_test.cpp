#include "bridge.hpp"
#include "terminal_item.hpp"
#include "test_support.hpp"
#include <QApplication>
#include <QCoreApplication>
#include <QSignalSpy>
#include <QVariantList>
#include <QVariantMap>
#include <QWheelEvent>
#include <iostream>
#include <memory>
#include <vector>

namespace {
using shellstead::test::require;

class RecordingTerminalItem : public TerminalItem {
public:
    std::vector<int> scrolledRows;
protected:
    void scrollByRows(int rows) override { scrolledRows.push_back(rows); }
};

void sendWheel(TerminalItem& item, QPoint pixelDelta, QPoint angleDelta,
               Qt::ScrollPhase phase = Qt::ScrollUpdate) {
    QWheelEvent event(QPointF(10, 10), QPointF(10, 10), pixelDelta, angleDelta,
                      Qt::NoButton, Qt::NoModifier, phase, false);
    QCoreApplication::sendEvent(&item, &event);
    require(event.isAccepted() == !item.viewOnly(),
            "wheel event acceptance should match whether terminal input is enabled");
}

QVariantMap makeSampleFrame(int revision) {
    QVariantList lines;
    constexpr int kRows = 24;
    lines.reserve(kRows);
    for (int row = 0; row < kRows; ++row) {
        QVariantList runs;
        runs.append(QVariant(QVariantList{QStringLiteral("shellstead-row-%1-payload").arg(row)}));
        lines.append(QVariantMap{{QStringLiteral("y"), row}, {QStringLiteral("runs"), runs}});
    }
    return {
        {QStringLiteral("revision"), revision},
        {QStringLiteral("cols"), 80},
        {QStringLiteral("rows"), kRows},
        {QStringLiteral("full"), true},
        {QStringLiteral("defaultFg"), 0xE4E9F2U},
        {QStringLiteral("defaultBg"), 0x10151EU},
        {QStringLiteral("lines"), lines},
        {QStringLiteral("cursor"), QVariantMap{{QStringLiteral("x"), 0}, {QStringLiteral("y"), 0}}},
    };
}

void testDestructionWithFrameReset(Bridge& bridge) {
    for (int iteration = 0; iteration < 64; ++iteration) {
        auto item = std::make_unique<TerminalItem>();
        item->setBridge(&bridge);
        item->setPaneId(QStringLiteral("pane-a"));
        emit bridge.frameReceived(QStringLiteral("pane-a"), makeSampleFrame(1));
        require(item->frame().value(QStringLiteral("revision")).toInt() == 1,
                "TerminalItem should cache received frame before destruction");
        require(bridge.diagnostics().value(QStringLiteral("subscriptions")).toInt() == 1,
                "Bridge should hold one subscription while TerminalItem is alive");

        QSignalSpy resetSpy(&bridge, &Bridge::frameReset);
        item.reset();

        require(resetSpy.count() == 1, "Destroying TerminalItem should emit one frameReset");
        require(resetSpy.constFirst().constFirst().toString() == QStringLiteral("pane-a"),
                "frameReset should name the released pane");
        require(bridge.diagnostics().value(QStringLiteral("subscriptions")).toInt() == 0,
                "Bridge subscription count should return to zero after destruction");
    }
}

void testRebindPaneAndBridge(Bridge& bridge) {
    TerminalItem item;
    QSignalSpy resetSpy(&bridge, &Bridge::frameReset);

    item.setBridge(&bridge);
    item.setPaneId(QStringLiteral("pane-a"));
    emit bridge.frameReceived(QStringLiteral("pane-a"), makeSampleFrame(1));
    require(item.frame().value(QStringLiteral("revision")).toInt() == 1,
            "pane-a frame should be stored before rebind");

    item.setPaneId(QStringLiteral("pane-b"));
    require(resetSpy.count() == 1, "Rebinding paneId should emit frameReset for previous pane");
    require(resetSpy.constFirst().constFirst().toString() == QStringLiteral("pane-a"),
            "paneId rebind frameReset should carry old pane id");
    require(bridge.diagnostics().value(QStringLiteral("subscriptions")).toInt() == 1,
            "paneId rebind should keep one active subscription");
    require(item.paneId() == QStringLiteral("pane-b"), "paneId should update to pane-b");

    emit bridge.frameReceived(QStringLiteral("pane-b"), makeSampleFrame(2));
    require(item.frame().value(QStringLiteral("revision")).toInt() == 2,
            "pane-b frame should be applied after rebind");

    item.setBridge(nullptr);
    require(resetSpy.count() == 2, "Unbinding bridge should emit frameReset for active pane");
    require(resetSpy.at(1).constFirst().toString() == QStringLiteral("pane-b"),
            "Bridge unbind frameReset should name pane-b");
    require(bridge.diagnostics().value(QStringLiteral("subscriptions")).toInt() == 0,
            "Unbinding bridge should leave zero active subscriptions");
}

void testEmptyPaneDestruction(Bridge& bridge) {
    QSignalSpy resetSpy(&bridge, &Bridge::frameReset);
    {
        TerminalItem item;
        item.setBridge(&bridge);
        require(resetSpy.isEmpty(), "Binding bridge with empty paneId must not emit frameReset");
    }
    require(resetSpy.isEmpty(), "Destroying TerminalItem with empty paneId must not emit frameReset");
    require(bridge.diagnostics().value(QStringLiteral("subscriptions")).toInt() == 0,
            "Empty paneId should not leave any bridge subscriptions");
}

void testWheelScrollHandling(Bridge& bridge) {
    RecordingTerminalItem item;
    item.setBridge(&bridge);
    item.setPaneId(QStringLiteral("pane-wheel"));

    item.setViewOnly(true);
    sendWheel(item, QPoint(0, 12), {});
    require(item.scrolledRows.empty(), "viewOnly TerminalItem must not dispatch scroll commands");

    item.setViewOnly(false);
    const int pixelStep = item.cellSize().height();
    const int firstHalf = pixelStep / 2;
    const int secondHalf = pixelStep - firstHalf;
    sendWheel(item, QPoint(0, firstHalf), {});
    require(item.scrolledRows.empty(), "fractional pixel deltas should accumulate without dispatch");
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows == std::vector<int>{-1}, "accumulated pixel deltas should dispatch one upward row");

    sendWheel(item, {}, QPoint(0, 20));
    sendWheel(item, {}, QPoint(0, 20));
    require(item.scrolledRows == std::vector<int>({-1, -1}), "angle deltas should accumulate and dispatch rows");

    sendWheel(item, QPoint(0, firstHalf), {});
    sendWheel(item, {}, QPoint(0, 20)); // Switching units discards the pixel remainder.
    require(item.scrolledRows.size() == 2, "switching delta units must discard the previous remainder");
    sendWheel(item, {}, QPoint(0, 20));
    require(item.scrolledRows.back() == -1, "angle accumulation should continue after switching units");

    sendWheel(item, QPoint(0, firstHalf), {}, Qt::ScrollUpdate);
    sendWheel(item, {}, {}, Qt::ScrollEnd);
    sendWheel(item, QPoint(0, secondHalf), {}, Qt::ScrollUpdate);
    require(item.scrolledRows.size() == 3, "ScrollEnd must discard a partial pixel remainder");

    item.setPaneId(QStringLiteral("pane-other"));
    sendWheel(item, QPoint(0, firstHalf), {});
    require(item.scrolledRows.size() == 3, "pane changes must discard a partial scroll remainder");
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.back() == -1, "new pane should accumulate its own scroll deltas");

    sendWheel(item, QPoint(0, firstHalf), {});
    item.setViewOnly(true);
    item.setViewOnly(false);
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.size() == 4, "viewOnly transitions must discard partial remainders");

    sendWheel(item, QPoint(0, firstHalf), {}); // Complete the post-transition remainder.
    sendWheel(item, QPoint(0, firstHalf), {});
    item.setBridge(nullptr);
    item.setBridge(&bridge);
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.size() == 5, "bridge changes must discard partial remainders");
    sendWheel(item, QPoint(0, firstHalf), {});
    require(item.scrolledRows.size() == 6, "rebound bridge should receive fresh scroll accumulation");

    sendWheel(item, QPoint(0, firstHalf), {});
    emit bridge.frameReset(QStringLiteral("unrelated-pane"));
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.size() == 7 && item.scrolledRows.back() == -1,
            "unrelated frameReset must preserve active pixel remainder");

    emit bridge.frameReset(QStringLiteral("pane-other"));
    sendWheel(item, QPoint(0, firstHalf), {});
    emit bridge.frameReset(QStringLiteral("pane-other"));
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.size() == 7, "frame resets must discard partial remainders");

    // Downward scrolling (negative deltas -> positive rows) & multi-row remainder preservation.
    sendWheel(item, QPoint(0, -(pixelStep + firstHalf)), {});
    require(item.scrolledRows.size() == 8 && item.scrolledRows.back() == 1,
            "downward pixel delta exceeding one cell should dispatch +1 row");
    sendWheel(item, QPoint(0, -secondHalf), {});
    require(item.scrolledRows.size() == 9 && item.scrolledRows.back() == 1,
            "preserved downward pixel remainder should complete the next row");
    sendWheel(item, {}, QPoint(0, -120));
    require(item.scrolledRows.size() == 10 && item.scrolledRows.back() == 3,
            "downward angle delta -120 should dispatch +3 rows");

    // Direction reversals discard opposite-sign partial remainders.
    sendWheel(item, QPoint(0, firstHalf), {});
    sendWheel(item, QPoint(0, -firstHalf), {});
    sendWheel(item, QPoint(0, -secondHalf), {});
    require(item.scrolledRows.size() == 11 && item.scrolledRows.back() == 1,
            "pixel direction reversal should reset opposite-sign remainder");
    sendWheel(item, {}, QPoint(0, 20));
    sendWheel(item, {}, QPoint(0, -20));
    sendWheel(item, {}, QPoint(0, -20));
    require(item.scrolledRows.size() == 12 && item.scrolledRows.back() == 1,
            "angle direction reversal should reset opposite-sign remainder");

    // Qt::ScrollBegin resets any prior partial remainder.
    sendWheel(item, QPoint(0, firstHalf), {});
    sendWheel(item, QPoint(0, firstHalf), {}, Qt::ScrollBegin);
    require(item.scrolledRows.size() == 12, "ScrollBegin must clear prior partial remainder");
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.size() == 13 && item.scrolledRows.back() == -1,
            "ScrollBegin remainder should complete on the next delta");

    // Horizontal pixelDelta with small vertical angleDelta must stay in pixel mode and preserve pixel remainder.
    sendWheel(item, QPoint(0, firstHalf), {});
    sendWheel(item, QPoint(5, 0), QPoint(15, 20));
    require(item.scrolledRows.size() == 13, "horizontal pixelDelta must not trigger vertical angle fallback");
    sendWheel(item, QPoint(0, secondHalf), {});
    require(item.scrolledRows.size() == 14 && item.scrolledRows.back() == -1,
            "horizontal pixelDelta must preserve partial vertical pixel remainder");

    // Font size changes alter cellSize_.height() and discard partial pixel remainders.
    sendWheel(item, QPoint(0, pixelStep - 1), {});
    item.setFontSize(22);
    const int largerStep = item.cellSize().height();
    require(largerStep > pixelStep, "increasing fontSize should increase cell height");
    sendWheel(item, QPoint(0, largerStep - 1), {});
    require(item.scrolledRows.size() == 14, "setFontSize must discard partial scroll remainders");
    sendWheel(item, QPoint(0, 1), {});
    require(item.scrolledRows.size() == 15 && item.scrolledRows.back() == -1,
            "new fontSize step should complete cleanly after remainder reset");
}

void testFrameDimensionBounds(Bridge& bridge) {
    TerminalItem item;
    item.setBridge(&bridge);
    item.setPaneId(QStringLiteral("pane-bounds"));
    require(item.cellSize().width() >= 1 && item.cellSize().height() >= 1,
            "TerminalItem cellSize must stay positive");

    emit bridge.frameReceived(QStringLiteral("pane-bounds"), makeSampleFrame(1));
    require(item.frame().value(QStringLiteral("revision")).toInt() == 1, "baseline frame applied");

    QVariantMap negativeRows = makeSampleFrame(2);
    negativeRows[QStringLiteral("rows")] = -5;
    emit bridge.frameReceived(QStringLiteral("pane-bounds"), negativeRows);
    require(item.frame().value(QStringLiteral("revision")).toInt() == 2 &&
                item.frame().value(QStringLiteral("lines")).toList().isEmpty(),
            "negative row count must clamp safely to zero");

    QVariantMap hugeGrid = makeSampleFrame(3);
    hugeGrid[QStringLiteral("cols")] = 5000;
    hugeGrid[QStringLiteral("rows")] = 5000;
    emit bridge.frameReceived(QStringLiteral("pane-bounds"), hugeGrid);
    require(item.frame().value(QStringLiteral("revision")).toInt() == 2,
            "oversized grid frame must be ignored without huge allocation");
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        Bridge bridge("tcp://127.0.0.1:1", {}, "window");
        testDestructionWithFrameReset(bridge);
        testRebindPaneAndBridge(bridge);
        testEmptyPaneDestruction(bridge);
        testWheelScrollHandling(bridge);
        testFrameDimensionBounds(bridge);
        std::cout << "PASS: TerminalItem destruction, pane rebind, empty pane reset, wheel scrolling, and frame bounds verified\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
