#include "bridge.hpp"
#include "gui_layout_store.hpp"
#include "hotkey.hpp"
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
#include <QTimer>
#include <QtLogging>
#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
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
#ifdef Q_OS_WIN
  bool unix_socket = false;
#endif
  int quit_after = 0;
  cli.add_option("--socket", endpoint);
  cli.add_option("--token-file", token_file);
  cli.add_option("--window", window);
  cli.add_flag("--no-start", no_start);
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
        if (endpoint.starts_with("tcp://") && available())
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
    }
    if (tcp_only && !endpoint.starts_with("tcp://")) {
      throw std::runtime_error(
          "could not start authenticated TCP daemon; see " + socket_path +
          ".log");
    }
    const QString guiLayoutPath =
        shellstead::default_gui_layout_path(socket_path, token_file);
    Bridge bridge(endpoint, token, window, webenginePlugin.available,
                  webenginePlugin.overlayUrl, webenginePlugin.summary,
                  webenginePlugin.webEngineVersion,
                  webenginePlugin.versionMismatch, webenginePlugin.failed,
                  guiLayoutPath, tcp_only ? ready_file : std::string{},
                  token_file);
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
    GlobalHotkey hotkey([&](const QString &token) {
      activationToken = bridge.quickVisible() ? QString{} : token;
      activationExpiry.start();
      bridge.toggleQuick();
    });
    QObject::connect(
        &hotkey, &GlobalHotkey::unavailable, &app, [](const QString &reason) {
          if (reason.contains(QStringLiteral("App info not found"))) {
            std::cerr
                << "Note: desktop entry 'io.github.vladush.Shellstead.desktop' "
                   "is not installed; "
                   "global hotkey is inactive, Ctrl+` works while the app is "
                   "focused.\n";
            return;
          }
          std::cerr << reason.toStdString()
                    << "; Ctrl+` works while the app is focused.\n";
        });
    if (auto *quick = engine.rootObjects().front()->findChild<QQuickWindow *>(
            "quickWindow")) {
      QObject::connect(quick, &QWindow::visibleChanged, &hotkey,
                       [&, quick](bool visible) {
                         if (!visible || activationToken.isEmpty())
                           return;
                         const auto token = std::exchange(activationToken, {});
                         activationExpiry.stop();
                         // Qt's Wayland shell consumes XDG_ACTIVATION_TOKEN
                         // synchronously in requestActivate. Do not leave it
                         // set for another window/child.
                         const auto previous = qgetenv("XDG_ACTIVATION_TOKEN");
                         qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
                         quick->requestActivate();
                         if (previous.isNull())
                           qunsetenv("XDG_ACTIVATION_TOKEN");
                         else
                           qputenv("XDG_ACTIVATION_TOKEN", previous);
                       });
    }
    const QPointer<QQuickWindow> safeWindow(mainWindow);
    if (quit_after > 0)
      QTimer::singleShot(quit_after, &app, [&app, safeWindow, &screenshot] {
        if (!screenshot.empty() && safeWindow)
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
