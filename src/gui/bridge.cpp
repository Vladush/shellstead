#include "bridge.hpp"
#include "gui_layout_store.hpp"
#include "shellstead/ipc.hpp"
#include "shellstead/protocol_schema.hpp"
#include <QAction>
#include <QCursor>
#include <QGuiApplication>
#include <QIcon>
#include <QMenu>
#include <QMetaType>
#include <QScreen>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QUrl>
#include <QWindow>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <limits>
#include <numeric>
#include <ranges>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#include <unordered_set>
#include <utility>

using shellstead::Json;
namespace {
struct RpcAppError final : std::runtime_error {
    using std::runtime_error::runtime_error;
};
bool isTransientTerminalCommand(std::string_view name) noexcept {
    return name == "shellstead.input" || name == "shellstead.key" ||
           name == "shellstead.paste" || name == "shellstead.scroll" ||
           name == "shellstead.wheel" || name == "shellstead.resize";
}
bool mergeableWheel(const Json& previous, const Json& next) {
    if (previous.value("cmd", std::string{}) != "shellstead.wheel" ||
        next.value("cmd", std::string{}) != "shellstead.wheel") return false;
    if (previous.value("target", std::string{}) != next.value("target", std::string{})) return false;
    if (!previous.contains("args") || !previous.at("args").is_object() ||
        !next.contains("args") || !next.at("args").is_object()) return false;
    const auto& a = previous.at("args");
    const auto& b = next.at("args");
    auto rowsOf = [](const Json& args, std::int64_t& rows) {
        if (!args.contains("rows")) return false;
        const auto& value = args.at("rows");
        if (value.is_number_unsigned()) {
            const auto raw = value.get<std::uint64_t>();
            if (raw > 256) return false;
            rows = static_cast<std::int64_t>(raw);
            return true;
        }
        if (!value.is_number_integer()) return false;
        rows = value.get<std::int64_t>();
        return rows >= -256 && rows <= 256;
    };
    std::int64_t rowsA = 0, rowsB = 0;
    if (!rowsOf(a, rowsA) || !rowsOf(b, rowsB)) return false;
    if (rowsA == 0 || rowsB == 0 || (rowsA > 0) != (rowsB > 0)) return false;
    const auto total = rowsA + rowsB;
    if (total < -256 || total > 256) return false;
    auto modsOf = [](const Json& args, int& mods) {
        if (!args.contains("mods")) { mods = 0; return true; }
        const auto& value = args.at("mods");
        if (value.is_number_unsigned()) {
            const auto raw = value.get<std::uint64_t>();
            if (raw > 63) return false;
            mods = static_cast<int>(raw);
            return true;
        }
        if (!value.is_number_integer()) return false;
        const auto raw = value.get<std::int64_t>();
        if (raw < 0 || raw > 63) return false;
        mods = static_cast<int>(raw);
        return true;
    };
    int modsA = 0, modsB = 0;
    if (!modsOf(a, modsA) || !modsOf(b, modsB) || modsA != modsB) return false;
    constexpr std::array<const char*, 4> geometry{"x", "y", "cellWidth", "cellHeight"};
    const auto geometryCount = [&](const Json& args) {
        return std::ranges::count_if(geometry, [&](const char* key) { return args.contains(key); });
    };
    const auto countA = geometryCount(a);
    const auto countB = geometryCount(b);
    if (countA != countB) return false;
    if (countA == 0) return true; // geometry-free wheel commands may coalesce
    if (countA != 4) return false;
    auto finiteNumber = [](const Json& args, const char* key, double& value) {
        if (!args.contains(key) || !args.at(key).is_number()) return false;
        value = args.at(key).get<double>();
        return std::isfinite(value);
    };
    double xA = 0, yA = 0, cellWidthA = 0, cellHeightA = 0;
    double xB = 0, yB = 0, cellWidthB = 0, cellHeightB = 0;
    if (!finiteNumber(a, "x", xA) || !finiteNumber(a, "y", yA) ||
        !finiteNumber(a, "cellWidth", cellWidthA) || !finiteNumber(a, "cellHeight", cellHeightA) ||
        !finiteNumber(b, "x", xB) || !finiteNumber(b, "y", yB) ||
        !finiteNumber(b, "cellWidth", cellWidthB) || !finiteNumber(b, "cellHeight", cellHeightB)) return false;
    if (xA < 0 || yA < 0 || xB < 0 || yB < 0 ||
        cellWidthA <= 0 || cellHeightA <= 0 || cellWidthB <= 0 || cellHeightB <= 0) return false;
    if (cellWidthA != cellWidthB || cellHeightA != cellHeightB) return false;
    const auto cellX = [](double x, double cellWidth) { return std::floor(x / cellWidth); };
    const auto cellY = [](double y, double cellHeight) { return std::floor(y / cellHeight); };
    return cellX(xA, cellWidthA) == cellX(xB, cellWidthB) &&
        cellY(yA, cellHeightA) == cellY(yB, cellHeightB);
}
QVariant toVariant(const Json& value) {
    switch (value.type()) {
    case Json::value_t::null:
        return {};
    case Json::value_t::boolean:
        return QVariant(value.get<bool>());
    case Json::value_t::number_integer:
        return QVariant(static_cast<qlonglong>(value.get<std::int64_t>()));
    case Json::value_t::number_unsigned:
        return QVariant(static_cast<qulonglong>(value.get<std::uint64_t>()));
    case Json::value_t::number_float:
        return QVariant(value.get<double>());
    case Json::value_t::string:
        return QVariant(QString::fromStdString(value.get_ref<const std::string&>()));
    case Json::value_t::array: {
        QVariantList list;
        list.reserve(static_cast<qsizetype>(value.size()));
        for (const auto& item : value) list.append(toVariant(item));
        return list;
    }
    case Json::value_t::object: {
        QVariantMap map;
        for (auto it = value.begin(); it != value.end(); ++it)
            map.insert(QString::fromStdString(it.key()), toVariant(it.value()));
        return map;
    }
    default:
        return {};
    }
}
QVariantMap variant(const Json& j) { return j.is_object() ? toVariant(j).toMap() : QVariantMap{}; }
Json fromVariant(const QVariant& value) {
    if (!value.isValid() || value.isNull()) return Json(nullptr);
    switch (value.typeId()) {
    case QMetaType::Bool:
        return value.toBool();
    case QMetaType::Int:
    case QMetaType::Short:
        return value.toInt();
    case QMetaType::UInt:
    case QMetaType::UShort:
        return value.toUInt();
    case QMetaType::Long:
    case QMetaType::LongLong:
        return static_cast<std::int64_t>(value.toLongLong());
    case QMetaType::ULong:
    case QMetaType::ULongLong:
        return static_cast<std::uint64_t>(value.toULongLong());
    case QMetaType::Float:
    case QMetaType::Double: {
        const double number = value.toDouble();
        return std::isfinite(number) ? Json(number) : Json(nullptr);
    }
    case QMetaType::QString:
        return value.toString().toStdString();
    case QMetaType::QStringList: {
        Json array = Json::array();
        const auto items = value.toStringList();
        for (const auto& item : items) array.push_back(item.toStdString());
        return array;
    }
    case QMetaType::QVariantList: {
        Json array = Json::array();
        const auto items = value.toList();
        for (const auto& item : items) array.push_back(fromVariant(item));
        return array;
    }
    case QMetaType::QVariantMap: {
        Json object = Json::object();
        const auto map = value.toMap();
        for (auto it = map.cbegin(); it != map.cend(); ++it) object[it.key().toStdString()] = fromVariant(it.value());
        return object;
    }
    case QMetaType::QVariantHash: {
        Json object = Json::object();
        const auto hash = value.toHash();
        for (auto it = hash.cbegin(); it != hash.cend(); ++it) object[it.key().toStdString()] = fromVariant(it.value());
        return object;
    }
    default:
        if (value.canConvert<QString>()) return value.toString().toStdString();
        return Json(nullptr);
    }
}
Json json(const QVariantMap& value) {
    Json object = Json::object();
    for (auto it = value.cbegin(); it != value.cend(); ++it) object[it.key().toStdString()] = fromVariant(it.value());
    return object;
}
const std::unordered_set<std::string>& windowScopedCommands() {
    static const std::unordered_set<std::string> commands = [] {
        std::unordered_set<std::string> set;
        const auto& registry = shellstead::command_registry().at("commands");
        for (auto it = registry.begin(); it != registry.end(); ++it) {
            if (!it.value().at("args").contains("window")) continue;
            set.insert(it.key());
            for (const auto& alias : it.value().value("aliases", Json::array())) {
                set.insert(alias.get_ref<const std::string&>());
            }
        }
        return set;
    }();
    return commands;
}
qsizetype jsonEncodedBytes(const Json& value) noexcept {
    switch (value.type()) {
    case Json::value_t::null:
        return 4;
    case Json::value_t::boolean:
        return value.get<bool>() ? 4 : 5;
    case Json::value_t::number_integer: {
        std::int64_t n = value.get<std::int64_t>();
        qsizetype digits = n < 0 ? 1 : 0;
        std::uint64_t u = n < 0 ? static_cast<std::uint64_t>(-(n + 1)) + 1ULL : static_cast<std::uint64_t>(n);
        ++digits;
        while (u >= 10ULL) { ++digits; u /= 10ULL; }
        return digits;
    }
    case Json::value_t::number_unsigned: {
        std::uint64_t u = value.get<std::uint64_t>();
        qsizetype digits = 0;
        ++digits;
        while (u >= 10ULL) { ++digits; u /= 10ULL; }
        return digits;
    }
    case Json::value_t::number_float:
        return 12;
    case Json::value_t::string:
        return static_cast<qsizetype>(value.get_ref<const std::string&>().size()) + 2;
    case Json::value_t::array:
        return std::ranges::fold_left(
            value, static_cast<qsizetype>(2) + (value.empty() ? 0 : static_cast<qsizetype>(value.size()) - 1),
            [](qsizetype acc, const Json& item) { return acc + jsonEncodedBytes(item); });
    case Json::value_t::object: {
        qsizetype total = 2;
        if (!value.empty()) total += static_cast<qsizetype>(value.size()) - 1;
        for (auto it = value.begin(); it != value.end(); ++it)
            total += static_cast<qsizetype>(it.key().size()) + 3 + jsonEncodedBytes(it.value());
        return total;
    }
    default:
        return 4;
    }
}
QVariantMap defaultQuickPrefs() {
    return {
        {QStringLiteral("widthPercent"), 90},
        {QStringLiteral("heightPercent"), 48},
        {QStringLiteral("align"), QStringLiteral("center")},
        {QStringLiteral("pinned"), false},
        {QStringLiteral("autoHideOnBlur"), true},
        {QStringLiteral("followCursorScreen"), true},
        {QStringLiteral("closeToTray"), false},
        {QStringLiteral("hotkey"), QStringLiteral("Ctrl+`")},
    };
}
}
Bridge::Bridge(std::string endpoint, std::string token, std::string window,
               bool webengineEnabled, QString webOverlayUrl,
               QString webengineStatus, QString webengineVersion,
               bool webengineVersionMismatch, bool webengineFailed,
               QString guiLayoutPath, std::string readyFile, std::string tokenFile,
               QObject* parent)
    : QObject(parent), endpoint_(std::move(endpoint)), token_(std::move(token)), window_(std::move(window)),
      platform_(QGuiApplication::platformName().toStdString()),
      readyFile_(std::move(readyFile)),
      tokenFile_(std::move(tokenFile)),
      quickPrefs_(defaultQuickPrefs()),
      webOverlayUrl_(std::move(webOverlayUrl)),
      webengineStatus_(webengineStatus.isEmpty()
                           ? (webengineEnabled ? QStringLiteral("Loaded") : QStringLiteral("Unavailable"))
                           : std::move(webengineStatus)),
      webengineVersion_(std::move(webengineVersion)),
      guiLayoutPath_(std::move(guiLayoutPath)),
      webengineEnabled_(webengineEnabled),
      webengineVersionMismatch_(webengineVersionMismatch),
      webengineFailed_(webengineFailed),
      animationsEnabled_(qEnvironmentVariableIntValue("SHELLSTEAD_NO_ANIMATIONS") <= 0 &&
                         platform_ != "offscreen") {
    trayMenu_ = std::make_unique<QMenu>();
    auto* showAction = trayMenu_->addAction(QStringLiteral("Show Window"));
    auto* quickAction = trayMenu_->addAction(QStringLiteral("Toggle Quick Terminal"));
    trayMenu_->addSeparator();
    auto* quitAction = trayMenu_->addAction(QStringLiteral("Quit Window (Keep Sessions)"));
    quitAction->setMenuRole(QAction::QuitRole);
    auto* shutdownAction = trayMenu_->addAction(QStringLiteral("Stop Daemon && Exit"));
    connect(showAction, &QAction::triggered, this, &Bridge::windowActivationRequested);
    connect(quickAction, &QAction::triggered, this, &Bridge::toggleQuick);
    connect(quitAction, &QAction::triggered, this, &Bridge::quit);
    connect(shutdownAction, &QAction::triggered, this, &Bridge::shutdownAndQuit);
    tray_ = std::make_unique<QSystemTrayIcon>(QIcon(":/packaging/linux/io.github.vladush.Shellstead.svg"), this);
    tray_->setToolTip("Shellstead");
    connect(tray_.get(), &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) emit windowActivationRequested();
    });
    tray_->setContextMenu(trayMenu_.get());
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        tray_->show();
        trayAvailable_ = true;
    } else {
        trayRetryTimer_ = std::make_unique<QTimer>();
        trayRetryTimer_->setInterval(2000);
        connect(trayRetryTimer_.get(), &QTimer::timeout, this, [this] {
            if (QSystemTrayIcon::isSystemTrayAvailable()) {
                if (tray_) tray_->show();
                trayRetryTimer_->stop();
                if (!trayAvailable_) {
                    trayAvailable_ = true;
                    emit trayAvailableChanged();
                }
                return;
            }
            if (++trayRetryCount_ >= trayMaxRetries_) {
                trayRetryTimer_->stop();
            }
        });
        trayRetryTimer_->start();
    }
    metadataCoalesceTimer_ = std::make_unique<QTimer>(this);
    metadataCoalesceTimer_->setSingleShot(true);
    metadataCoalesceTimer_->setInterval(16);
    connect(metadataCoalesceTimer_.get(), &QTimer::timeout, this, [this] {
        lastMetadataEmit_ = std::chrono::steady_clock::now();
        emit stateChanged();
    });
    worker_ = std::jthread([this](std::stop_token stop) { loop(stop); });
    commandWorker_ = std::jthread([this](std::stop_token stop) { commandLoop(stop); });
}
Bridge::~Bridge() {
    if (metadataCoalesceTimer_) {
        metadataCoalesceTimer_->stop();
        metadataCoalesceTimer_.reset();
    }
    if (trayRetryTimer_) {
        trayRetryTimer_->stop();
        trayRetryTimer_.reset();
    }
    commandWorker_.request_stop();
    worker_.request_stop();
    commandCv_.notify_all();
    if (commandWorker_.joinable()) commandWorker_.join();
    if (worker_.joinable()) worker_.join();
    if (tray_) {
        tray_->hide();
        tray_->setContextMenu(nullptr);
        tray_.reset();
    }
    trayMenu_.reset();
}
void Bridge::command(const QString& name, const QVariantMap& args, const QString& target) {
    const auto cmdName = name.toStdString();
    const bool isShutdown = (cmdName == "shellstead.shutdown");
    Json payload = {{"cmd", cmdName}, {"target", target.toStdString()}, {"args", json(args)}};
    {
        std::scoped_lock lock(mutex_);
        if (captureCommands_.load()) {
            capturedCommands_.push_back(QVariantMap{{QStringLiteral("name"), name},
                {QStringLiteral("target"), target}, {QStringLiteral("args"), args}});
            return;
        }
        if (!connected_.load() && !isShutdown && isTransientTerminalCommand(cmdName)) return;
        if (isShutdown) {
            commands_.push_front(std::move(payload));
            commandCv_.notify_one();
            return;
        }
        if (cmdName == "shellstead.resize" && !commands_.empty() &&
            commands_.back().value("cmd", std::string{}) == "shellstead.resize" &&
            commands_.back().value("target", std::string{}) == payload.value("target", std::string{})) {
            commands_.back() = std::move(payload);
            commandCv_.notify_one();
            return;
        }
        if (cmdName == "shellstead.scroll" && !commands_.empty() &&
            commands_.back().value("cmd", std::string{}) == "shellstead.scroll" &&
            commands_.back().value("target", std::string{}) == payload.value("target", std::string{})) {
            const auto prevRows = commands_.back().at("args").value("rows", std::int64_t{0});
            const auto nextRows = payload.at("args").value("rows", std::int64_t{0});
            const auto total = std::clamp<std::int64_t>(
                prevRows + nextRows,
                std::numeric_limits<int>::min(),
                std::numeric_limits<int>::max());
            if (total == 0) commands_.pop_back();
            else commands_.back()["args"]["rows"] = static_cast<int>(total);
            commandCv_.notify_one();
            return;
        }
        if (cmdName == "shellstead.wheel" && !commands_.empty() && mergeableWheel(commands_.back(), payload)) {
            const auto total = commands_.back().at("args").value("rows", std::int64_t{0}) +
                payload.at("args").value("rows", std::int64_t{0});
            commands_.back()["args"]["rows"] = static_cast<int>(total);
            commandCv_.notify_one();
            return;
        }
        if (commands_.size() < 256) {
            commands_.push_back(std::move(payload));
            commandCv_.notify_one();
            return;
        }
    }
    failure("Input queue is full");
}
QVariantList Bridge::capturedCommandsForTest() const {
    std::scoped_lock lock(mutex_);
    return capturedCommands_;
}
void Bridge::clearCapturedCommandsForTest() {
    std::scoped_lock lock(mutex_);
    capturedCommands_.clear();
}
void Bridge::answer(const QString& id, const QString& choice, const QString& text, bool cancel) {
    command("shellstead.answer", {{"id", choice}, {"text", text}, {"cancel", cancel}}, id);
}
QString Bridge::fileUrl(const QString& path) const { return QUrl::fromLocalFile(path).toString(); }
QVariantMap Bridge::loadGuiLayout() const {
    return shellstead::load_gui_layout(guiLayoutPath_);
}
void Bridge::saveGuiLayout(const QVariantMap& state) {
    if (guiLayoutPath_.isEmpty()) return;
    shellstead::save_gui_layout(guiLayoutPath_, state);
}
QString Bridge::formatUnreadBadge(int count) {
    if (count <= 0) return {};
    if (count > 9) return QStringLiteral("9+");
    return QString::number(count);
}
QString Bridge::agentChipText(const QVariantMap& session, const QString& titleMode) {
    if (titleMode == QStringLiteral("name-only")) return {};
    const auto surfaces = session.value(QStringLiteral("surfaces")).toList();
    QString focusedKind = QStringLiteral("primary");
    if (session.value(QStringLiteral("scratch")).toBool()) {
        focusedKind = QStringLiteral("scratch");
    } else if (session.value(QStringLiteral("split")).toBool() &&
               session.value(QStringLiteral("splitFocused")).toBool()) {
        focusedKind = QStringLiteral("right");
    }
    auto chipFromAgent = [](const QVariantMap& agent) -> QString {
        const QString role = agent.value(QStringLiteral("role")).toString().trimmed();
        if (!role.isEmpty()) return role;
        const QString harness = agent.value(QStringLiteral("harness")).toString().trimmed();
        const QString model = agent.value(QStringLiteral("model")).toString().trimmed();
        if (!harness.isEmpty() && !model.isEmpty()) return harness + QStringLiteral("·") + model;
        if (!harness.isEmpty()) return harness;
        if (!model.isEmpty()) return model;
        return {};
    };
    QString fallback;
    for (const QVariant& item : surfaces) {
        const QVariantMap surface = item.toMap();
        const QVariantMap agent = surface.value(QStringLiteral("agent")).toMap();
        if (agent.isEmpty()) continue;
        const QString text = chipFromAgent(agent);
        if (text.isEmpty()) continue;
        const QString kind = surface.value(QStringLiteral("kind")).toString();
        const QString role = surface.value(QStringLiteral("role")).toString();
        if (kind == focusedKind || role == focusedKind || surface.value(QStringLiteral("active")).toBool()) {
            return text;
        }
        if (fallback.isEmpty()) fallback = text;
    }
    return fallback;
}
bool Bridge::isSessionExited(const QVariantMap& session) {
    const auto surfaces = session.value(QStringLiteral("surfaces")).toList();
    if (surfaces.isEmpty()) return false;
    bool sawVisible = false;
    bool allVisibleExited = true;
    for (const QVariant& item : surfaces) {
        const QVariantMap surface = item.toMap();
        if (!surface.value(QStringLiteral("visible"), true).toBool()) continue;
        sawVisible = true;
        if (!surface.value(QStringLiteral("exited")).toBool()) {
            allVisibleExited = false;
            break;
        }
    }
    if (sawVisible) return allVisibleExited;
    return surfaces.first().toMap().value(QStringLiteral("exited")).toBool();
}
int Bridge::sessionUnreadCount(const QVariantMap& session) {
    return std::max(0, session.value(QStringLiteral("unreadMessages")).toInt());
}
QString Bridge::quickShortcutDisplay() const {
    if (!quickShortcutDisplay_.isEmpty()) return quickShortcutDisplay_;
    const QString fallback = quickPrefs_.value(QStringLiteral("hotkey")).toString();
    return fallback.isEmpty() ? QStringLiteral("Ctrl+`") : fallback;
}
void Bridge::setAnimationsEnabled(bool enabled) {
    if (animationsEnabled_ == enabled) return;
    animationsEnabled_ = enabled;
    emit animationsEnabledChanged();
}
void Bridge::setQuickShortcutDisplay(const QString& display) {
    const QString prev = quickShortcutDisplay();
    quickShortcutDisplay_ = display;
    if (quickShortcutDisplay() != prev) emit quickShortcutChanged();
}
void Bridge::setCanConfigureGlobalShortcut(bool canConfigure) {
    if (canConfigureGlobalShortcut_ == canConfigure) return;
    canConfigureGlobalShortcut_ = canConfigure;
    emit quickShortcutChanged();
}
void Bridge::setGlobalShortcutActive(bool active) {
    if (globalShortcutActive_ == active) return;
    globalShortcutActive_ = active;
    emit quickShortcutChanged();
}
void Bridge::setLayerShellActive(bool active) {
    if (layerShellActive_ == active) return;
    layerShellActive_ = active;
    emit layerShellActiveChanged();
}
void Bridge::toggleQuick() { command("quick", {{"mode", "toggle"}}); }
void Bridge::updateQuickPrefs(const QVariantMap& patch) {
    command(QStringLiteral("quick.prefs"), patch);
}
void Bridge::promoteQuick(const QString& name, const QString& workspace) {
    QVariantMap args;
    if (!name.isEmpty()) args.insert(QStringLiteral("name"), name);
    if (!workspace.isEmpty()) args.insert(QStringLiteral("workspace"), workspace);
    command(QStringLiteral("quick.promote"), args);
}
void Bridge::closeQuick() { command(QStringLiteral("quick.close"), {}); }
void Bridge::requestWindowActivation() { emit windowActivationRequested(); }
void Bridge::requestConfigureGlobalShortcut() { emit configureGlobalShortcutRequested(); }
void Bridge::positionQuickWindow(QObject* windowObj, int widthPercent, int heightPercent,
                                 const QString& align, bool followCursorScreen) const {
    auto* window = qobject_cast<QWindow*>(windowObj);
    if (!window) return;
    const int clampedW = std::clamp(widthPercent, 40, 100);
    const int clampedH = std::clamp(heightPercent, 20, 90);
    auto computeSize = [clampedW, clampedH](const QRect& avail) -> QSize {
        if (avail.width() <= 0 || avail.height() <= 0) return {};
        const int minW = std::min(480, avail.width());
        const int minH = std::min(220, avail.height());
        const int w = std::clamp(static_cast<int>(std::lround(avail.width() * clampedW / 100.0)), minW, avail.width());
        const int h = std::clamp(static_cast<int>(std::lround(avail.height() * clampedH / 100.0)), minH, avail.height());
        return {w, h};
    };
    if (!supportsWindowPositioning()) {
        QScreen* target = window->screen();
        if (!target) target = QGuiApplication::primaryScreen();
        if (!target) return;
        const QSize size = computeSize(target->availableGeometry());
        if (size.isValid()) window->resize(size);
        return;
    }
    QScreen* target = followCursorScreen ? QGuiApplication::screenAt(QCursor::pos()) : nullptr;
    if (!target) target = window->screen();
    if (!target) target = QGuiApplication::primaryScreen();
    if (!target) return;
    if (window->screen() != target) window->setScreen(target);
    const QRect avail = target->availableGeometry();
    const QSize size = computeSize(avail);
    if (!size.isValid()) return;
    int x = avail.x() + (avail.width() - size.width()) / 2;
    if (align == QStringLiteral("left")) {
        x = avail.x();
    } else if (align == QStringLiteral("right")) {
        x = avail.x() + avail.width() - size.width();
    }
    window->setGeometry(x, avail.y(), size.width(), size.height());
}
void Bridge::quit() { emit windowClosedRequested(); }
void Bridge::shutdownAndQuit() {
    if (shuttingDown_) { emit windowClosedRequested(); return; }
    shuttingDown_ = true;
    if (!connected_) { emit windowClosedRequested(); return; }
    command(QStringLiteral("shellstead.shutdown"), {});
    QTimer::singleShot(2000, this, &Bridge::windowClosedRequested);
}
void Bridge::addSurface(const QString& id) {
    if (id.isEmpty()) return;
    std::scoped_lock lock(mutex_); auto& subscription = surfaces_[id.toStdString()];
    if (subscription.references++ == 0) { subscription.generation = ++nextGeneration_; subscription.owned = ownedPanes_.contains(id); }
}
void Bridge::removeSurface(const QString& id) {
    bool removed = false;
    { std::scoped_lock lock(mutex_); auto found = surfaces_.find(id.toStdString());
      if (found != surfaces_.end() && --found->second.references == 0) { surfaces_.erase(found); removed = true; } }
    if (removed) dropFrame(id, true);
}
void Bridge::failure(const QString& message) {
    error_ = message; emit connectionChanged();
    if (shuttingDown_ && message != QStringLiteral("Input queue is full")) emit windowClosedRequested();
}
QVariantMap Bridge::diagnostics() const {
    std::scoped_lock lock(mutex_);
    return {{"cacheEntries", cache_.size()}, {"cacheEncodedBytes", cacheBytes_}, {"cacheEntryLimit", cacheEntryLimit_},
        {"cacheByteLimit", cacheByteLimit_}, {"subscriptions", qsizetype(surfaces_.size())}, {"pendingUpdates", pendingUpdates_.load()}};
}
bool Bridge::deliver(std::stop_token stop, std::function<void()> action) {
    // One GUI invocation at a time. While the GUI is busy, daemon row revisions
    // accumulate damage; no intermediate delta/cursor is dropped or queued.
    struct Delivery { std::mutex mutex; std::condition_variable ready; bool done = false; std::exception_ptr error; };
    auto delivery = std::make_shared<Delivery>();
    pendingUpdates_ = 1;
    QMetaObject::invokeMethod(this, [this, delivery, action = std::move(action)] {
        try { action(); } catch (...) { delivery->error = std::current_exception(); }
        { std::scoped_lock lock(delivery->mutex); delivery->done = true; pendingUpdates_ = 0; }
        delivery->ready.notify_all();
    }, Qt::QueuedConnection);
    const std::stop_callback onStop(stop, [delivery] {
        { std::scoped_lock lock(delivery->mutex); }
        delivery->ready.notify_all();
    });
    std::unique_lock lock(delivery->mutex);
    delivery->ready.wait(lock, [&] { return delivery->done || stop.stop_requested(); });
    if (!delivery->done) return false;
    if (delivery->error) std::rethrow_exception(delivery->error);
    return true;
}
void Bridge::dropFrame(const QString& id, bool resetSurface) {
    auto found = cache_.find(id);
    if (found != cache_.end()) { cacheBytes_ -= found->bytes; cache_.erase(found); }
    { std::scoped_lock lock(mutex_); auto subscription = surfaces_.find(id.toStdString());
      if (subscription != surfaces_.end()) { subscription->second.revision = 0; subscription->second.generation = ++nextGeneration_; } }
    if (resetSurface) emit frameReset(id);
}
void Bridge::trimCache() {
    while (cache_.size() > cacheEntryLimit_ || cacheBytes_ > cacheByteLimit_) {
        auto oldest = std::min_element(cache_.begin(), cache_.end(), [](const auto& a, const auto& b) { return a.touched < b.touched; });
        // Copy key before dropFrame erases the cache node.
        dropFrame(QString(oldest.key()), false);
    }
}
void Bridge::beginEpoch(std::uint64_t epoch) {
    if (epoch != epoch_) return;
    resetForNewRun();
}
void Bridge::resetForNewRun() {
    if (metadataCoalesceTimer_) metadataCoalesceTimer_->stop();
    stateRevision_ = 0; activation_ = 0; activationInitialized_ = false; runId_.clear(); lastTotalUnread_ = 0;
    externalPeers_.clear(); ownedPanes_.clear(); cache_.clear(); cacheBytes_ = 0;
    std::vector<QString> reset;
    {
        std::scoped_lock lock(mutex_);
        std::erase_if(commands_, [](const Json& entry) {
            return isTransientTerminalCommand(entry.value("cmd", std::string{}));
        });
        for (auto& [id, subscription] : surfaces_) {
            subscription.revision = 0; subscription.generation = ++nextGeneration_; subscription.owned = false;
            reset.push_back(QString::fromStdString(id));
        }
    }
    for (const auto& id : reset) emit frameReset(id);
}
void Bridge::commandLoop(std::stop_token stop) {
    std::unique_ptr<shellstead::KeepAliveClient> cmdClient;
    std::string activeEndpoint;
    while (!stop.stop_requested()) {
        std::deque<Json> batch;
        std::string endpoint, token, window, client;
        {
            std::unique_lock lock(mutex_);
            commandCv_.wait(lock, stop, [this] {
                return !commands_.empty() && !clientId_.empty();
            });
            if (stop.stop_requested()) break;
            if (commands_.empty() || clientId_.empty()) continue;
            batch.swap(commands_);
            endpoint = endpoint_;
            token = token_;
            window = window_;
            client = clientId_;
        }
        if (!cmdClient || activeEndpoint != endpoint) {
            cmdClient = std::make_unique<shellstead::KeepAliveClient>(endpoint);
            activeEndpoint = endpoint;
        }
        const auto epoch = epoch_.load();
        for (std::size_t idx = 0; idx < batch.size(); ++idx) {
            if (stop.stop_requested()) {
                std::scoped_lock lock(mutex_);
                for (std::size_t k = batch.size(); k > idx; --k) {
                    commands_.push_front(std::move(batch.at(k - 1)));
                }
                break;
            }
            auto request = batch.at(idx);
            if (!request.contains("args")) request["args"] = Json::object();
            auto name = request.at("cmd").get<std::string>();
            if (name == "shellstead.answer") request["args"]["client"] = client;
            if (!window.empty() && !request["args"].contains("window") &&
                windowScopedCommands().contains(name)) {
                request["args"]["window"] = window;
            }
            if (!token.empty()) request["token"] = token;
            const auto timeout_s = std::max(5, shellstead::command_timeout_seconds(name, request.at("args")));
            const bool read_only = shellstead::is_strictly_read_only_request(name, request.at("args"));
            try {
                auto response = shellstead::parse_json_bounded(cmdClient->rpc(request, timeout_s, stop, read_only));
                if (!response.value("ok", false)) throw RpcAppError(response.value("error", "request failed"));
                const bool isShutdown = name == "shellstead.shutdown";
                if (isShutdown) {
                    {
                        std::scoped_lock lock(mutex_);
                        clientId_.clear();
                    }
                    worker_.request_stop();
                    commandCv_.notify_all();
                }
                QMetaObject::invokeMethod(this, [this, epoch, name = std::move(name), response = std::move(response), isShutdown] {
                    if (epoch != epoch_) return;
                    if (!error_.isEmpty()) { error_.clear(); emit connectionChanged(); }
                    emit commandFinished(QString::fromStdString(name), variant(response));
                    if (shuttingDown_ && isShutdown) emit windowClosedRequested();
                }, Qt::QueuedConnection);
                if (isShutdown) return;
            } catch (const RpcAppError& error) {
                std::string message = error.what();
                QMetaObject::invokeMethod(this, [this, epoch, message = std::move(message)] {
                    if (epoch == epoch_) failure(QString::fromUtf8(message));
                }, Qt::QueuedConnection);
            } catch (const std::exception&) {
                cmdClient->close();
                {
                    std::scoped_lock lock(mutex_);
                    for (std::size_t k = batch.size(); k > idx + 1; --k) {
                        commands_.push_front(std::move(batch.at(k - 1)));
                    }
                }
                if (!stop.stop_requested()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
                break;
            }
        }
    }
}
void Bridge::loop(std::stop_token stop) {
    std::string client;
    std::string endpoint;
    std::string token;
    std::string window;
    {
        std::scoped_lock lock(mutex_);
        endpoint = endpoint_;
        token = token_;
        window = window_;
    }
    std::unique_ptr<shellstead::KeepAliveClient> snapClient;
    std::string activeEndpoint;
    std::uint64_t metadataRevision = 0;
    std::size_t nextSurface = 0;
    bool metadataCursor = false;
    bool frameRuns = false;
    bool longPoll = false;
    std::chrono::steady_clock::time_point disconnectedSince{};
    auto logDiag = [](std::string_view event, std::string_view detail) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::cerr << "[shellstead-bridge " << ms << "] " << event << ": " << detail << '\n';
    };
    auto refreshEndpointAndToken = [&] {
        if (!readyFile_.empty()) {
            try {
                endpoint = shellstead::read_ready_endpoint(readyFile_, true);
            } catch (...) {}
        }
        if (!tokenFile_.empty()) {
            try { token = shellstead::read_token(tokenFile_); } catch (...) {}
        }
        std::scoped_lock lock(mutex_);
        endpoint_ = endpoint;
        token_ = token;
    };
    auto ensureClient = [&]() -> shellstead::KeepAliveClient& {
        if (!snapClient || activeEndpoint != endpoint) {
            snapClient = std::make_unique<shellstead::KeepAliveClient>(endpoint);
            activeEndpoint = endpoint;
        }
        return *snapClient;
    };
    auto send = [&](Json request, bool read_only = false) {
        if (!request.contains("args")) request["args"] = Json::object();
        const auto& cmd_name = request.at("cmd").get_ref<const std::string&>();
        if (!window.empty() && !request["args"].contains("window") &&
            windowScopedCommands().contains(cmd_name)) {
            request["args"]["window"] = window;
        }
        if (!token.empty()) request["token"] = token;
        const auto timeout_s = std::max(5, shellstead::command_timeout_seconds(cmd_name, request.at("args")));
        auto result = shellstead::parse_json_bounded(ensureClient().rpc(request, timeout_s, stop, read_only));
        if (!result.value("ok", false)) throw RpcAppError(result.value("error", "request failed"));
        return result;
    };
    while (!stop.stop_requested()) {
        const auto began = std::chrono::steady_clock::now();
        try {
            if (client.empty()) {
                semanticWheel_.store(false);
                const auto capabilities = send({{"cmd", "version"}}, true).at("result").value("capabilities", Json::array());
                metadataCursor = std::ranges::contains(capabilities, "snapshot-metadata-cursor");
                frameRuns = std::ranges::contains(capabilities, "snapshot-frame-runs");
                longPoll = std::ranges::contains(capabilities, "long-poll");
                semanticWheel_.store(std::ranges::contains(capabilities, "semantic-wheel"));
                Json attached;
                try {
                    attached = send({{"cmd", "shellstead.attach"},
                                     {"args", {{"platform", platform_}, {"webengine", webengineEnabled_}}}}, false).at("result");
                } catch (const RpcAppError& error) {
                    if (std::string_view(error.what()) == "window not found" && !window.empty()) {
                        logDiag("reattach", "saved window missing after daemon restart; clearing window ID");
                        window.clear();
                        attached = send({{"cmd", "shellstead.attach"},
                                         {"args", {{"platform", platform_}, {"webengine", webengineEnabled_}}}}, false).at("result");
                    } else {
                        throw;
                    }
                }
                client = attached.at("client"); window = attached.at("window"); metadataRevision = 0;
                {
                    std::scoped_lock lock(mutex_);
                    clientId_ = client;
                    window_ = window;
                    endpoint_ = endpoint;
                    token_ = token;
                    ++attachGeneration_;
                }
                commandCv_.notify_all();
                logDiag("attached", "client=" + client + " window=" + window);
            }
            const auto epoch = epoch_.load();
            Json frames = Json::array();
            std::map<std::string, std::uint64_t, std::less<>> tickets;
            { std::scoped_lock lock(mutex_);
              std::vector<std::string> eligible;
              for (const auto& [id, subscription] : surfaces_) if (subscription.owned) eligible.push_back(id);
              for (std::size_t i = 0; i < std::min<std::size_t>(32, eligible.size()); ++i) {
                  const auto& id = eligible[(nextSurface + i) % eligible.size()]; const auto& subscription = surfaces_.at(id);
                  frames.push_back({{"id", id}, {"since", subscription.revision}}); tickets[id] = subscription.generation;
              }
              if (!eligible.empty()) nextSurface = (nextSurface + frames.size()) % eligible.size();
            }
            Json args = {{"client", client}, {"frames", frames}};
            if (metadataCursor) args["sinceRevision"] = metadataRevision;
            if (frameRuns) args["frameFormat"] = "runs";
            if (longPoll) args["waitMs"] = 3000;
            auto response = send({{"cmd", "shellstead.snapshot"}, {"args", std::move(args)}}, true).at("result");
            metadataRevision = response.at("revision");
            disconnectedSince = {};
            if (!deliver(stop, [this, epoch, tickets = std::move(tickets), response = std::move(response)]() mutable {
                apply(std::move(response), epoch, tickets);
            })) break;
        } catch (const std::exception& error) {
            const std::string message = error.what();
            if (!client.empty() && std::string_view(message) == "window not found") {
                semanticWheel_.store(false);
                deliver(stop, [this] { emit windowClosedRequested(); }); break;
            }
            logDiag("error", message);
            const auto now = std::chrono::steady_clock::now();
            if (disconnectedSince == std::chrono::steady_clock::time_point{}) {
                disconnectedSince = now;
            }
            client.clear();
            metadataRevision = 0;
            if (snapClient) snapClient->close();
            {
                std::scoped_lock lock(mutex_);
                clientId_.clear();
            }
            const bool showDisconnected = (now - disconnectedSince) >= std::chrono::milliseconds(1000);
            if (showDisconnected) {
                const auto epoch = epoch_.load();
                if (!deliver(stop, [this, epoch, message] {
                    if (epoch != epoch_) return;
                    if (connected_) { connected_ = false; emit connectionChanged(); }
                    failure(QString::fromUtf8(message));
                })) break;
            }
            refreshEndpointAndToken();
            for (int i = 0; i < 10 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        if (!longPoll) {
            // Legacy fallback when the peer does not advertise long-poll.
            std::this_thread::sleep_until(began + std::chrono::microseconds(8333));
        }
    }
    {
        std::scoped_lock lock(mutex_);
        clientId_.clear();
    }
    // Stop cancels an active RPC, but still attempt the small lease release when live.
    if (!client.empty() && connected_.load()) {
        try { std::ignore = shellstead::rpc(endpoint, {{"cmd", "shellstead.detach"}, {"target", client}, {"token", token}}, 1); } catch (...) {}
    }
}
void Bridge::apply(Json data, std::uint64_t epoch, const std::map<std::string, std::uint64_t, std::less<>>& tickets) {
    if (epoch != epoch_ || !data.is_object()) return;
    Json frames = Json::array();
    if (auto it = data.find("frames"); it != data.end() && it->is_array()) {
        frames = std::move(*it);
    }
    data.erase("frames");
    const bool metadataIncluded = !data.contains("metadataIncluded") ||
        (data["metadataIncluded"].is_boolean() && data["metadataIncluded"].get<bool>());
    if (!metadataIncluded && stateRevision_ == 0) throw std::runtime_error("snapshot omitted initial metadata");
    if (!connected_) { connected_ = true; error_.clear(); emit connectionChanged(); }
    const std::uint64_t revision = (data.contains("revision") && data["revision"].is_number_unsigned())
        ? data["revision"].get<std::uint64_t>()
        : stateRevision_;
    const QString incomingRun = (data.contains("run") && data["run"].is_string())
        ? QString::fromStdString(data["run"].get_ref<const std::string&>())
        : QString{};
    const bool runChanged = !incomingRun.isEmpty() && !runId_.isEmpty() && incomingRun != runId_;
    if (runChanged) {
        std::cerr << "[shellstead-bridge] daemon run changed (" << runId_.toStdString()
                  << " -> " << incomingRun.toStdString() << "); resetting frame cache\n";
        ++epoch_;
        resetForNewRun();
        runId_ = incomingRun;
    }
    if (metadataIncluded && (revision != stateRevision_ || runChanged)) {
        QSet<QString> owned;
        auto add = [&](const Json& id) {
            if (id.is_string() && !id.get_ref<const std::string&>().empty()) {
                owned.insert(QString::fromStdString(id.get_ref<const std::string&>()));
            }
        };
        auto visitSession = [&](auto& self, const Json& node) -> void {
            if (!node.is_object()) return;
            if (node.contains("surfaces") && node["surfaces"].is_array()) {
                for (const auto& surface : node["surfaces"]) {
                    if (surface.is_object() && surface.contains("paneID")) add(surface["paneID"]);
                }
            }
            if (node.contains("overlays") && node["overlays"].is_array()) {
                for (const auto& overlay : node["overlays"]) {
                    if (overlay.is_object() && overlay.contains("paneID")) add(overlay["paneID"]);
                }
            }
            if (node.contains("companions") && node["companions"].is_array()) {
                for (const auto& child : node["companions"]) self(self, child);
            }
        };
        if (data.contains("tree") && data["tree"].is_object() &&
            data["tree"].contains("workspaces") && data["tree"]["workspaces"].is_array()) {
            for (const auto& workspace : data["tree"]["workspaces"]) {
                if (workspace.is_object() && workspace.contains("sessions") && workspace["sessions"].is_array()) {
                    for (const auto& node : workspace["sessions"]) visitSession(visitSession, node);
                }
            }
        }
        if (data.contains("quickPane")) add(data["quickPane"]);
        ownedPanes_ = std::move(owned);
        std::vector<QString> retired;
        { std::scoped_lock lock(mutex_); for (auto& [id, subscription] : surfaces_) {
            const bool owns = ownedPanes_.contains(QString::fromStdString(id));
            if (subscription.owned != owns) {
                subscription.owned = owns; subscription.generation = ++nextGeneration_; subscription.revision = 0;
                if (!owns) retired.push_back(QString::fromStdString(id));
            }
        } }
        for (const auto& id : retired) dropFrame(id, true);
        stateRevision_ = revision; const auto value = variant(data);
        if (!incomingRun.isEmpty()) runId_ = incomingRun;
        const std::uint64_t activation = (data.contains("activation") && data["activation"].is_number_unsigned())
            ? data["activation"].get<std::uint64_t>()
            : 0;
        if (!activationInitialized_) {
            activation_ = activation;
            activationInitialized_ = true;
        } else if (activation != activation_) {
            activation_ = activation;
            emit windowActivationRequested();
        }
        const auto newUi = value.value("ui").toMap();
        const auto newGeometry = value.value("geometry").toMap();
        const auto newWindowName = value.value("windowName").toString();
        const auto treeMap = value.value("tree").toMap();
        const auto newWorkspaces = treeMap.value("workspaces").toList();
        const auto newExternalPeers = treeMap.value("externalPeers").toList();
        const auto newDialogs = value.value("dialogs").toList();
        const auto newQuickPane = value.value("quickPane").toString();
        const bool newQuickVisible = value.value("quickVisible").toBool();
        const QString prevShortcut = quickShortcutDisplay();
        QVariantMap mergedPrefs = defaultQuickPrefs();
        if (const QVariant prefsVar = value.value(QStringLiteral("quickPrefs")); prefsVar.typeId() == QMetaType::QVariantMap) {
            const QVariantMap incoming = prefsVar.toMap();
            for (auto it = incoming.cbegin(); it != incoming.cend(); ++it) {
                mergedPrefs.insert(it.key(), it.value());
            }
        }
        const QString incomingStatus = value.value(QStringLiteral("quickStatus")).toString();
        const QString newQuickStatus = incomingStatus.isEmpty() ? QStringLiteral("idle") : incomingStatus;
        const bool metadataChanged = runChanged || newUi != ui_ || newGeometry != geometry_ ||
            newWindowName != windowName_ || newWorkspaces != workspaces_ ||
            newExternalPeers != externalPeers_ || newDialogs != dialogs_ ||
            newQuickPane != quickPane_ || newQuickVisible != quickVisible_ ||
            mergedPrefs != quickPrefs_ || newQuickStatus != quickStatus_;
        ui_ = newUi; geometry_ = newGeometry; windowName_ = newWindowName;
        if (tray_) tray_->setToolTip(windowName_.isEmpty() || windowName_ == QStringLiteral("shellstead")
            ? QStringLiteral("Shellstead") : QStringLiteral("Shellstead — ") + windowName_);
        workspaces_ = newWorkspaces;
        externalPeers_ = newExternalPeers;
        dialogs_ = newDialogs; quickPane_ = newQuickPane; quickVisible_ = newQuickVisible;
        quickPrefs_ = std::move(mergedPrefs);
        quickStatus_ = newQuickStatus;
        selected_.clear(); dashboard_.clear();
        int totalUnread = 0;
        for (const auto& ep : externalPeers_) totalUnread += ep.toMap().value(QStringLiteral("unreadMessages")).toInt();
        for (const auto& space : workspaces_) {
            const auto ws = space.toMap();
            const auto wsId = ws.value("id").toString();
            const auto wsName = ws.value("name").toString().isEmpty() ? wsId : ws.value("name").toString();
            const auto attachWorkspace = [&](QVariantMap& item) {
                item.insert("workspaceID", wsId);
                item.insert("workspaceName", wsName);
                item.insert("workspaceTint", ws.value("tint"));
                item.insert("workspaceFlagged", ws.value("flagged"));
            };
            for (const auto& entry : ws.value("sessions").toList()) {
                auto node = entry.toMap();
                const auto rootName = node.value("name").toString();
                attachWorkspace(node);
                totalUnread += sessionUnreadCount(node);
                if (dashboard_.size() < 16) dashboard_.push_back(node);
                if (node.value("active").toBool()) selected_ = node;
                for (const auto& companion : node.value("companions").toList()) {
                    auto child = companion.toMap();
                    attachWorkspace(child);
                    child.insert("parentName", rootName);
                    totalUnread += sessionUnreadCount(child);
                    if (dashboard_.size() < 16) dashboard_.push_back(child);
                    if (child.value("active").toBool()) selected_ = child;
                }
            }
        }
        const auto now = std::chrono::steady_clock::now();
        const bool unreadChanged = totalUnread != lastTotalUnread_;
        lastTotalUnread_ = totalUnread;
        const bool elapsed = lastMetadataEmit_ == std::chrono::steady_clock::time_point{} ||
            (now - lastMetadataEmit_) >= std::chrono::milliseconds(16);
        if (metadataChanged || unreadChanged) {
            if (unreadChanged || runChanged || elapsed || !metadataCoalesceTimer_) {
                if (metadataCoalesceTimer_) metadataCoalesceTimer_->stop();
                lastMetadataEmit_ = now;
                emit stateChanged();
            } else if (!metadataCoalesceTimer_->isActive()) {
                metadataCoalesceTimer_->start();
            }
        }
        if (quickShortcutDisplay() != prevShortcut) emit quickShortcutChanged();
    }
    if (data.contains("quickActivationSeq") && data["quickActivationSeq"].is_number_unsigned()) {
        const auto seq = data["quickActivationSeq"].get<std::uint64_t>();
        if (seq > lastQuickActivationSeq_) {
            lastQuickActivationSeq_ = seq;
            if (data.contains("quickActivationToken") && data["quickActivationToken"].is_string()) {
                const auto token = QString::fromStdString(data["quickActivationToken"].get_ref<const std::string&>());
                if (!token.isEmpty()) emit quickActivationTokenReceived(token);
            }
        }
    }
    if (data.contains("notifications") && data["notifications"].is_array()) {
        for (const auto& notification : data["notifications"]) {
            if (!notification.is_object() || !notification.contains("id") || !notification["id"].is_string()) continue;
            const auto id = QString::fromStdString(notification["id"].get_ref<const std::string&>());
            if (seenNotifications_.contains(id)) continue;
            seenNotifications_.insert(id);
            if (seenNotifications_.size() > 128) seenNotifications_.clear();
            const QString title = (notification.contains("title") && notification["title"].is_string())
                ? QString::fromStdString(notification["title"].get_ref<const std::string&>())
                : QString{};
            const QString message = (notification.contains("message") && notification["message"].is_string())
                ? QString::fromStdString(notification["message"].get_ref<const std::string&>())
                : QString{};
            if (tray_ && QSystemTrayIcon::supportsMessages()) tray_->showMessage(title, message);
        }
    }
    for (auto& frame : frames) {
        if (!frame.is_object() || !frame.contains("id") || !frame["id"].is_string() ||
            !frame.contains("lines") || !frame["lines"].is_array() ||
            !frame.contains("revision") || !frame["revision"].is_number_unsigned()) {
            continue;
        }
        const auto& key = frame["id"].get_ref<const std::string&>(); auto ticket = tickets.find(key);
        { std::scoped_lock lock(mutex_); auto subscription = surfaces_.find(key);
          if (ticket == tickets.end() || subscription == surfaces_.end() || !subscription->second.owned ||
              subscription->second.generation != ticket->second) continue; }
        std::vector<qsizetype> updatedRowSizes;
        const auto& rawLines = frame["lines"];
        updatedRowSizes.reserve(rawLines.size());
        for (const auto& rawLine : rawLines) updatedRowSizes.push_back(jsonEncodedBytes(rawLine));
        qsizetype headerBytes = 2;
        for (auto it = frame.begin(); it != frame.end(); ++it) {
            if (it.key() != "lines")
                headerBytes += static_cast<qsizetype>(it.key().size()) + 4 + jsonEncodedBytes(it.value());
        }

        const auto id = QString::fromStdString(key); auto delta = variant(frame);
        const int cols = qBound(0, delta.value("cols").toInt(), 32767);
        const int rows = qBound(0, delta.value("rows").toInt(), 32767);
        if (static_cast<std::int64_t>(cols) * rows > 1'000'000) continue;
        delta["cols"] = cols;
        delta["rows"] = rows;
        auto cached = cache_.find(id);
        if (cached == cache_.end() && !delta.value("full").toBool()) { dropFrame(id, false); continue; }
        if (cached != cache_.end() && cached->frame.value("revision") == delta.value("revision")) { cached->touched = ++cacheClock_; continue; }
        auto full = cached == cache_.end() ? QVariantMap{} : cached->frame; auto lines = full.value("lines").toList();
        std::vector<qsizetype> rowSizes = cached == cache_.end() ? std::vector<qsizetype>{} : cached->rowSizes;
        const bool isFull = delta.value("full").toBool() || lines.size() != rows || std::cmp_not_equal(rowSizes.size(), rows);
        if (isFull) {
            lines.clear(); lines.reserve(rows);
            for (int y = 0; y < rows; ++y) lines.append(QVariantMap{{"y", y}, {"cells", QVariantList{}}});
            rowSizes.assign(static_cast<std::size_t>(rows), 14);
        }
        const auto deltaLines = delta.value("lines").toList();
        for (qsizetype i = 0; i < deltaLines.size(); ++i) {
            const auto lineMap = deltaLines[i].toMap();
            const int y = lineMap.value("y").toInt();
            if (y >= 0 && y < lines.size()) {
                lines[y] = lineMap;
                if (std::cmp_less(i, updatedRowSizes.size()))
                    rowSizes[static_cast<std::size_t>(y)] = updatedRowSizes[static_cast<std::size_t>(i)];
            }
        }
        full = delta; full["lines"] = lines; full["full"] = true;
        const qsizetype bytes = std::ranges::fold_left(
            rowSizes, headerBytes, [](qsizetype acc, qsizetype rowCost) { return acc + rowCost + 1; });
        if (cached != cache_.end()) cacheBytes_ -= cached->bytes;
        cache_[id] = {std::move(full), std::move(rowSizes), headerBytes, bytes, ++cacheClock_}; cacheBytes_ += bytes;
        { std::scoped_lock lock(mutex_); auto subscription = surfaces_.find(key);
          if (subscription != surfaces_.end() && subscription->second.generation == ticket->second) {
              subscription->second.revision = frame["revision"].get<std::uint64_t>();
          } }
        trimCache();
        emit frameReceived(id, delta);
    }
}
