#include "bridge.hpp"
#include "gui_layout_store.hpp"
#include "hotkey.hpp"
#include "layer_shell.hpp"
#include "shellstead/ipc.hpp"
#include "terminal_item.hpp"
#include "webengine_plugin.hpp"
#include "window_activation.hpp"
#include <CLI/CLI.hpp>
#include <QApplication>
#include <QByteArray>
#include <QIcon>
#include <QPointer>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QtLogging>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <iostream>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#ifdef Q_OS_WIN
#include <cstdio>
#include <tuple>
#include <windows.h>
#endif

namespace {

std::atomic<QtMessageHandler> &previousQtMessageHandler() {
  static std::atomic<QtMessageHandler> previous{nullptr};
  return previous;
}

void filterHostPortalWarning(QtMsgType type, const QMessageLogContext &context,
                             const QString &message) {
  // Suppress benign host-portal registration warnings when uninstalled or
  // launched inside a parent app scope.
  if (type == QtWarningMsg && context.category != nullptr &&
      qstrcmp(context.category, "qt.qpa.services") == 0 &&
      (message.contains(QStringLiteral(
           "App info not found for 'io.github.vladush.Shellstead'")) ||
       message.contains(QStringLiteral(
           "Connection already associated with an application ID")))) {
    return;
  }
  if (auto *prev = previousQtMessageHandler().load(std::memory_order_acquire);
      prev != nullptr) {
    prev(type, context, message);
    return;
  }
  static std::mutex outputMutex;
  const std::scoped_lock<std::mutex> lock(outputMutex);
  std::cerr << qFormatLogMessage(type, context, message).toStdString() << '\n';
}

struct ScopedQtMessageFilter {
  ScopedQtMessageFilter() {
    previousQtMessageHandler().store(
        qInstallMessageHandler(filterHostPortalWarning),
        std::memory_order_release);
  }
  ~ScopedQtMessageFilter() {
    qInstallMessageHandler(previousQtMessageHandler().exchange(
        nullptr, std::memory_order_acq_rel));
  }
  ScopedQtMessageFilter(const ScopedQtMessageFilter &) = delete;
  ScopedQtMessageFilter &operator=(const ScopedQtMessageFilter &) = delete;
  ScopedQtMessageFilter(ScopedQtMessageFilter &&) = delete;
  ScopedQtMessageFilter &operator=(ScopedQtMessageFilter &&) = delete;
};

class QuickSignalRelay final : public QObject {
  Q_OBJECT
public:
  explicit QuickSignalRelay(std::function<void()> callback,
                            QObject *parent = nullptr)
      : QObject(parent), callback_(std::move(callback)) {}
public slots:
  void trigger() {
    if (callback_)
      callback_();
  }
private:
  std::function<void()> callback_;
};

} // namespace

