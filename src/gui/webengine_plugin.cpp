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
#else
#include <cerrno>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <cstdint>
#include <mach-o/dyld.h>
#endif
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
            const QString canonical = candidate.canonicalFilePath();
            return canonical.isEmpty() ? candidate.filePath() : canonical;
        }
    }
    return {};
}

#ifndef _WIN32
bool is_private_user_group(gid_t gid, uid_t uid) {
    const long pw_size = ::sysconf(_SC_GETPW_R_SIZE_MAX);
    const long gr_size = ::sysconf(_SC_GETGR_R_SIZE_MAX);
    const std::size_t pw_cap = pw_size > 0 ? static_cast<std::size_t>(pw_size) : 4096UZ;
    const std::size_t gr_cap = gr_size > 0 ? static_cast<std::size_t>(gr_size) : 4096UZ;
    passwd pw{};
    passwd* pw_res = nullptr;
    std::vector<char> pw_buf(pw_cap);
    while (::getpwuid_r(uid, &pw, pw_buf.data(), pw_buf.size(), &pw_res) == ERANGE) {
        if (pw_buf.size() >= 1024UZ * 1024UZ) return false;
        pw_buf.resize(pw_buf.size() * 2UZ);
    }
    if (pw_res == nullptr || pw.pw_name == nullptr) return false;

    group gr{};
    group* gr_res = nullptr;
    std::vector<char> gr_buf(gr_cap);
    while (::getgrgid_r(gid, &gr, gr_buf.data(), gr_buf.size(), &gr_res) == ERANGE) {
        if (gr_buf.size() >= 1024UZ * 1024UZ) return false;
        gr_buf.resize(gr_buf.size() * 2UZ);
    }
    if (gr_res == nullptr || gr.gr_name == nullptr) return false;

    const std::string_view user_name(pw.pw_name);
    if (std::string_view(gr.gr_name) != user_name) return false;
    for (auto* member = gr.gr_mem; member != nullptr && *member != nullptr; ++member) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        if (std::string_view(*member) != user_name) return false;
    }
    return true;
}
#endif

bool is_trusted_path_entry(const QString& rawPath, bool expectDir, QString* diagnostic) {
#ifdef _WIN32
    Q_UNUSED(rawPath);
    Q_UNUSED(expectDir);
    Q_UNUSED(diagnostic);
    return true;
#else
    struct stat st{};
    const QByteArray encoded = QFile::encodeName(rawPath);
    if (::stat(encoded.constData(), &st) != 0) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("Cannot stat WebEngine plugin path: ") + rawPath;
        }
        return false;
    }
    if (expectDir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("Invalid WebEngine plugin path type: ") + rawPath;
        }
        return false;
    }
    const uid_t euid = ::geteuid();
    const bool owner_ok = (st.st_uid == 0 || st.st_uid == euid);
    const bool world_writable = (st.st_mode & 0002) != 0;
    bool group_write_ok = true;
    if ((st.st_mode & 0020) != 0) {
        const bool root_group = (st.st_uid == 0 && st.st_gid == 0);
        const bool user_private_group =
            (st.st_uid == euid && st.st_gid == ::getegid() && is_private_user_group(st.st_gid, euid));
        group_write_ok = root_group || user_private_group;
    }
    if (!owner_ok || world_writable || !group_write_ok) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("Refusing untrusted/writable WebEngine plugin path: ") + rawPath;
        }
        return false;
    }
    return true;
#endif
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

