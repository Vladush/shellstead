#include "bridge.hpp"
#include "terminal_item.hpp"
#include "shellstead/ipc.hpp"
#include "test_support.hpp"
#include <QApplication>
#include <QCoreApplication>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>
#include <QWheelEvent>
#include <array>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace {
using shellstead::Json;
using shellstead::test::require;

class RecordingTerminalItem : public TerminalItem {
public:
    std::vector<int> scrolledRows;
protected:
    void scrollByRows(int rows) override { scrolledRows.push_back(rows); }
};

class HiDpiTerminalItem : public RecordingTerminalItem {
public:
    double dpr = 2.0;
protected:
    [[nodiscard]] double devicePixelRatio() const override { return dpr; }
};

void sendWheel(TerminalItem& item, QPoint pixelDelta, QPoint angleDelta,
               Qt::ScrollPhase phase = Qt::ScrollUpdate,
               Qt::KeyboardModifiers modifiers = Qt::NoModifier,
               QPointF position = QPointF(10, 10)) {
    QWheelEvent event(position, position, pixelDelta, angleDelta,
                      Qt::NoButton, modifiers, phase, false);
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

void testSemanticWheelDispatch(Bridge& bridge) {
    bridge.setSupportsSemanticWheelForTest(true);
    bridge.setCommandCaptureForTest(true);
    const auto commands = [&] { return bridge.capturedCommandsForTest(); };
    const auto clear = [&] { bridge.clearCapturedCommandsForTest(); };

    RecordingTerminalItem item;
    item.setBridge(&bridge);
    item.setPaneId(QStringLiteral("pane-semantic"));
    const int pixelStep = item.cellSize().height();

    item.setViewOnly(true);
    sendWheel(item, QPoint(0, pixelStep), {});
    require(commands().isEmpty(), "viewOnly must not emit shellstead.wheel");
    item.setViewOnly(false);

    sendWheel(item, QPoint(0, pixelStep), {});
    require(item.scrolledRows.empty(), "semantic wheel must not fall back to shellstead.scroll");
    auto queued = commands();
    require(queued.size() == 1, "one semantic wheel command expected");
    auto command = queued.constFirst().toMap();
    auto args = command.value(QStringLiteral("args")).toMap();
    require(command.value(QStringLiteral("name")).toString() == QStringLiteral("shellstead.wheel") &&
            command.value(QStringLiteral("target")).toString() == QStringLiteral("pane-semantic"),
        "semantic wheel must target the leased pane");
    require(args.value(QStringLiteral("rows")).toInt() == -1, "wheel-up must dispatch negative rows");
    require(args.value(QStringLiteral("x")).toDouble() == 10.0 &&
            args.value(QStringLiteral("y")).toDouble() == 10.0 &&
            args.value(QStringLiteral("cellWidth")).toDouble() == item.cellSize().width() &&
            args.value(QStringLiteral("cellHeight")).toDouble() == item.cellSize().height() &&
            args.value(QStringLiteral("mods")).toInt() == 0,
        "semantic wheel must forward device-pixel geometry and modifiers");

    clear();
    sendWheel(item, QPoint(0, -(pixelStep + pixelStep / 2)), {});
    require(commands().constFirst().toMap().value(QStringLiteral("args")).toMap()
                .value(QStringLiteral("rows")).toInt() == 1,
        "wheel-down must dispatch positive rows");

    clear();
    sendWheel(item, QPoint(0, pixelStep), {}, Qt::ScrollUpdate, Qt::ShiftModifier);
    require(commands().constFirst().toMap().value(QStringLiteral("args")).toMap()
                .value(QStringLiteral("mods")).toInt() == 1,
        "Shift must map to bit 1 in the semantic wheel mods");

#ifdef Q_OS_MACOS
    constexpr int ctrlBit = 8, metaBit = 2;
#else
    constexpr int ctrlBit = 2, metaBit = 8;
#endif
    const std::array<std::pair<Qt::KeyboardModifier, int>, 4> modifierTable = {{
        {Qt::ShiftModifier, 1}, {Qt::ControlModifier, ctrlBit},
        {Qt::AltModifier, 4}, {Qt::MetaModifier, metaBit}}};
    for (const auto& [modifier, expected] : modifierTable) {
        clear();
        sendWheel(item, QPoint(0, pixelStep), {}, Qt::ScrollUpdate, modifier);
        require(commands().constFirst().toMap().value(QStringLiteral("args")).toMap()
                    .value(QStringLiteral("mods")).toInt() == expected,
            "semantic wheel modifier table mismatch");
    }
    clear();
    sendWheel(item, QPoint(0, pixelStep), {}, Qt::ScrollUpdate,
              Qt::ControlModifier | Qt::AltModifier);
    require(commands().constFirst().toMap().value(QStringLiteral("args")).toMap()
                .value(QStringLiteral("mods")).toInt() == (ctrlBit | 4),
        "combined semantic wheel modifiers must OR");

    clear();
    HiDpiTerminalItem fractional;
    fractional.dpr = 1.5;
    fractional.setBridge(&bridge);
    fractional.setPaneId(QStringLiteral("pane-fractional"));
    sendWheel(fractional, QPoint(0, fractional.cellSize().height()), {});
    auto fractionalArgs = commands().constFirst().toMap().value(QStringLiteral("args")).toMap();
    require(fractionalArgs.value(QStringLiteral("x")).toDouble() == 15.0 &&
            fractionalArgs.value(QStringLiteral("y")).toDouble() == 15.0 &&
            fractionalArgs.value(QStringLiteral("cellWidth")).toDouble() == fractional.cellSize().width() * 1.5 &&
            fractionalArgs.value(QStringLiteral("cellHeight")).toDouble() == fractional.cellSize().height() * 1.5,
        "fractional DPR geometry must scale exactly");

    clear();
    sendWheel(item, QPoint(0, pixelStep), {}, Qt::ScrollUpdate, Qt::NoModifier, QPointF(-5, -5));
    auto negativeArgs = commands().constFirst().toMap().value(QStringLiteral("args")).toMap();
    require(negativeArgs.value(QStringLiteral("x")).toDouble() == 0.0 &&
            negativeArgs.value(QStringLiteral("y")).toDouble() == 0.0,
        "negative wheel positions must clamp to zero");

    clear();
    HiDpiTerminalItem hugeCell;
    // Force both cell metrics beyond the schema maximum on every platform;
    // Windows font metrics are smaller than Linux's and 30x can stay below 512.
    hugeCell.dpr = 512.0;
    hugeCell.setBridge(&bridge);
    hugeCell.setPaneId(QStringLiteral("pane-huge-cell"));
    sendWheel(hugeCell, QPoint(0, hugeCell.cellSize().height()), {});
    auto hugeArgs = commands().constFirst().toMap().value(QStringLiteral("args")).toMap();
    require(hugeArgs.value(QStringLiteral("cellHeight")).toDouble() == 512.0 &&
            hugeArgs.value(QStringLiteral("cellWidth")).toDouble() <= 512.0,
        "semantic wheel cell metrics must clamp to the schema maximum");

    clear();
    HiDpiTerminalItem hidpi;
    hidpi.setBridge(&bridge);
    hidpi.setPaneId(QStringLiteral("pane-hidpi"));
    sendWheel(hidpi, QPoint(0, hidpi.cellSize().height()), {});
    auto hidpiArgs = commands().constFirst().toMap().value(QStringLiteral("args")).toMap();
    require(hidpiArgs.value(QStringLiteral("x")).toDouble() == 20.0 &&
            hidpiArgs.value(QStringLiteral("y")).toDouble() == 20.0 &&
            hidpiArgs.value(QStringLiteral("cellWidth")).toDouble() == hidpi.cellSize().width() * 2.0 &&
            hidpiArgs.value(QStringLiteral("cellHeight")).toDouble() == hidpi.cellSize().height() * 2.0,
        "semantic wheel must forward device-pixel geometry on HiDPI");

    clear();
    sendWheel(item, {}, QPoint(0, 12000));
    auto chunks = commands();
    require(chunks.size() == 2, "rows beyond +-256 must split into ordered chunks");
    require(chunks.at(0).toMap().value(QStringLiteral("args")).toMap().value(QStringLiteral("rows")).toInt() == -256 &&
            chunks.at(1).toMap().value(QStringLiteral("args")).toMap().value(QStringLiteral("rows")).toInt() == -44,
        "semantic wheel chunk split must preserve the full row delta");
    require(item.scrolledRows.empty(), "chunked semantic wheel must not fall back to scroll");

    clear();
    sendWheel(item, {}, QPoint(0, 120000));
    auto capped = commands();
    require(capped.size() == 8, "per-event row budget must cap at eight 256-row chunks");
    int cappedTotal = 0;
    for (const auto& command : capped) {
        const int rows = command.toMap().value(QStringLiteral("args")).toMap().value(QStringLiteral("rows")).toInt();
        require(rows == -256, "capped semantic wheel chunks must stay within 256 rows");
        cappedTotal += rows;
    }
    require(cappedTotal == -2048, "per-event row cap must preserve the clamped total");

    emit bridge.frameReceived(QStringLiteral("pane-semantic"), makeSampleFrame(1));
    item.selectAllVisible();
    const auto activeSelection = item.selection();
    require(activeSelection.first >= 0 && activeSelection.second >= activeSelection.first,
        "selection fixture must be active before wheel");
    clear();
    sendWheel(item, QPoint(0, pixelStep), {});
    require(item.selection() == QPair<qint64, qint64>{-1, -1},
        "unmodified app-routed wheel must clear local selection");

    item.selectAllVisible();
    const auto shiftSelection = item.selection();
    clear();
    sendWheel(item, QPoint(0, pixelStep), {}, Qt::ScrollUpdate, Qt::ShiftModifier);
    require(item.selection() == shiftSelection,
        "Shift+wheel must preserve local selection");

    bridge.setSupportsSemanticWheelForTest(false);
    item.selectAllVisible();
    const auto legacySelection = item.selection();
    clear();
    sendWheel(item, QPoint(0, pixelStep), {});
    require(commands().isEmpty() && item.scrolledRows == std::vector<int>{-1},
        "legacy fallback must use shellstead.scroll when semantic-wheel is absent");
    require(item.selection() == legacySelection,
        "legacy scroll must preserve local selection");
    bridge.setCommandCaptureForTest(false);
}

void testSemanticWheelWire() {
    QTemporaryDir directory;
    require(directory.isValid(), "wire fixture directory");
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Json> wheels;
    shellstead::ServerOptions options;
    options.socket_path = (directory.path() + "/unused.sock").toStdString();
    options.token_path = (directory.path() + "/token").toStdString();
    options.unix_enabled = false;
    options.tcp_port = std::uint16_t{0};
    shellstead::ControlServer server(options, [&](const Json& request) {
        std::scoped_lock lock(mutex);
        const auto command = request.at("cmd").get<std::string>();
        if (command == "version") return shellstead::success({{"capabilities", Json::array({"semantic-wheel"})}});
        if (command == "shellstead.attach") {
            return shellstead::success({{"client", "lease"}, {"window", "fixture"}, {"protocol", 1}});
        }
        if (command == "shellstead.snapshot") {
            return shellstead::success({{"revision", 1U}, {"window", "fixture"},
                {"tree", {{"workspaces", Json::array()}}}, {"ui", Json::object()},
                {"geometry", Json::object()}, {"windowName", "fixture"}});
        }
        if (command == "shellstead.wheel") {
            wheels.push_back(request);
            changed.notify_all();
            return shellstead::success({{"route", "viewport"}, {"rows", 0}});
        }
        if (command == "shellstead.detach") return shellstead::success();
        return shellstead::success();
    });
    server.start();
    Bridge bridge("tcp://127.0.0.1:" + std::to_string(server.tcp_port()),
                  shellstead::read_token(options.token_path), "window");
    require(QTest::qWaitFor([&] { return bridge.connected() && bridge.supportsSemanticWheel(); }, 5000),
        "wire fixture bootstrap");

    RecordingTerminalItem item;
    item.setBridge(&bridge);
    item.setPaneId(QStringLiteral("pane-wire"));
    sendWheel(item, QPoint(0, item.cellSize().height()), {});
    require(QTest::qWaitFor([&] {
        std::scoped_lock lock(mutex);
        return !wheels.empty();
    }, 5000), "real TerminalItem must put one wheel command on the wire");
    std::vector<Json> captured;
    {
        std::scoped_lock lock(mutex);
        captured = wheels;
    }
    require(captured.size() == 1, "real TerminalItem must put one wheel command on the wire");
    const auto& request = captured.front();
    require(request.at("cmd").get<std::string>() == "shellstead.wheel" &&
            request.at("target").get<std::string>() == "pane-wire", "wire wheel command/target mismatch");
    const auto& args = request.at("args");
    require(args.value("rows", 0) == -1 &&
            args.value("x", 0.0) == 10.0 && args.value("y", 0.0) == 10.0 &&
            args.value("cellWidth", 0.0) == item.cellSize().width() &&
            args.value("cellHeight", 0.0) == item.cellSize().height() &&
            args.value("mods", -1) == 0,
        "wire wheel payload mismatch");
    bridge.setCommandCaptureForTest(false);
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
        testSemanticWheelDispatch(bridge);
        testSemanticWheelWire();
        testFrameDimensionBounds(bridge);
        std::cout << "PASS: TerminalItem destruction, pane rebind, empty pane reset, wheel scrolling, and frame bounds verified\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