int main(int argc, char **argv) {
#ifdef Q_OS_WIN
  const auto missing_std_handle = [](DWORD which) {
    const HANDLE handle = GetStdHandle(which);
    return handle == nullptr || handle == INVALID_HANDLE_VALUE;
  };
  const bool needOut = missing_std_handle(STD_OUTPUT_HANDLE);
  const bool needErr = missing_std_handle(STD_ERROR_HANDLE);
  if ((needOut || needErr) && AttachConsole(ATTACH_PARENT_PROCESS) != 0) {
    SetConsoleOutputCP(CP_UTF8);
    FILE *stream = nullptr;
    if (needOut)
      std::ignore = freopen_s(&stream, "CONOUT$", "w", stdout);
    if (needErr)
      std::ignore = freopen_s(&stream, "CONOUT$", "w", stderr);
  }
#endif
  CLI::App cli{"shellstead native terminal"};
  argv = cli.ensure_utf8(argv);
  cli.set_version_flag("--version", SHELLSTEAD_VERSION);
  std::string endpoint, token_file, window, screenshot, graphics = "auto",
                                                        webengine_override;
  bool no_start = false, tcp_only = false, no_webengine = false;
  bool tray_mode = false, quick_mode = false, no_animations = false;
#ifdef Q_OS_WIN
  bool unix_socket = false;
#endif
  int quit_after = 0;
  cli.add_option("--socket", endpoint);
  cli.add_option("--token-file", token_file);
  cli.add_option("--window", window);
  cli.add_flag("--no-start", no_start);
  cli.add_flag("--tray,--start-hidden", tray_mode,
               "Start hidden in the system tray without showing the main window");
  cli.add_flag("--quick", quick_mode,
               "Toggle or open the drop-down Quick Terminal");
  cli.add_flag("--no-animations", no_animations,
               "Disable Quick Terminal slide animations");
  [[maybe_unused]] auto *tcp_only_flag = cli.add_flag("--tcp-only", tcp_only);
#ifdef Q_OS_WIN
  auto *unix_socket_flag = cli.add_flag("--unix-socket", unix_socket,
                                        "Use AF_UNIX instead of the default "
                                        "authenticated loopback TCP transport");
  tcp_only_flag->excludes(unix_socket_flag);
  unix_socket_flag->excludes(tcp_only_flag);
#endif
  auto *no_webengine_flag =
      cli.add_flag("--no-webengine", no_webengine,
                   "Disable loading the optional Qt WebEngine plugin");
  cli.add_option(
         "--webengine", webengine_override,
         "Override WebEngine plugin loading (auto, off, or plugin path)")
      ->excludes(no_webengine_flag);
  cli.add_option("--quit-after", quit_after)->check(CLI::NonNegativeNumber);
  cli.add_option("--screenshot", screenshot);
  cli.add_option("--graphics", graphics)
      ->check(CLI::IsMember(
          {"auto", "vulkan", "opengl", "d3d11", "d3d12", "metal"}));
  CLI11_PARSE(cli, argc, argv);
#ifdef Q_OS_WIN
  // Windows AF_UNIX peer-credential support varies by OS build. Use the
  // already-supported authenticated loopback transport unless explicitly opted
  // out.
  if (!unix_socket)
    tcp_only = true;
#endif
  // CLI11 has consumed our options; Qt should not reinterpret them.
  const std::span<char *> cli_args(
      argv, argc > 0 ? static_cast<std::size_t>(argc) : 0U);
  std::string fallback_program = "shellstead";
  char *const program_name = (!cli_args.empty() && cli_args.front() != nullptr)
                                 ? cli_args.front()
                                 : fallback_program.data();
  int qt_argc = 1;
  std::array<char *, 2> qt_argv{program_name, nullptr};
  const ScopedQtMessageFilter qtMessageFilter;
  const QString cliWebengineOverride =
      no_webengine ? QStringLiteral("off")
                   : QString::fromStdString(webengine_override);
  const QString cliWebengineFlag =
      no_webengine
          ? QStringLiteral("--no-webengine")
          : (!webengine_override.empty() ? QStringLiteral("--webengine")
                                         : QString{});
  const auto webenginePlugin =
      shellstead::load_webengine_plugin_before_application(
          program_name, cliWebengineOverride, cliWebengineFlag);
  QApplication app(qt_argc, qt_argv.data());
  app.setApplicationName("shellstead");
  app.setOrganizationName("shellstead");
  app.setApplicationDisplayName("Shellstead");
  app.setApplicationVersion(SHELLSTEAD_FULL_VERSION);
  app.setDesktopFileName("io.github.vladush.Shellstead");
  app.setWindowIcon(
      QIcon(":/packaging/linux/io.github.vladush.Shellstead.svg"));
  QQuickStyle::setStyle("Fusion");
  if (graphics != "auto")
    qputenv("QSG_RHI_BACKEND", QByteArray::fromStdString(graphics));
  qmlRegisterType<TerminalItem>("Shellstead", 1, 0, "TerminalSurface");
  qmlRegisterUncreatableType<Bridge>("Shellstead", 1, 0, "Bridge",
                                     "Provided by the application");
  try {
    if (endpoint.empty())
      endpoint = shellstead::default_socket();
    std::string token;
    if (token_file.empty())
      token_file = shellstead::environment_value("SHELLSTEAD_TOKEN_FILE");
    auto read_token = [&] {
      token = token_file.empty() ? "" : shellstead::read_token(token_file);
    };
    if (endpoint.starts_with("tcp://"))
      read_token();
    const auto socket_path = endpoint;
    const auto ready_file = socket_path + ".ready.json";
    if (tcp_only && !endpoint.starts_with("tcp://")) {
      if (token_file.empty())
        token_file = shellstead::fs_string(
            shellstead::fs_path(socket_path).parent_path() /
            "shellstead.token");
      std::error_code ec;
      if (std::filesystem::exists(shellstead::fs_path(ready_file), ec)) {
        try {
          endpoint = shellstead::read_ready_endpoint(ready_file, true);
          read_token();
        } catch (const std::exception &error) {
          std::cerr << "Note: ignoring stale or malformed readiness metadata: "
                    << error.what() << '\n';
          endpoint = socket_path;
          token.clear();
        }
      }
    }
    if (tcp_only && !endpoint.starts_with("tcp://") && no_start) {
      throw std::runtime_error(
          "no authenticated TCP daemon is available; omit --no-start to launch "
          "one, or use --unix-socket");
    }
    auto available = [&] {
      try {
        shellstead::Json request = {{"cmd", "tree"}};
        if (!token.empty())
          request.emplace("token", token);
        return shellstead::parse_json_bounded(
                   shellstead::rpc(endpoint, request, 1))
            .value("ok", false);
      } catch (...) {
        return false;
      }
    };
    const bool needs_tcp_endpoint = tcp_only && !endpoint.starts_with("tcp://");
    if ((needs_tcp_endpoint || !available()) && !no_start &&
        !socket_path.starts_with("tcp://")) {
      // Remove any stale ready file and reset endpoint before starting a fresh
      // daemon so the poll loop never probes a dead port while waiting.
      std::error_code rm_ec;
      std::filesystem::remove(shellstead::fs_path(ready_file), rm_ec);
      if (tcp_only) {
        endpoint = socket_path;
        token.clear();
      }
      auto executable =
          QCoreApplication::applicationDirPath() + "/shellstead-muxd";
#ifdef Q_OS_WIN
      executable += ".exe";
#endif
      shellstead::private_directory(shellstead::fs_string(
          shellstead::fs_path(socket_path).parent_path()));
      QStringList arguments{
          "--socket",
          QString::fromStdString(socket_path),
          "--ready-file",
          QString::fromStdString(ready_file),
          "--layout-file",
          QString::fromStdString(socket_path + ".layout.json")};
      if (tcp_only)
        arguments << "--tcp-only" << "--tcp-port" << "0" << "--token-file"
                  << QString::fromStdString(token_file);
      QProcess daemon;
      daemon.setProgram(executable);
      daemon.setArguments(arguments);
      daemon.setStandardOutputFile(QString::fromStdString(socket_path + ".log"),
                                   QIODevice::Append);
      daemon.setStandardErrorFile(QString::fromStdString(socket_path + ".log"),
                                  QIODevice::Append);
#ifdef Q_OS_WIN
      daemon.setCreateProcessArgumentsModifier(
          [](QProcess::CreateProcessArguments *args) {
            args->flags &= ~static_cast<unsigned long>(CREATE_NEW_CONSOLE);
            args->flags |= CREATE_NO_WINDOW;
          });
#endif
      if (!daemon.startDetached())
        throw std::runtime_error("could not start shellstead-muxd");
      for (int i = 0; i < 100; ++i) {
        if (tcp_only &&
            std::filesystem::exists(shellstead::fs_path(ready_file))) {
          try {
            endpoint = shellstead::read_ready_endpoint(ready_file, true);
            read_token();
          } catch (...) {
          }
        }
        if ((!tcp_only || endpoint.starts_with("tcp://")) && available())
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
    }
    if (tcp_only && !endpoint.starts_with("tcp://")) {
      throw std::runtime_error(
          "could not start authenticated TCP daemon; see " + socket_path +
          ".log");
    }
    if (quick_mode && window.empty()) {
      try {
        shellstead::Json listReq = {{"cmd", "window.list"}};
        if (!token.empty())
          listReq.emplace("token", token);
        const auto listResp = shellstead::parse_json_bounded(
            shellstead::rpc(endpoint, listReq, 2));
        if (listResp.value("ok", false)) {
          int attachedClients = 0;
          const auto &resultObj = listResp.value("result", shellstead::Json::object());
          if (resultObj.contains("windows") && resultObj.at("windows").is_array()) {
            for (const auto &winEntry : resultObj.at("windows")) {
              attachedClients += winEntry.value("clients", 0);
            }
          }
          if (attachedClients > 0) {
            shellstead::Json quickArgs = {{"mode", "toggle"}};
            const auto xdgToken = qgetenv("XDG_ACTIVATION_TOKEN");
            if (!xdgToken.isEmpty() && xdgToken.size() <= 512) {
              quickArgs.emplace("activationToken", xdgToken.toStdString());
            }
            shellstead::Json quickReq = {{"cmd", "quick"}, {"args", std::move(quickArgs)}};
            if (!token.empty())
              quickReq.emplace("token", token);
            const auto quickResp = shellstead::parse_json_bounded(
                shellstead::rpc(endpoint, quickReq, 5));
            if (quickResp.value("ok", false))
              return 0;
          }
        }
      } catch (...) {
      }
    }
    const bool start_hidden = tray_mode || quick_mode;
    if (tray_mode && !quick_mode && !QSystemTrayIcon::isSystemTrayAvailable()) {
      std::cerr << "Note: system tray is not currently available; keeping "
                   "background shortcut listener active.\n";
    }
    if (start_hidden) {
      QGuiApplication::setQuitOnLastWindowClosed(false);
    }
    const QString guiLayoutPath =
        shellstead::default_gui_layout_path(socket_path, token_file);
    const std::string bridgeReadyFile =
        (tcp_only && !socket_path.starts_with("tcp://")) ? ready_file : std::string{};
    Bridge bridge(endpoint, token, window, webenginePlugin.available,
                  webenginePlugin.overlayUrl, webenginePlugin.summary,
                  webenginePlugin.webEngineVersion,
                  webenginePlugin.versionMismatch, webenginePlugin.failed,
                  guiLayoutPath, bridgeReadyFile,
                  token_file);
    if (no_animations || quit_after > 0) {
      bridge.setAnimationsEnabled(false);
    }
    QObject::connect(&bridge, &Bridge::windowClosedRequested, &app,
                     &QCoreApplication::quit);
    QObject::connect(
        &bridge, &Bridge::commandFinished, &app,
        [&](const QString &command, const QVariantMap &response) {
          if (command != "window.new")
            return;
          const auto id =
              response.value("result").toMap().value("id").toString();
          if (id.isEmpty())
            return;
          QStringList arguments{"--socket", QString::fromStdString(endpoint),
                                "--window", id, "--no-start"};
          if (!token_file.empty())
            arguments << "--token-file" << QString::fromStdString(token_file);
#ifdef Q_OS_WIN
          if (unix_socket)
            arguments << "--unix-socket";
#endif
          if (graphics != "auto")
            arguments << "--graphics" << QString::fromStdString(graphics);
          if (no_animations)
            arguments << "--no-animations";
          if (no_webengine)
            arguments << "--no-webengine";
          else if (!webengine_override.empty())
            arguments << "--webengine"
                      << QString::fromStdString(webengine_override);
          if (!QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                       arguments))
            std::cerr << "Could not open the new window; attach with --window "
                      << id.toStdString() << '\n';
        });
    QQmlApplicationEngine engine;
    shellstead::configure_webengine_qml_engine(engine, webenginePlugin);
    engine.rootContext()->setContextProperty("shellsteadStartHidden", start_hidden);
    engine.rootContext()->setContextProperty("controller", &bridge);
    engine.load(QUrl("qrc:/src/gui/qml/Main.qml"));
    if (engine.rootObjects().isEmpty())
      return 1;
    auto *mainWindow =
        qobject_cast<QQuickWindow *>(engine.rootObjects().front());
    if (!mainWindow)
      return 1;
    QObject::connect(&bridge, &Bridge::windowActivationRequested, mainWindow,
                     [mainWindow] {
                       shellstead::activate_window_preserving_state(mainWindow);
                     });
    QString activationToken;
    QTimer activationExpiry;
    activationExpiry.setSingleShot(true);
    activationExpiry.setInterval(5000);
    QObject::connect(&activationExpiry, &QTimer::timeout, &activationExpiry,
                     [&] { activationToken.clear(); });
    GlobalHotkey hotkey([&](const QString &shortcutToken) {
      activationToken = bridge.quickVisible() ? QString{} : shortcutToken;
      activationExpiry.start();
      bridge.toggleQuick();
    });
    auto syncHotkeyBridgeState = [&] {
      const QString desc = hotkey.triggerDescription();
      if (!desc.isEmpty())
        bridge.setQuickShortcutDisplay(desc);
      bridge.setCanConfigureGlobalShortcut(hotkey.canConfigurePortal());
      bridge.setGlobalShortcutActive(hotkey.registered());
    };
    syncHotkeyBridgeState();
    QObject::connect(&hotkey, &GlobalHotkey::triggerDescriptionChanged, &bridge,
                     [&](const QString &) { syncHotkeyBridgeState(); });
    QObject::connect(&hotkey, &GlobalHotkey::canConfigurePortalChanged, &bridge,
                     [&](bool) { syncHotkeyBridgeState(); });
    QObject::connect(&hotkey, &GlobalHotkey::registrationChanged, &bridge,
                     [&](bool) { syncHotkeyBridgeState(); });
    QObject::connect(&bridge, &Bridge::configureGlobalShortcutRequested,
                     &hotkey, [&] {
                       hotkey.configurePortalShortcuts();
                     });
    QObject::connect(
        &hotkey, &GlobalHotkey::unavailable, &app, [&](const QString &reason) {
          const QString display = hotkey.triggerDescription().isEmpty()
                                      ? QStringLiteral("Ctrl+`")
                                      : hotkey.triggerDescription();
          if (reason.contains(QStringLiteral("App info not found"))) {
            std::cerr
                << "Note: desktop entry 'io.github.vladush.Shellstead.desktop' "
                   "is not installed; "
                   "global hotkey is inactive, "
                << display.toStdString()
                << " works while the app is focused.\n";
            return;
          }
          std::cerr << reason.toStdString() << "; " << display.toStdString()
                    << " works while the app is focused.\n";
        });
    auto *quick = engine.rootObjects().front()->findChild<QQuickWindow *>(
        "quickWindow");
    auto configureLayerShell = [&] {
      if (!quick || !shellstead::layer_shell_available()) {
        bridge.setLayerShellActive(false);
        return;
      }
      const QVariantMap prefs = bridge.quickPrefs();
      const QScreen *screen =
          quick->screen() ? quick->screen() : QGuiApplication::primaryScreen();
      const QRect avail = screen ? screen->availableGeometry() : QRect(0, 0, 1280, 720);
      const int wPct = std::clamp(prefs.value(QStringLiteral("widthPercent"), 90).toInt(), 40, 100);
      const int hPct = std::clamp(prefs.value(QStringLiteral("heightPercent"), 48).toInt(), 20, 90);
      shellstead::QuickLayerOptions opts;
      opts.widthPx = std::max(std::min(480, avail.width()), (avail.width() * wPct) / 100);
      opts.heightPx = std::max(std::min(220, avail.height()), (avail.height() * hPct) / 100);
      opts.align = prefs.value(QStringLiteral("align"), QStringLiteral("center")).toString();
      opts.followCursorScreen = prefs.value(QStringLiteral("followCursorScreen"), true).toBool();
      opts.explicitScreen = quick->screen();
      bridge.setLayerShellActive(shellstead::configure_quick_layer_shell(quick, opts));
    };
    configureLayerShell();

    QString lastHotkey = bridge.quickPrefs().value(QStringLiteral("hotkey"), QStringLiteral("Ctrl+`")).toString();
    QString lastLayerAlign = bridge.quickPrefs().value(QStringLiteral("align"), QStringLiteral("center")).toString();
    bool lastLayerFollow = bridge.quickPrefs().value(QStringLiteral("followCursorScreen"), true).toBool();
    QObject::connect(&bridge, &Bridge::stateChanged, &app, [&] {
      const QVariantMap prefs = bridge.quickPrefs();
      const bool closeToTray = prefs.value(QStringLiteral("closeToTray"), false).toBool();
      QGuiApplication::setQuitOnLastWindowClosed(!(start_hidden || closeToTray));
      const QString nextHotkey = prefs.value(QStringLiteral("hotkey"), QStringLiteral("Ctrl+`")).toString();
      if (!nextHotkey.isEmpty() && nextHotkey != lastHotkey) {
        lastHotkey = nextHotkey;
        hotkey.setShortcut(nextHotkey);
        syncHotkeyBridgeState();
      }
      const QString nextAlign = prefs.value(QStringLiteral("align"), QStringLiteral("center")).toString();
      const bool nextFollow = prefs.value(QStringLiteral("followCursorScreen"), true).toBool();
      if (nextAlign != lastLayerAlign || nextFollow != lastLayerFollow) {
        lastLayerAlign = nextAlign;
        lastLayerFollow = nextFollow;
        if (quick && !quick->isVisible())
          configureLayerShell();
      }
    });

    auto activateQuick = [&, quick] {
      if (!quick)
        return;
      if (activationToken.isEmpty()) {
        quick->requestActivate();
        return;
      }
      const auto xdgToken = std::exchange(activationToken, {});
      activationExpiry.stop();
      // Qt's Wayland shell consumes XDG_ACTIVATION_TOKEN synchronously in
      // requestActivate. Do not leave it set for another window/child.
      const auto previous = qgetenv("XDG_ACTIVATION_TOKEN");
      qputenv("XDG_ACTIVATION_TOKEN", xdgToken.toUtf8());
      quick->requestActivate();
      if (previous.isNull())
        qunsetenv("XDG_ACTIVATION_TOKEN");
      else
        qputenv("XDG_ACTIVATION_TOKEN", previous);
    };
    QuickSignalRelay quickActivationRelay(activateQuick, &hotkey);
    if (quick) {
      if (quick->metaObject()->indexOfSignal("needsActivation()") >= 0) {
        QObject::connect(quick, SIGNAL(needsActivation()), &quickActivationRelay,
                         SLOT(trigger()));
      }
      QObject::connect(quick, &QWindow::visibleChanged, &hotkey,
                       [&](bool visible) {
                         if (visible && !activationToken.isEmpty())
                           activateQuick();
                       });
    }
    QObject::connect(&bridge, &Bridge::quickActivationTokenReceived, &hotkey,
                     [&, quick](const QString &remoteToken) {
                       if (remoteToken.isEmpty())
                         return;
                       activationToken = remoteToken;
                       activationExpiry.start();
                       if (quick && quick->isVisible())
                         activateQuick();
                     });
#ifdef Q_OS_MACOS
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &bridge,
                     [&](Qt::ApplicationState state) {
                       if (state == Qt::ApplicationActive || !bridge.quickVisible())
                         return;
                       const QVariantMap prefs = bridge.quickPrefs();
                       if (prefs.value(QStringLiteral("pinned"), false).toBool())
                         return;
                       if (!prefs.value(QStringLiteral("autoHideOnBlur"), true).toBool())
                         return;
                       bridge.command(QStringLiteral("quick"),
                                      {{QStringLiteral("mode"), QStringLiteral("off")}});
                     });
#endif
    if (quick_mode) {
      const auto xdgToken = qgetenv("XDG_ACTIVATION_TOKEN");
      if (!xdgToken.isEmpty() && xdgToken.size() <= 512) {
        activationToken = QString::fromUtf8(xdgToken);
        activationExpiry.start();
      }
      bridge.command(QStringLiteral("quick"),
                     {{QStringLiteral("mode"), QStringLiteral("on")}});
    }
    const QPointer<QQuickWindow> safeWindow(mainWindow);
    if (quit_after > 0)
      QTimer::singleShot(quit_after, &app, [&app, safeWindow, &screenshot] {
        if (!screenshot.empty() && safeWindow && safeWindow->isVisible())
          if (!safeWindow->grabWindow().save(
                  QString::fromStdString(screenshot)))
            std::cerr << "Screenshot save failed\n";
        app.quit();
      });
    return app.exec();
  } catch (const std::exception &error) {
    std::cerr << "shellstead: " << error.what() << '\n';
    return 1;
  }
}

#include "main.moc"
