#include "webengine_plugin.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QLibrary>
#include <QPluginLoader>
#include <QQmlEngine>
#include <QStandardPaths>
#include <QStringView>
#include <QUrl>
#include <QVersionNumber>
#include <QtGlobal>
#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <cstdint>
#include <mach-o/dyld.h>
#endif

namespace shellstead {
namespace {

QString executable_dir(const char* argv0) {
#ifdef __linux__
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !exe.empty()) {
        return QString::fromStdString(exe.parent_path().string());
    }
#elif defined(_WIN32)
    std::array<wchar_t, 4096> buf{};
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len > 0 && len < buf.size()) {
        return QFileInfo(QString::fromWCharArray(buf.data(), static_cast<int>(len))).absolutePath();
    }
#elif defined(__APPLE__)
    std::array<char, 4096> buf{};
    std::uint32_t size = static_cast<std::uint32_t>(buf.size());
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
        return QFileInfo(QFile::decodeName(buf.data())).canonicalPath();
    }
#endif
    if (argv0 != nullptr && *argv0 != '\0') {
        const QString raw = QFile::decodeName(argv0);
        const QFileInfo info(raw);
        if (info.isAbsolute() || raw.contains('/') || raw.contains('\\')) {
            return info.absolutePath();
        }
        const QString onPath = QStandardPaths::findExecutable(raw);
        if (!onPath.isEmpty()) {
            return QFileInfo(onPath).absolutePath();
        }
    }
    return {};
}

bool is_disabled_override(const QString& value) {
    const QStringView trimmed = QStringView{value}.trimmed();
    constexpr std::array<QLatin1StringView, 7> tokens{
        QLatin1StringView{"0"}, QLatin1StringView{"off"}, QLatin1StringView{"false"},
        QLatin1StringView{"no"}, QLatin1StringView{"none"}, QLatin1StringView{"disable"},
        QLatin1StringView{"disabled"},
    };
    return std::ranges::any_of(tokens, [trimmed](QLatin1StringView token) {
        return trimmed.compare(token, Qt::CaseInsensitive) == 0;
    });
}

bool is_auto_override(const QString& value) {
    if (QFileInfo::exists(value)) {
        return false;
    }
    const QStringView trimmed = QStringView{value}.trimmed();
    constexpr std::array<QLatin1StringView, 7> tokens{
        QLatin1StringView{"auto"}, QLatin1StringView{"on"}, QLatin1StringView{"1"},
        QLatin1StringView{"true"}, QLatin1StringView{"yes"}, QLatin1StringView{"enable"},
        QLatin1StringView{"enabled"},
    };
    return std::ranges::any_of(tokens, [trimmed](QLatin1StringView token) {
        return trimmed.compare(token, Qt::CaseInsensitive) == 0;
    });
}

QStringList plugin_filenames() {
#ifdef _WIN32
    return {QStringLiteral("shellstead-webengine.dll"), QStringLiteral("libshellstead-webengine.dll")};
#elif defined(__APPLE__)
    return {QStringLiteral("shellstead-webengine.dylib"), QStringLiteral("libshellstead-webengine.dylib")};
#else
    return {QStringLiteral("shellstead-webengine.so"), QStringLiteral("libshellstead-webengine.so")};
#endif
}

QString resolve_module_in_dir(const QString& dir) {
    const QDir pluginDir(dir);
    for (const QString& name : plugin_filenames()) {
        const QFileInfo candidate(pluginDir, name);
        if (candidate.isFile()) {
            return candidate.filePath();
        }
    }
    return {};
}