WebEnginePluginStatus try_load_plugin_file(const QString& rawModulePath, const QString& rawPluginDir) {
    WebEnginePluginStatus status;
    const QFileInfo dirInfo(rawPluginDir);
    const QFileInfo moduleInfo(rawModulePath);
    const QString pluginDir = dirInfo.canonicalFilePath();
    const QString modulePath = moduleInfo.canonicalFilePath();
    status.pluginPath = modulePath.isEmpty() ? rawModulePath : modulePath;
    status.qtRuntimeVersion = QString::fromLatin1(qVersion());

    if (pluginDir.isEmpty() || modulePath.isEmpty() ||
        !is_trusted_path_entry(pluginDir, true, &status.diagnostic) ||
        !is_trusted_path_entry(modulePath, false, &status.diagnostic)) {
        status.failed = true;
        status.summary = format_webengine_summary(status);
        return status;
    }

    const QFileInfo overlayInfo(QDir(pluginDir), QStringLiteral("WebOverlay.qml"));
    const QString overlayPath = overlayInfo.canonicalFilePath();
    if (overlayPath.isEmpty() || !overlayInfo.isFile() || !overlayInfo.isReadable() ||
        !is_trusted_path_entry(overlayPath, false, &status.diagnostic)) {
        status.failed = true;
        if (status.diagnostic.isEmpty()) {
            status.diagnostic = QStringLiteral("Missing WebOverlay.qml beside plugin: ") + overlayInfo.filePath();
        }
        status.summary = format_webengine_summary(status);
        return status;
    }

    auto loader = std::make_shared<QPluginLoader>(modulePath);
    const QJsonObject meta = loader->metaData();
    const QString iid = meta.value(QStringLiteral("IID")).toString();
    const QJsonObject customMeta = meta.value(QStringLiteral("MetaData")).toObject();
    const int pluginAbi = customMeta.contains(QStringLiteral("pluginAbi"))
        ? customMeta.value(QStringLiteral("pluginAbi")).toInt(-1)
        : 1;
    status.pluginAppVersion = customMeta.value(QStringLiteral("shellsteadVersion")).toString();
    status.pluginQtVersion = customMeta.value(QStringLiteral("qtVersion")).toString();

    if (!webengine_plugin_compatible(iid, pluginAbi, status.pluginQtVersion, status.qtRuntimeVersion, {}, &status.diagnostic)) {
        status.failed = true;
        status.summary = format_webengine_summary(status);
        return status;
    }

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
    if (!webengine_plugin_compatible(iid, pluginAbi, status.pluginQtVersion, status.qtRuntimeVersion,
                                     status.webEngineVersion, &status.diagnostic)) {
        status.failed = true;
        status.summary = format_webengine_summary(status);
        return status;
    }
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
    status.overlayUrl = QUrl::fromLocalFile(overlayPath).toString();
    status.loader = std::move(loader);
    status.summary = format_webengine_summary(status);
    return status;
}

WebEnginePluginStatus load_from_explicit_override(const QString& pathValue, const QString& sourceName) {
    const QFileInfo info(pathValue);
    if (info.isFile()) {
        const QString canonicalFile = info.canonicalFilePath();
        const QString resolvedFile = canonicalFile.isEmpty() ? info.absoluteFilePath() : canonicalFile;
        return try_load_plugin_file(resolvedFile, QFileInfo(resolvedFile).absolutePath());
    }
    if (info.isDir()) {
        const QString canonicalDir = info.canonicalFilePath();
        const QString dir = canonicalDir.isEmpty() ? info.absoluteFilePath() : canonicalDir;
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

bool webengine_plugin_compatible(
    const QString& iid, int pluginAbi, const QString& pluginQtVersion, const QString& hostQtVersion,
    const QString& runtimeWebEngineVersion, QString* diagnostic) {
    if (iid != QStringLiteral("io.github.vladush.WebEnginePluginInterface/1.0")) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("Incompatible WebEngine plugin interface: %1").arg(iid);
        }
        return false;
    }
    if (pluginAbi != 1) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("Incompatible WebEngine plugin ABI version %1 (expected 1)").arg(pluginAbi);
        }
        return false;
    }
    const QVersionNumber hostQt = QVersionNumber::fromString(hostQtVersion);
    const QVersionNumber pluginQt = QVersionNumber::fromString(pluginQtVersion);
    if (pluginQt.isNull() || hostQt.isNull() || pluginQt.segmentCount() < 2 || hostQt.segmentCount() < 2 ||
        pluginQt.majorVersion() != hostQt.majorVersion() || pluginQt.minorVersion() != hostQt.minorVersion()) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("Incompatible Qt library for WebEngine plugin (plugin Qt %1, host Qt %2)")
                              .arg(pluginQtVersion, hostQtVersion);
        }
        return false;
    }
    if (!runtimeWebEngineVersion.isEmpty()) {
        const QVersionNumber runtimeWe = QVersionNumber::fromString(runtimeWebEngineVersion);
        if (runtimeWe.isNull() || runtimeWe.segmentCount() < 2 ||
            runtimeWe.majorVersion() != hostQt.majorVersion() ||
            runtimeWe.minorVersion() != hostQt.minorVersion()) {
            if (diagnostic != nullptr) {
                *diagnostic = QStringLiteral("Incompatible Qt WebEngine runtime %1 (host Qt %2)")
                                  .arg(runtimeWebEngineVersion, hostQtVersion);
            }
            return false;
        }
    }
    return true;
}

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
