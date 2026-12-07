#pragma once
#include <QObject>
#include <QString>
#include <memory>

class QPluginLoader;
class QQmlEngine;

namespace shellstead {

struct WebEnginePluginStatus {
    bool available = false;
    bool disabled = false;
    bool failed = false;
    bool versionMismatch = false;
    QString pluginPath;
    QString overlayUrl;
    QString qmlImportPath;
    QString qtRuntimeVersion;
    QString webEngineVersion;
    QString chromiumVersion;
    QString pluginQtVersion;
    QString pluginAppVersion;
    QString summary;
    QString diagnostic;
    std::shared_ptr<QPluginLoader> loader;
};

class WebEnginePluginInterface {
public:
    WebEnginePluginInterface() = default;
    virtual ~WebEnginePluginInterface() = default;
    WebEnginePluginInterface(const WebEnginePluginInterface&) = delete;
    WebEnginePluginInterface& operator=(const WebEnginePluginInterface&) = delete;
    WebEnginePluginInterface(WebEnginePluginInterface&&) = delete;
    WebEnginePluginInterface& operator=(WebEnginePluginInterface&&) = delete;

    [[nodiscard]] virtual bool initializeBeforeApplication(
        const QString& pluginDir, QString* qmlImportPath, QString* diagnostic) = 0;
};

[[nodiscard]] bool webengine_plugin_compatible(
    const QString& iid, int pluginAbi, const QString& pluginQtVersion, const QString& hostQtVersion,
    const QString& runtimeWebEngineVersion = {}, QString* diagnostic = nullptr);
[[nodiscard]] QString format_webengine_summary(const WebEnginePluginStatus& status);
[[nodiscard]] WebEnginePluginStatus load_webengine_plugin_before_application(
    const char* argv0, const QString& cliOverride = {}, const QString& cliFlag = {});
void configure_webengine_qml_engine(QQmlEngine& engine, const WebEnginePluginStatus& status);

} // namespace shellstead

Q_DECLARE_INTERFACE(shellstead::WebEnginePluginInterface, "io.github.vladush.WebEnginePluginInterface/1.0")
