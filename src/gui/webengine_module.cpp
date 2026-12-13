#include "webengine_plugin.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QLibraryInfo>
#include <QObject>
#include <QStringList>
#include <memory>

#ifdef SHELLSTEAD_HAVE_QT_WEBENGINE_DEV
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#endif

namespace {

bool has_qt_webengine_qml_module(const QString& importDir) {
    const QString base = QDir(importDir).filePath(QStringLiteral("QtWebEngine"));
    if (!QFileInfo::exists(QDir(base).filePath(QStringLiteral("qmldir")))) {
        return false;
    }
    if (!QFileInfo::exists(QDir(base).filePath(QStringLiteral("ControlsDelegates/qmldir")))) {
        return false;
    }
#ifdef __linux__
    const QString pluginFile = QDir(base).filePath(QStringLiteral("libqtwebenginequickplugin.so"));
    if (!QFileInfo::exists(pluginFile)) {
        return false;
    }
#endif
    return true;
}

QString find_qt_webengine_qml_import_dir(const QString& pluginDir) {
    QStringList candidates;
    for (const char* envVar : {"QML_IMPORT_PATH", "QML2_IMPORT_PATH"}) {
        const QString val = qEnvironmentVariable(envVar);
        if (!val.isEmpty()) {
            candidates << val.split(QDir::listSeparator(), Qt::SkipEmptyParts);
        }
    }
    candidates << QDir(pluginDir).filePath(QStringLiteral("qml"));
    candidates << QLibraryInfo::path(QLibraryInfo::QmlImportsPath);
#ifdef __linux__
    candidates << QStringLiteral("/usr/lib/x86_64-linux-gnu/qt6/qml")
               << QStringLiteral("/usr/lib/aarch64-linux-gnu/qt6/qml")
               << QStringLiteral("/usr/lib/qt6/qml")
               << QStringLiteral("/usr/lib64/qt6/qml");
#endif
    candidates.removeDuplicates();

    for (const QString& dir : candidates) {
        if (!dir.isEmpty() && has_qt_webengine_qml_module(dir)) {
            return dir;
        }
    }
    return {};
}

bool ensure_chromium_runtime_paths(const QString& pluginDir, QString* diagnostic) {
#ifdef __linux__
    auto existingFile = [](const QString& path) {
        const QFileInfo info(path);
        return info.exists() && info.isFile() && info.isExecutable();
    };
    const QString bundledProcess = QDir(pluginDir).filePath(QStringLiteral("libexec/QtWebEngineProcess"));
    const QString qtLibexecProcess = QDir(QLibraryInfo::path(QLibraryInfo::LibraryExecutablesPath))
                                         .filePath(QStringLiteral("QtWebEngineProcess"));
    if (qEnvironmentVariableIsEmpty("QTWEBENGINEPROCESS_PATH")) {
        if (existingFile(bundledProcess)) {
            qputenv("QTWEBENGINEPROCESS_PATH", bundledProcess.toUtf8());
        } else if (!existingFile(qtLibexecProcess)) {
            for (const QString& candidate : {
                     QStringLiteral("/usr/lib/qt6/libexec/QtWebEngineProcess"),
                     QStringLiteral("/usr/lib/x86_64-linux-gnu/qt6/libexec/QtWebEngineProcess"),
                     QStringLiteral("/usr/lib/aarch64-linux-gnu/qt6/libexec/QtWebEngineProcess"),
                     QStringLiteral("/usr/libexec/qt6/QtWebEngineProcess"),
                 }) {
                if (existingFile(candidate)) {
                    qputenv("QTWEBENGINEPROCESS_PATH", candidate.toUtf8());
                    break;
                }
            }
        }
    }

    const QString envProcess = qEnvironmentVariable("QTWEBENGINEPROCESS_PATH");
    const bool haveProcess = (!envProcess.isEmpty() && existingFile(envProcess)) ||
                             existingFile(bundledProcess) || existingFile(qtLibexecProcess);
    if (!haveProcess) {
        if (diagnostic != nullptr) {
            *diagnostic = QStringLiteral("QtWebEngineProcess executable not found");
        }
        return false;
    }

    const QString bundledResources = QDir(pluginDir).filePath(QStringLiteral("resources/qtwebengine_resources.pak"));
    const QString qtResources = QDir(QLibraryInfo::path(QLibraryInfo::DataPath))
                                    .filePath(QStringLiteral("resources/qtwebengine_resources.pak"));
    if (qEnvironmentVariableIsEmpty("QTWEBENGINE_RESOURCES_PATH")) {
        if (QFileInfo::exists(bundledResources)) {
            qputenv("QTWEBENGINE_RESOURCES_PATH", QDir(pluginDir).filePath(QStringLiteral("resources")).toUtf8());
        } else if (!QFileInfo::exists(qtResources)) {
            for (const QString& candidate : {QStringLiteral("/usr/share/qt6/resources"),
                                             QStringLiteral("/usr/share/qt6/webengine")}) {
                if (QFileInfo::exists(QDir(candidate).filePath(QStringLiteral("qtwebengine_resources.pak")))) {
                    qputenv("QTWEBENGINE_RESOURCES_PATH", candidate.toUtf8());
                    break;
                }
            }
        }
    }

    const QString bundledLocales = QDir(pluginDir).filePath(QStringLiteral("translations/qtwebengine_locales"));
    const QString qtLocales = QDir(QLibraryInfo::path(QLibraryInfo::TranslationsPath))
                                  .filePath(QStringLiteral("qtwebengine_locales"));
    if (qEnvironmentVariableIsEmpty("QTWEBENGINE_LOCALES_PATH")) {
        if (QFileInfo::exists(bundledLocales)) {
            qputenv("QTWEBENGINE_LOCALES_PATH", bundledLocales.toUtf8());
        } else if (!QFileInfo::exists(qtLocales)) {
            const QString systemLocales = QStringLiteral("/usr/share/qt6/translations/qtwebengine_locales");
            if (QFileInfo::exists(systemLocales)) {
                qputenv("QTWEBENGINE_LOCALES_PATH", systemLocales.toUtf8());
            }
        }
    }
#else
    Q_UNUSED(pluginDir);
    Q_UNUSED(diagnostic);
#endif
    return true;
}

class ShellsteadWebEnginePlugin final : public QObject, public shellstead::WebEnginePluginInterface {
    Q_OBJECT
    Q_INTERFACES(shellstead::WebEnginePluginInterface)
    Q_PLUGIN_METADATA(IID "io.github.vladush.WebEnginePluginInterface/1.0" FILE "webengine_metadata.json")

public:
    [[nodiscard]] bool initializeBeforeApplication(
        const QString& pluginDir, QString* qmlImportPath, QString* diagnostic) override {
        const QString qmlDir = find_qt_webengine_qml_import_dir(pluginDir);
        if (qmlDir.isEmpty()) {
            if (diagnostic != nullptr) {
                *diagnostic = QStringLiteral("QtWebEngine QML module not found");
            }
            return false;
        }
        if (!ensure_chromium_runtime_paths(pluginDir, diagnostic)) {
            return false;
        }

        QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts, true);
#ifdef SHELLSTEAD_HAVE_QT_WEBENGINE_DEV
        QtWebEngineQuick::initialize();
#else
        if (!webEngineQuickLib_) {
            const QString bundled = QDir(pluginDir).filePath(
                QStringLiteral("lib/libQt6WebEngineQuick.so.6"));
            if (QFileInfo::exists(bundled)) {
                webEngineQuickLib_ = std::make_unique<QLibrary>(bundled);
                if (webEngineQuickLib_->load()) {
                    // Bundled private-Qt WebEngine runtime.
                }
            }
            if (!webEngineQuickLib_ || !webEngineQuickLib_->isLoaded()) {
                webEngineQuickLib_ = std::make_unique<QLibrary>(QStringLiteral("Qt6WebEngineQuick"), 6);
            }
            if (!webEngineQuickLib_->load()) {
                webEngineQuickLib_ = std::make_unique<QLibrary>(QStringLiteral("Qt6WebEngineQuick"));
                if (!webEngineQuickLib_->load()) {
                    if (diagnostic != nullptr) {
                        *diagnostic = webEngineQuickLib_->errorString();
                    }
                    webEngineQuickLib_.reset();
                    return false;
                }
            }
        }
#ifdef _MSC_VER
        QFunctionPointer initFn = webEngineQuickLib_->resolve("?initialize@QtWebEngineQuick@@YAXXZ");
#else
        QFunctionPointer initFn = webEngineQuickLib_->resolve("_ZN16QtWebEngineQuick10initializeEv");
#endif
        if (initFn == nullptr) {
            if (diagnostic != nullptr) {
                *diagnostic = QStringLiteral("QtWebEngineQuick::initialize symbol not found in loaded Qt6WebEngineQuick");
            }
            return false;
        }
        initFn();
#endif

        if (qmlImportPath != nullptr && qmlDir != QLibraryInfo::path(QLibraryInfo::QmlImportsPath)) {
            *qmlImportPath = qmlDir;
        }
        return true;
    }

private:
#ifndef SHELLSTEAD_HAVE_QT_WEBENGINE_DEV
    std::unique_ptr<QLibrary> webEngineQuickLib_;
#endif
};

} // namespace

#include "webengine_module.moc"
