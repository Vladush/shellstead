#include "webengine_plugin.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPluginLoader>
#include <QQmlEngine>
#include <QStandardPaths>
#include <QUrl>
#include <array>
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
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
    const QString normalized = value.trimmed().toLower();
    return normalized == QStringLiteral("0") || normalized == QStringLiteral("off") ||
           normalized == QStringLiteral("false") || normalized == QStringLiteral("no") ||
           normalized == QStringLiteral("none") || normalized == QStringLiteral("disable") ||
           normalized == QStringLiteral("disabled");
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
    for (const QString& name : plugin_filenames()) {
        const QString candidate = QDir(dir).filePath(name);
        if (QFileInfo::exists(candidate) && QFileInfo(candidate).isFile()) {
            return candidate;
        }
    }
    return {};
}

WebEnginePluginStatus try_load_plugin_file(const QString& modulePath, const QString& pluginDir) {
    WebEnginePluginStatus status;
    const QString overlayPath = QDir(pluginDir).filePath(QStringLiteral("WebOverlay.qml"));
    if (!QFileInfo::exists(overlayPath) || !QFileInfo(overlayPath).isReadable()) {
        status.diagnostic = QStringLiteral("Missing WebOverlay.qml beside plugin: ") + overlayPath;
        return status;
    }

    auto loader = std::make_shared<QPluginLoader>(modulePath);
    QObject* root = loader->instance();
    if (root == nullptr) {
        status.diagnostic = loader->errorString();
        return status;
    }

    auto* plugin = qobject_cast<WebEnginePluginInterface*>(root);
    if (plugin == nullptr) {
        status.diagnostic = QStringLiteral("Plugin does not implement WebEnginePluginInterface");
        return status;
    }

    if (!plugin->initializeBeforeApplication(pluginDir, &status.qmlImportPath, &status.diagnostic)) {
        if (status.diagnostic.isEmpty()) {
            status.diagnostic = QStringLiteral("WebEngine runtime initialization failed");
        }
        return status;
    }

    status.available = true;
    status.overlayUrl = QUrl::fromLocalFile(QFileInfo(overlayPath).absoluteFilePath()).toString();
    status.loader = std::move(loader);
    return status;
}

} // namespace

WebEnginePluginStatus load_webengine_plugin_before_application(const char* argv0) {
    const QString overrideValue = qEnvironmentVariable("SHELLSTEAD_WEBENGINE_PLUGIN").trimmed();
    if (!overrideValue.isEmpty()) {
        if (is_disabled_override(overrideValue)) {
            WebEnginePluginStatus disabled;
            disabled.diagnostic = QStringLiteral("Disabled by SHELLSTEAD_WEBENGINE_PLUGIN");
            return disabled;
        }
        const QFileInfo info(overrideValue);
        if (info.isFile()) {
            return try_load_plugin_file(info.absoluteFilePath(), info.absolutePath());
        }
        if (info.isDir()) {
            const QString dir = info.absoluteFilePath();
            const QString modulePath = resolve_module_in_dir(dir);
            if (modulePath.isEmpty()) {
                WebEnginePluginStatus missing;
                missing.diagnostic = QStringLiteral("No WebEngine plugin binary found in ") + dir;
                return missing;
            }
            return try_load_plugin_file(modulePath, dir);
        }
        WebEnginePluginStatus missing;
        missing.diagnostic = QStringLiteral("SHELLSTEAD_WEBENGINE_PLUGIN path not found: ") + overrideValue;
        return missing;
    }

    QStringList candidateDirs;
    const QString exeDir = executable_dir(argv0);
    if (!exeDir.isEmpty()) {
        candidateDirs << QDir(exeDir).filePath(QStringLiteral("webengine"));
        candidateDirs << QDir::cleanPath(QDir(exeDir).filePath(QStringLiteral("../webengine")));
        candidateDirs << QDir::cleanPath(QDir(exeDir).filePath(QStringLiteral("../lib/shellstead/webengine")));
    }
#if defined(__linux__)
    candidateDirs << QStringLiteral("/usr/lib/shellstead/webengine")
                  << QStringLiteral("/usr/local/lib/shellstead/webengine");
#endif
    candidateDirs.removeDuplicates();

    QString lastDiagnostic;
    for (const QString& rawDir : candidateDirs) {
        const QFileInfo dirInfo(rawDir);
        if (!dirInfo.exists() || !dirInfo.isDir()) {
            continue;
        }
        const QString dir = dirInfo.canonicalFilePath().isEmpty() ? dirInfo.absoluteFilePath() : dirInfo.canonicalFilePath();
        const QString modulePath = resolve_module_in_dir(dir);
        if (modulePath.isEmpty()) {
            continue;
        }
        auto loaded = try_load_plugin_file(modulePath, dir);
        if (loaded.available) {
            return loaded;
        }
        lastDiagnostic = loaded.diagnostic;
    }

    WebEnginePluginStatus unavailable;
    unavailable.diagnostic = lastDiagnostic.isEmpty()
        ? QStringLiteral("Optional shellstead-webengine plugin not installed")
        : lastDiagnostic;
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