void resolve_webengine_runtime_versions(QString* webEngineVersion, QString* chromiumVersion) {
    QLibrary webEngineCoreLib(QStringLiteral("Qt6WebEngineCore"), 6);
    if (!webEngineCoreLib.isLoaded() && !webEngineCoreLib.load()) {
        webEngineCoreLib.setFileNameAndVersion(QStringLiteral("Qt6WebEngineCore"), QString());
        if (!webEngineCoreLib.isLoaded() && !webEngineCoreLib.load()) {
            return;
        }
    }
    using VersionStringFn = const char* (*)();
#ifdef _MSC_VER
    constexpr const char* webEngineSym = "?qWebEngineVersion@@YAPEBDXZ";
    constexpr const char* chromiumSym = "?qWebEngineChromiumVersion@@YAPEBDXZ";
#else
    constexpr const char* webEngineSym = "_Z17qWebEngineVersionv";
    constexpr const char* chromiumSym = "_Z25qWebEngineChromiumVersionv";
#endif
    if (webEngineVersion != nullptr) {
        if (QFunctionPointer fn = webEngineCoreLib.resolve(webEngineSym); fn != nullptr) {
            const auto versionFn = std::bit_cast<VersionStringFn>(fn);
            if (const char* text = versionFn(); text != nullptr && *text != '\0') {
                *webEngineVersion = QString::fromLatin1(text);
            }
        }
    }
    if (chromiumVersion != nullptr) {
        if (QFunctionPointer fn = webEngineCoreLib.resolve(chromiumSym); fn != nullptr) {
            const auto chromiumFn = std::bit_cast<VersionStringFn>(fn);
            if (const char* text = chromiumFn(); text != nullptr && *text != '\0') {
                *chromiumVersion = QString::fromLatin1(text);
            }
        }
    }
}

WebEnginePluginStatus try_load_plugin_file(const QString& modulePath, const QString& pluginDir) {
    WebEnginePluginStatus status;
    status.pluginPath = modulePath;
    status.qtRuntimeVersion = QString::fromLatin1(qVersion());

    const QFileInfo overlayInfo(QDir(pluginDir), QStringLiteral("WebOverlay.qml"));
    if (!overlayInfo.isFile() || !overlayInfo.isReadable()) {
        status.failed = true;
        status.diagnostic = QStringLiteral("Missing WebOverlay.qml beside plugin: ") + overlayInfo.filePath();
        status.summary = format_webengine_summary(status);
        return status;
    }

    auto loader = std::make_shared<QPluginLoader>(modulePath);
    const QJsonObject customMeta = loader->metaData().value(QStringLiteral("MetaData")).toObject();
    status.pluginAppVersion = customMeta.value(QStringLiteral("shellsteadVersion")).toString();
    status.pluginQtVersion = customMeta.value(QStringLiteral("qtVersion")).toString();

    QObject* root = loader->instance();
    if (root == nullptr) {
        status.failed = true;
        status.diagnostic = loader->errorString();
        const QVersionNumber pluginQt = QVersionNumber::fromString(status.pluginQtVersion);
        const QVersionNumber hostQt = QVersionNumber::fromString(status.qtRuntimeVersion);
        if (!pluginQt.isNull() && !hostQt.isNull() &&
            (pluginQt.majorVersion() != hostQt.majorVersion() || pluginQt.minorVersion() != hostQt.minorVersion()) &&
            !status.diagnostic.contains(status.pluginQtVersion)) {
            status.diagnostic += QStringLiteral(" (plugin Qt %1, host Qt %2)")
                                     .arg(status.pluginQtVersion, status.qtRuntimeVersion);
        }
        status.summary = format_webengine_summary(status);
        return status;
    }

    auto* plugin = qobject_cast<WebEnginePluginInterface*>(root);
    if (plugin == nullptr) {
        status.failed = true;
        status.diagnostic = QStringLiteral("Plugin does not implement WebEnginePluginInterface");
        status.summary = format_webengine_summary(status);
        return status;
    }

    if (!plugin->initializeBeforeApplication(pluginDir, &status.qmlImportPath, &status.diagnostic)) {
        status.failed = true;
        if (status.diagnostic.isEmpty()) {
            status.diagnostic = QStringLiteral("WebEngine runtime initialization failed");
        }
        status.summary = format_webengine_summary(status);
        return status;
    }

    resolve_webengine_runtime_versions(&status.webEngineVersion, &status.chromiumVersion);
    const QString appVersion = QStringLiteral(SHELLSTEAD_FULL_VERSION);
    const bool runtimeQtMismatch =
        !status.webEngineVersion.isEmpty() && !status.qtRuntimeVersion.isEmpty() &&
        status.webEngineVersion != status.qtRuntimeVersion;
    const bool pluginQtMismatch =
        !status.pluginQtVersion.isEmpty() && !status.qtRuntimeVersion.isEmpty() &&
        status.pluginQtVersion != status.qtRuntimeVersion;
    const bool pluginAppMismatch =
        !status.pluginAppVersion.isEmpty() && status.pluginAppVersion != appVersion;

    status.available = true;
    status.versionMismatch = runtimeQtMismatch || pluginQtMismatch || pluginAppMismatch;
    status.overlayUrl = QUrl::fromLocalFile(overlayInfo.absoluteFilePath()).toString();
    status.loader = std::move(loader);
    status.summary = format_webengine_summary(status);
    return status;
}

