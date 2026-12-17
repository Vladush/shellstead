#include "gui_layout_store.hpp"
#include "shellstead/protocol.hpp"
#include <QByteArray>
#include <QChar>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLockFile>
#include <QMetaType>
#include <QSaveFile>
#include <QStandardPaths>
#include <QVariant>
#include <QVariantList>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <ranges>
#include <string>

namespace shellstead {
namespace {

constexpr int kLayoutVersion = 1;
constexpr qint64 kMaxFileBytes = 1024LL * 1024LL;
constexpr int kMinWindowWidth = 760;
constexpr int kMinWindowHeight = 460;
constexpr int kMaxWindowExtent = 16384;
constexpr int kMinWindowCoord = -32768;
constexpr int kMaxWindowCoord = 32768;
constexpr int kMinSidebarWidth = 180;
constexpr int kMaxSidebarWidth = 1200;
constexpr int kMinQuickWidthPercent = 40;
constexpr int kMaxQuickWidthPercent = 100;
constexpr int kMinQuickHeightPercent = 20;
constexpr int kMaxQuickHeightPercent = 90;
constexpr qsizetype kMaxHotkeyLength = 64;
constexpr double kMinMainRatio = 0.15;
constexpr double kMaxMainRatio = 0.85;
constexpr double kDefaultMainRatio = 0.55;
constexpr qsizetype kMaxSwarms = 128;
constexpr qsizetype kMaxHiddenEntries = 64;
constexpr qsizetype kMaxTrackCount = 32;
constexpr qsizetype kMaxIdLength = 128;
constexpr qsizetype kMaxNameLength = 256;

bool isNumericVariant(const QVariant& value) {
    switch (value.typeId()) {
    case QMetaType::Short:
    case QMetaType::UShort:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::Long:
    case QMetaType::ULong:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Float:
    case QMetaType::Double:
        return true;
    default:
        return false;
    }
}

std::optional<double> asFiniteDouble(const QVariant& value) {
    if (!isNumericVariant(value)) return std::nullopt;
    bool ok = false;
    const double number = value.toDouble(&ok);
    if (!ok || !std::isfinite(number)) return std::nullopt;
    return number;
}

std::optional<int> asClampedInt(const QVariant& value, int lo, int hi) {
    const auto number = asFiniteDouble(value);
    if (!number.has_value()) return std::nullopt;
    const double clamped = std::clamp(std::round(*number), static_cast<double>(lo), static_cast<double>(hi));
    return static_cast<int>(clamped);
}

std::optional<bool> asBool(const QVariant& value) {
    if (value.typeId() != QMetaType::Bool) return std::nullopt;
    return value.toBool();
}

QString asCleanString(const QVariant& value, qsizetype maxLength) {
    if (value.typeId() != QMetaType::QString) return {};
    const QString text = value.toString();
    if (text.isEmpty() || text.size() > maxLength || text.contains(QChar(u'\0'))) return {};
    return text;
}

bool isValidSwarmMode(const QString& mode, bool allowSolo) {
    static constexpr std::array<std::string_view, 4> kMultiModes{"main-stack", "grid", "columns", "rows"};
    if (allowSolo && mode == QStringLiteral("solo")) return true;
    const std::string utf8 = mode.toStdString();
    return std::ranges::contains(kMultiModes, std::string_view{utf8});
}

bool isValidGridAxis(const QString& axis) {
    return axis == QStringLiteral("auto") || axis == QStringLiteral("rows") || axis == QStringLiteral("cols");
}

QVariantList sanitizeWeights(const QVariant& raw) {
    if (raw.typeId() != QMetaType::QVariantList) return {};
    const QVariantList source = raw.toList();
    if (source.isEmpty() || source.size() > kMaxTrackCount) return {};
    QVariantList out;
    out.reserve(source.size());
    double total = 0.0;
    for (const QVariant& item : source) {
        const auto number = asFiniteDouble(item);
        if (!number.has_value() || *number <= 0.0) return {};
        total += *number;
        out.append(*number);
    }
    if (!(total > 0.0) || !std::isfinite(total)) return {};
    QVariantList normalized;
    normalized.reserve(out.size());
    for (const QVariant& item : out) {
        normalized.append(item.toDouble() / total);
    }
    return normalized;
}

QVariantList sanitizeWeightMatrix(const QVariant& raw) {
    if (raw.typeId() != QMetaType::QVariantList) return {};
    const QVariantList rows = raw.toList();
    if (rows.isEmpty() || rows.size() > kMaxTrackCount) return {};
    QVariantList out;
    out.reserve(rows.size());
    for (const QVariant& row : rows) {
        const QVariantList cleanRow = sanitizeWeights(row);
        if (cleanRow.isEmpty()) return {};
        out.append(QVariant::fromValue(cleanRow));
    }
    return out;
}

QVariantList sanitizeStringList(const QVariant& raw, qsizetype maxItems, qsizetype maxLen) {
    if (raw.typeId() != QMetaType::QVariantList && raw.typeId() != QMetaType::QStringList) return {};
    const QVariantList source = raw.toList();
    QVariantList out;
    for (const QVariant& item : source) {
        if (out.size() >= maxItems) break;
        const QString text = asCleanString(item, maxLen);
        if (!text.isEmpty() && !out.contains(text)) out.append(text);
    }
    return out;
}

bool isDefaultSwarmLayout(const QVariantMap& layout) {
    const double ratio = layout.value(QStringLiteral("mainRatio"), kDefaultMainRatio).toDouble();
    return std::abs(ratio - kDefaultMainRatio) < 0.001 &&
           layout.value(QStringLiteral("stackWeights")).toList().isEmpty() &&
           layout.value(QStringLiteral("colWeights")).toList().isEmpty() &&
           layout.value(QStringLiteral("rowWeights")).toList().isEmpty() &&
           layout.value(QStringLiteral("rowColWeights")).toList().isEmpty() &&
           layout.value(QStringLiteral("colRowWeights")).toList().isEmpty();
}

QVariantMap sanitizeSwarmLayout(const QVariantMap& raw) {
    QVariantMap out;
    const auto ratio = asFiniteDouble(raw.value(QStringLiteral("mainRatio")));
    const double clampedRatio = ratio.has_value()
        ? std::clamp(*ratio, kMinMainRatio, kMaxMainRatio)
        : kDefaultMainRatio;
    out.insert(QStringLiteral("mainRatio"), clampedRatio);
    out.insert(QStringLiteral("stackWeights"), sanitizeWeights(raw.value(QStringLiteral("stackWeights"))));
    out.insert(QStringLiteral("colWeights"), sanitizeWeights(raw.value(QStringLiteral("colWeights"))));
    out.insert(QStringLiteral("rowWeights"), sanitizeWeights(raw.value(QStringLiteral("rowWeights"))));
    const QString axis = asCleanString(raw.value(QStringLiteral("gridAxis")), 16);
    out.insert(QStringLiteral("gridAxis"), isValidGridAxis(axis) ? axis : QStringLiteral("auto"));
    out.insert(QStringLiteral("rowColWeights"), sanitizeWeightMatrix(raw.value(QStringLiteral("rowColWeights"))));
    out.insert(QStringLiteral("colRowWeights"), sanitizeWeightMatrix(raw.value(QStringLiteral("colRowWeights"))));
    return out;
}

QVariantMap sanitizeQuick(const QVariantMap& raw) {
    QVariantMap out;
    if (const auto w = asClampedInt(raw.value(QStringLiteral("widthPercent")), kMinQuickWidthPercent, kMaxQuickWidthPercent))
        out.insert(QStringLiteral("widthPercent"), *w);
    if (const auto h = asClampedInt(raw.value(QStringLiteral("heightPercent")), kMinQuickHeightPercent, kMaxQuickHeightPercent))
        out.insert(QStringLiteral("heightPercent"), *h);
    if (const QString align = asCleanString(raw.value(QStringLiteral("align")), 16);
        align == QStringLiteral("center") || align == QStringLiteral("left") || align == QStringLiteral("right")) {
        out.insert(QStringLiteral("align"), align);
    }
    if (const auto pinned = asBool(raw.value(QStringLiteral("pinned"))))
        out.insert(QStringLiteral("pinned"), *pinned);
    if (const auto autoHide = asBool(raw.value(QStringLiteral("autoHideOnBlur"))))
        out.insert(QStringLiteral("autoHideOnBlur"), *autoHide);
    if (const auto follow = asBool(raw.value(QStringLiteral("followCursorScreen"))))
        out.insert(QStringLiteral("followCursorScreen"), *follow);
    if (const auto closeToTray = asBool(raw.value(QStringLiteral("closeToTray"))))
        out.insert(QStringLiteral("closeToTray"), *closeToTray);
    if (const QString hotkey = asCleanString(raw.value(QStringLiteral("hotkey")), kMaxHotkeyLength); !hotkey.isEmpty()) {
        const bool hasControl = std::ranges::any_of(hotkey, [](QChar ch) {
            return ch.unicode() < 0x20 || ch.unicode() == 0x7f;
        });
        if (!hasControl) out.insert(QStringLiteral("hotkey"), hotkey);
    }
    return out;
}

QVariantMap sanitizeWindow(const QVariantMap& raw) {
    QVariantMap out;
    if (const auto w = asClampedInt(raw.value(QStringLiteral("width")), kMinWindowWidth, kMaxWindowExtent))
        out.insert(QStringLiteral("width"), *w);
    if (const auto h = asClampedInt(raw.value(QStringLiteral("height")), kMinWindowHeight, kMaxWindowExtent))
        out.insert(QStringLiteral("height"), *h);
    if (const auto x = asClampedInt(raw.value(QStringLiteral("x")), kMinWindowCoord, kMaxWindowCoord))
        out.insert(QStringLiteral("x"), *x);
    if (const auto y = asClampedInt(raw.value(QStringLiteral("y")), kMinWindowCoord, kMaxWindowCoord))
        out.insert(QStringLiteral("y"), *y);
    if (const auto maximized = asBool(raw.value(QStringLiteral("maximized"))))
        out.insert(QStringLiteral("maximized"), *maximized);
    if (const auto fullscreen = asBool(raw.value(QStringLiteral("fullscreen"))))
        out.insert(QStringLiteral("fullscreen"), *fullscreen);
    return out;
}

std::optional<QVariantMap> sanitizeSwarmEntry(const QVariantMap& raw) {
    const QString rootId = asCleanString(raw.value(QStringLiteral("rootId")), kMaxIdLength);
    const QString workspaceName = asCleanString(raw.value(QStringLiteral("workspaceName")), kMaxNameLength);
    const QString rootName = asCleanString(raw.value(QStringLiteral("rootName")), kMaxNameLength);
    const auto workspaceIndex = asClampedInt(raw.value(QStringLiteral("workspaceIndex")), 0, 64);
    const auto rootIndex = asClampedInt(raw.value(QStringLiteral("rootIndex")), 0, 128);
    if (rootId.isEmpty() && rootName.isEmpty() && !rootIndex.has_value()) return std::nullopt;

    const QString rawMode = asCleanString(raw.value(QStringLiteral("mode")), 32);
    const QString mode = isValidSwarmMode(rawMode, true) ? rawMode : QStringLiteral("solo");
    const QString leadId = asCleanString(raw.value(QStringLiteral("leadId")), kMaxIdLength);
    const QString leadName = asCleanString(raw.value(QStringLiteral("leadName")), kMaxNameLength);
    const QVariantList hiddenIds = sanitizeStringList(raw.value(QStringLiteral("hiddenIds")), kMaxHiddenEntries, kMaxIdLength);
    const QVariantList hiddenNames = sanitizeStringList(raw.value(QStringLiteral("hiddenNames")), kMaxHiddenEntries, kMaxNameLength);

    QVariantMap cleanLayout;
    bool hasCustomLayout = false;
    if (const QVariant layoutVar = raw.value(QStringLiteral("layout")); layoutVar.typeId() == QMetaType::QVariantMap) {
        cleanLayout = sanitizeSwarmLayout(layoutVar.toMap());
        hasCustomLayout = !isDefaultSwarmLayout(cleanLayout);
    }

    if (mode == QStringLiteral("solo") && leadId.isEmpty() && leadName.isEmpty() &&
        hiddenIds.isEmpty() && hiddenNames.isEmpty() && !hasCustomLayout) {
        return std::nullopt;
    }

    QVariantMap out;
    if (!rootId.isEmpty()) out.insert(QStringLiteral("rootId"), rootId);
    if (!workspaceName.isEmpty()) out.insert(QStringLiteral("workspaceName"), workspaceName);
    if (!rootName.isEmpty()) out.insert(QStringLiteral("rootName"), rootName);
    if (workspaceIndex.has_value()) out.insert(QStringLiteral("workspaceIndex"), *workspaceIndex);
    if (rootIndex.has_value()) out.insert(QStringLiteral("rootIndex"), *rootIndex);
    out.insert(QStringLiteral("mode"), mode);
    if (!leadId.isEmpty()) out.insert(QStringLiteral("leadId"), leadId);
    if (!leadName.isEmpty()) out.insert(QStringLiteral("leadName"), leadName);
    if (!hiddenIds.isEmpty()) out.insert(QStringLiteral("hiddenIds"), hiddenIds);
    if (!hiddenNames.isEmpty()) out.insert(QStringLiteral("hiddenNames"), hiddenNames);
    if (hasCustomLayout) out.insert(QStringLiteral("layout"), cleanLayout);
    return out;
}

} // namespace

QString default_gui_layout_path(std::string_view socket_path, std::string_view token_file) {
    if (!socket_path.empty() && !socket_path.starts_with("tcp://")) {
        return QString::fromStdString(std::string(socket_path) + ".gui-layout.json");
    }
    if (!token_file.empty()) {
        const auto parent = fs_path(std::string(token_file)).parent_path();
        if (!parent.empty()) {
            return QString::fromStdString(fs_string(parent / "shellstead.gui-layout.json"));
        }
    }
    QString baseDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (baseDir.isEmpty()) baseDir = QDir::homePath() + QStringLiteral("/.config/shellstead");
    return QDir(baseDir).filePath(QStringLiteral("gui-layout.json"));
}

QVariantMap sanitize_gui_layout(const QVariantMap& raw) {
    QVariantMap out;
    out.insert(QStringLiteral("version"), kLayoutVersion);

    if (const QVariant winVar = raw.value(QStringLiteral("window")); winVar.typeId() == QMetaType::QVariantMap) {
        const QVariantMap cleanWindow = sanitizeWindow(winVar.toMap());
        if (!cleanWindow.isEmpty()) out.insert(QStringLiteral("window"), cleanWindow);
    }
    if (const auto visible = asBool(raw.value(QStringLiteral("sidebarVisible")))) {
        out.insert(QStringLiteral("sidebarVisible"), *visible);
    }
    if (const auto width = asClampedInt(raw.value(QStringLiteral("sidebarPreferredWidth")), kMinSidebarWidth, kMaxSidebarWidth)) {
        out.insert(QStringLiteral("sidebarPreferredWidth"), *width);
    }
    if (const QString mode = asCleanString(raw.value(QStringLiteral("lastMultiPanelSwarmMode")), 32);
        isValidSwarmMode(mode, false)) {
        out.insert(QStringLiteral("lastMultiPanelSwarmMode"), mode);
    }
    if (const QString titleMode = asCleanString(raw.value(QStringLiteral("titleMode")), 24);
        titleMode == QStringLiteral("smart") || titleMode == QStringLiteral("name-only")) {
        out.insert(QStringLiteral("titleMode"), titleMode);
    }
    if (const QVariant swarmsVar = raw.value(QStringLiteral("swarms")); swarmsVar.typeId() == QMetaType::QVariantList) {
        QVariantList cleanSwarms;
        for (const QVariant& item : swarmsVar.toList()) {
            if (cleanSwarms.size() >= kMaxSwarms) break;
            if (item.typeId() != QMetaType::QVariantMap) continue;
            if (const auto entry = sanitizeSwarmEntry(item.toMap())) {
                cleanSwarms.append(*entry);
            }
        }
        if (!cleanSwarms.isEmpty()) out.insert(QStringLiteral("swarms"), cleanSwarms);
    }
    if (const QVariant quickVar = raw.value(QStringLiteral("quick")); quickVar.typeId() == QMetaType::QVariantMap) {
        const QVariantMap cleanQuick = sanitizeQuick(quickVar.toMap());
        if (!cleanQuick.isEmpty()) out.insert(QStringLiteral("quick"), cleanQuick);
    }
    return out;
}

QVariantMap load_gui_layout(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile() || info.size() <= 0 || info.size() > kMaxFileBytes) return {};

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QByteArray data = file.read(kMaxFileBytes + 1);
    if (data.isEmpty() || data.size() > kMaxFileBytes) return {};

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) return {};

    const QVariantMap map = doc.object().toVariantMap();
    const auto version = asFiniteDouble(map.value(QStringLiteral("version")));
    if (!version.has_value() || *version != static_cast<double>(kLayoutVersion)) return {};
    return sanitize_gui_layout(map);
}

bool save_gui_layout(const QString& path, const QVariantMap& state) {
    if (path.isEmpty()) return false;
    const QFileInfo info(path);
    const QString parentPath = info.absolutePath();
    if (!parentPath.isEmpty() && !QDir().mkpath(parentPath)) return false;

    const QVariantMap clean = sanitize_gui_layout(state);
    const QByteArray payload = QJsonDocument(QJsonObject::fromVariantMap(clean)).toJson(QJsonDocument::Indented);

    QLockFile lock(path + QStringLiteral(".lock"));
    lock.setStaleLockTime(5000);
    if (!lock.tryLock(1000)) return false;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) return false;
#ifndef Q_OS_WIN
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
    return true;
}

} // namespace shellstead
