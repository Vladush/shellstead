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

namespace {
using shellstead::test::require;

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
    TerminalItem item;
    item.setBridge(&bridge);
    item.setPaneId(QStringLiteral("pane-wheel"));

    item.setViewOnly(true);
    QWheelEvent viewOnlyWheel(QPointF(10, 10), QPointF(10, 10), QPoint(0, 12), QPoint(0, 0),
                              Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
    QCoreApplication::sendEvent(&item, &viewOnlyWheel);
    require(!viewOnlyWheel.isAccepted(), "viewOnly TerminalItem must ignore wheel events for parent scrolling");

    item.setViewOnly(false);
    QWheelEvent pixelWheel(QPointF(10, 10), QPointF(10, 10), QPoint(0, 10), QPoint(0, 0),
                           Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
    QCoreApplication::sendEvent(&item, &pixelWheel);
    require(pixelWheel.isAccepted(), "interactive TerminalItem should accept pixelDelta wheel events");

    QWheelEvent smallAngleWheel(QPointF(10, 10), QPointF(10, 10), QPoint(0, 0), QPoint(0, 20),
                                Qt::NoButton, Qt::NoModifier, Qt::ScrollEnd, false);
    QCoreApplication::sendEvent(&item, &smallAngleWheel);
    require(smallAngleWheel.isAccepted(), "interactive TerminalItem should accept angleDelta wheel events");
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
        std::cout << "PASS: TerminalItem destruction, pane rebind, and empty pane reset verified\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