WebEnginePluginStatus load_from_explicit_override(const QString& pathValue, const QString& sourceName) {
    const QFileInfo info(pathValue);
    if (info.isFile()) {
        return try_load_plugin_file(info.absoluteFilePath(), info.absolutePath());
    }
    if (info.isDir()) {
        const QString dir = info.absoluteFilePath();
        const QString modulePath = resolve_module_in_dir(dir);
        if (modulePath.isEmpty()) {
            WebEnginePluginStatus missing;
            missing.failed = true;
            missing.qtRuntimeVersion = QString::fromLatin1(qVersion());
            missing.diagnostic = QStringLiteral("No WebEngine plugin binary found in ") + dir;
            missing.summary = format_webengine_summary(missing);
            return missing;
        }
        return try_load_plugin_file(modulePath, dir);
    }
    WebEnginePluginStatus missing;
    missing.failed = true;
    missing.qtRuntimeVersion = QString::fromLatin1(qVersion());
    missing.diagnostic = sourceName + QStringLiteral(" path not found: ") + pathValue;
    missing.summary = format_webengine_summary(missing);
    return missing;
}

} // namespace

QString format_webengine_summary(const WebEnginePluginStatus& status) {
    if (status.available) {
        QString headline = status.webEngineVersion.isEmpty()
            ? QStringLiteral("Loaded")
            : QStringLiteral("Loaded · Qt WebEngine %1").arg(status.webEngineVersion);
        QStringList details;
        if (!status.chromiumVersion.isEmpty()) {
            details << QStringLiteral("Chromium %1").arg(status.chromiumVersion);
        }
        if (!status.webEngineVersion.isEmpty() && !status.qtRuntimeVersion.isEmpty() &&
            status.webEngineVersion != status.qtRuntimeVersion) {
            details << QStringLiteral("host Qt %1").arg(status.qtRuntimeVersion);
        } else if (!status.pluginQtVersion.isEmpty() && !status.qtRuntimeVersion.isEmpty() &&
                   status.pluginQtVersion != status.qtRuntimeVersion) {
            details << QStringLiteral("plugin Qt %1; host Qt %2").arg(status.pluginQtVersion, status.qtRuntimeVersion);
        }
        if (!status.pluginAppVersion.isEmpty() &&
            status.pluginAppVersion != QStringLiteral(SHELLSTEAD_FULL_VERSION)) {
            details << QStringLiteral("plugin v%1").arg(status.pluginAppVersion);
        }
        if (!details.isEmpty()) {
            headline += QStringLiteral(" (%1)").arg(details.join(QStringLiteral("; ")));
        }
        return headline;
    }
    if (status.disabled) {
        return status.summary.isEmpty() ? QStringLiteral("Disabled") : status.summary;
    }
    if (status.failed) {
        return status.diagnostic.isEmpty()
            ? QStringLiteral("Unavailable")
            : QStringLiteral("Unavailable — %1").arg(status.diagnostic);
    }
    return QStringLiteral("Not installed");
}

WebEnginePluginStatus load_webengine_plugin_before_application(
    const char* argv0, const QString& cliOverride, const QString& cliFlag) {
    const QString trimmedCli = cliOverride.trimmed();
    if (!trimmedCli.isEmpty()) {
        if (is_disabled_override(trimmedCli)) {
            WebEnginePluginStatus disabled;
            disabled.disabled = true;
            disabled.qtRuntimeVersion = QString::fromLatin1(qVersion());
            const QString label = cliFlag == QStringLiteral("--no-webengine")
                ? QStringLiteral("--no-webengine")
                : QStringLiteral("%1 %2").arg(
                      cliFlag.isEmpty() ? QStringLiteral("--webengine") : cliFlag, trimmedCli);
            disabled.diagnostic = QStringLiteral("Disabled by ") + label;
            disabled.summary = QStringLiteral("Disabled (%1)").arg(label);
            return disabled;
        }
        if (!is_auto_override(trimmedCli)) {
            return load_from_explicit_override(
                trimmedCli, cliFlag.isEmpty() ? QStringLiteral("--webengine") : cliFlag);
        }
    } else {
        const QString envOverride = qEnvironmentVariable("SHELLSTEAD_WEBENGINE_PLUGIN").trimmed();
        if (!envOverride.isEmpty()) {
            if (is_disabled_override(envOverride)) {
                WebEnginePluginStatus disabled;
                disabled.disabled = true;
                disabled.qtRuntimeVersion = QString::fromLatin1(qVersion());
                disabled.diagnostic = QStringLiteral("Disabled by SHELLSTEAD_WEBENGINE_PLUGIN");
                disabled.summary = QStringLiteral("Disabled (SHELLSTEAD_WEBENGINE_PLUGIN)");
                return disabled;
            }
            if (!is_auto_override(envOverride)) {
                return load_from_explicit_override(envOverride, QStringLiteral("SHELLSTEAD_WEBENGINE_PLUGIN"));
            }
        }
    }

    QStringList candidateDirs;
    const QString exeDir = executable_dir(argv0);
    if (!exeDir.isEmpty()) {
        candidateDirs << QDir(exeDir).filePath(QStringLiteral("webengine"));
        candidateDirs << QDir::cleanPath(QDir(exeDir).filePath(QStringLiteral("../webengine")));
        candidateDirs << QDir::cleanPath(QDir(exeDir).filePath(QStringLiteral("../lib/shellstead/webengine")));
    }
#if defined(__linux__)
    const QString cleanExeDir = QDir::cleanPath(exeDir);
    const bool bundledLayout = cleanExeDir.endsWith(QStringLiteral("/lib/shellstead/bin")) ||
                               cleanExeDir.endsWith(QStringLiteral("/lib64/shellstead/bin"));
    // Bundled/extracted package trees resolve only their own ../webengine directory so host packages do not leak across prefixes.
    if (!bundledLayout) {
        candidateDirs << QStringLiteral("/usr/lib/shellstead/webengine")
                      << QStringLiteral("/usr/local/lib/shellstead/webengine");
    }
#endif
    candidateDirs.removeDuplicates();

    WebEnginePluginStatus lastFailure;
    for (const QString& rawDir : candidateDirs) {
        const QFileInfo dirInfo(rawDir);
        if (!dirInfo.exists() || !dirInfo.isDir()) {
            continue;
        }
        const QString dir = dirInfo.canonicalFilePath().isEmpty()
            ? dirInfo.absoluteFilePath()
            : dirInfo.canonicalFilePath();
        const QString modulePath = resolve_module_in_dir(dir);
        if (modulePath.isEmpty()) {
            continue;
        }
        auto loaded = try_load_plugin_file(modulePath, dir);
        if (loaded.available) {
            return loaded;
        }
        lastFailure = std::move(loaded);
    }

    if (lastFailure.failed) {
        return lastFailure;
    }

    WebEnginePluginStatus unavailable;
    unavailable.qtRuntimeVersion = QString::fromLatin1(qVersion());
    unavailable.diagnostic = QStringLiteral("Optional shellstead-webengine plugin not installed");
    unavailable.summary = format_webengine_summary(unavailable);
    return unavailable;
}

void configure_webengine_qml_engine(QQmlEngine& engine, const WebEnginePluginStatus& status) {
    if (!status.available || status.qmlImportPath.isEmpty()) {
        return;
    }
    if (!engine.importPathList().contains(status.qmlImportPath)) {
        engine.addImportPath(status.qmlImportPath);
    }
}

} // namespace shellstead
