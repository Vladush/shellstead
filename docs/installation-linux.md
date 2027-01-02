# Install Shellstead on Kubuntu

The local amd64 packages are:

- `shellstead_0.5.0-19_amd64.deb`: base terminal GUI, daemon, CLI, desktop integration
  and Wayland/X11 platform support, with **no Chromium or Qt WebEngine dependency**
  (`Suggests: shellstead-webengine (= 0.5.0-19)`).
- `shellstead-webengine_0.5.0-19_amd64.deb`: optional add-on package providing the
  startup-loaded `shellstead-webengine.so` plugin and `WebOverlay.qml` for HTML and
  HTTP/HTTPS overlays. Release builds bundle the matching private Qt WebEngine runtime
  in this add-on; distro-Qt builds use Kubuntu's distribution Qt WebEngine packages.

When packaged against the distribution Qt (`--qt /usr`, tested on Kubuntu 26.04 with
Qt 6.10.2), both packages depend cleanly on system Qt libraries. When packaged against an
external Qt SDK, `shellstead` bundles a private Qt runtime under `/usr/lib/shellstead/`
and keeps Kubuntu's system Qt and graphics drivers distribution-managed. The optional
WebEngine add-on then bundles the matching private Qt WebEngine runtime instead of
requiring a second system Qt installation.

## Install and launch

Download the `.deb` file(s). In Dolphin, open `shellstead_0.5.0-19_amd64.deb` with
Discover and select **Install**. If your file association opens another application, use
**Open With → Discover**, or run this command in the directory containing the
downloaded file(s):

```sh
sudo apt install ./shellstead_0.5.0-19_amd64.deb
```

To enable optional HTML and HTTP/HTTPS overlays (`html-overlay`), install the add-on
package alongside the base package:

```sh
sudo apt install ./shellstead_0.5.0-19_amd64.deb ./shellstead-webengine_0.5.0-19_amd64.deb
```

Search the application menu for **Shellstead**, or find it in **System**. You can
pin its launcher to the Plasma task manager. Run `shellstead` from any terminal.
The package supplies an icon, desktop application ID and AppStream catalog so
desktop menus and Discover can identify it as the `shellstead` package.

The installation requires administrator authentication, like other system
packages. Run the application as your normal user. No service or autostart entry
is enabled, and no agent configuration is changed by installation.

The terminal currently has its own dark workspace interface. This package adds
normal desktop integration; it does not turn that interface into the Breeze theme.

## Files, sessions and control

| Item | Location / behavior |
|---|---|
| GUI command | `/usr/bin/shellstead` |
| Control command | `/usr/bin/shellsteadctl` |
| Private binaries, Qt, QML and plugins | `/usr/lib/shellstead/` |
| Optional WebEngine startup plugin (`shellstead-webengine`) | `/usr/lib/shellstead/webengine/` |
| Desktop entry | `/usr/share/applications/io.github.vladush.Shellstead.desktop` |
| Icon | `/usr/share/icons/hicolor/scalable/apps/io.github.vladush.Shellstead.svg` |
| Application metadata | `/usr/share/metainfo/` and `/usr/share/swcatalog/xml/shellstead.xml.gz` |
| Instructions, build manifest and notices | `/usr/share/doc/shellstead/` |
| Optional hook installer | `/usr/share/shellstead/scripts/install_hooks.py` |
| Default state | `${XDG_STATE_HOME:-$HOME/.local/state}/shellstead/` |

The socket, layout JSON, readiness file and diagnostic log live in the state
directory. Existing `SHELLSTEAD_SOCKET` / `SHELLSTEAD_STATE_DIR` variables and explicit
`--socket` options retain precedence.

Closing a window leaves its daemon and shells running. Reopening shellstead attaches
to those shells. To stop **all** sessions deliberately, first save any work in
them, then use:

```sh
shellsteadctl daemon stop
```

## Upgrade and remove

To upgrade a local build, stop its sessions when convenient, then install the
new `.deb` with `sudo apt install ./new-package.deb`. An already running daemon
continues executing the old binary until it is stopped; package scripts never
kill shells. No online update repository is registered by this local package.

Remove via Discover's installed-applications view or:

```sh
sudo apt remove shellstead
```

Stop sessions before removal if you want the daemon to exit. Removal leaves user
state intact. State files are not executable restore images: a reboot or daemon
exit ends live processes; saved layouts can start fresh shells on a later launch.

## Troubleshooting

- Pass `shellstead --no-webengine` or `shellstead --webengine off` to skip loading the
  optional WebEngine plugin on launch, or `--webengine PATH` (or `--webengine auto`) to
  load an alternate plugin build or override `SHELLSTEAD_WEBENGINE_PLUGIN=0`. Command-line
  options take precedence over `SHELLSTEAD_WEBENGINE_PLUGIN` and propagate to secondary
  windows opened with **Window +**. Set `SHELLSTEAD_WEBENGINE_PLUGIN=0` (or `off`) to
  disable startup loading via environment variable instead.
- Open **About Shellstead** (or check `"capabilities"` in `shellsteadctl version`) to see
  the active WebEngine state, Qt WebEngine and Chromium versions, any allowed same-minor
  Qt patch mismatch, whether WebEngine was disabled or not installed, or any load failure
  (Qt major/minor mismatches are rejected by `QPluginLoader` because `QtWebEngineCore` links
  minor-coupled `Qt_6_PRIVATE_API` symbols; same-minor patch updates remain compatible).
- Launch from a terminal to see errors; inspect `shellstead.sock.log` in the state
  directory for daemon errors.
- The normal GPU backend is selected by Qt. `shellstead --graphics opengl` selects
  OpenGL explicitly. The Qt software scenegraph cannot render the QRhi surface.
- To compare the X11 path on a Wayland desktop with Xwayland installed, use
  `QT_QPA_PLATFORM=xcb shellstead`. Native Wayland plugins are included in the package.
- On Wayland and Xwayland, shellstead registers the Quick Terminal shortcut
  (`` Ctrl+` `` preferred trigger) through `org.freedesktop.portal.GlobalShortcuts`
  over D-Bus using an exclusive lock so only one GUI instance holds the global
  binding at a time, and applies `XDG_ACTIVATION_TOKEN` when raising the Quick
  window; compositors that withhold or remap the binding still support the
  in-window `` Ctrl+` `` shortcut. When launching an uninstalled build directly from
  a build directory without `io.github.vladush.Shellstead.desktop` installed in
  `/usr/share/applications` or `~/.local/share/applications`, Shellstead
  suppresses Qt's host-portal warning and logs a single note that the desktop
  entry is not installed and the global hotkey is inactive; installing the `.deb`
  or placing `packaging/linux/io.github.vladush.Shellstead.desktop` and the SVG
  icon into your applications and icon directories enables portal registration
  and the global shortcut.
- Use the notification-area tray icon context menu to **Show Window**, toggle
  the **Quick Terminal**, **Quit Window (Keep Sessions)**, or **Stop Daemon & Exit**.
- After installing while Discover is open, close and reopen Discover to refresh
  its view. Menu entries are installed as normal system desktop files.

## Reproduce the package

Build the source as described in the repository README, using either a matching Qt SDK
(`qtbase`, `qtdeclarative`, `qtsvg`, `qtwayland`, `qtshadertools`, and ICU) or the
distribution's Qt development packages (`--qt /usr` in packaging). The GUI uses private
QRhi headers, so the build and runtime Qt minor versions must match. With
`SHELLSTEAD_WEBENGINE=ON` (default), CMake builds `webengine/shellstead-webengine.so`
separately from `shellstead`.

In private-Qt mode, the base package verifies the Qt SDK path and copies only the needed
core Qt libraries and QML imports, using relative ELF runtime paths and `qt.conf` rather
than an `LD_LIBRARY_PATH` override inherited by child shells. With the matching Qt
WebEngine module installed in the SDK, the script also emits
`shellstead-webengine_<ver>_amd64.deb` containing the plugin, `WebOverlay.qml`, the
private Qt WebEngine libraries, process, resources, locales and QML modules. In
distro-Qt mode (`--qt /usr`), the add-on instead contains the plugin and QML view and
depends on the distribution's Qt WebEngine runtime packages (`--no-webengine` skips the
add-on package; `--webengine-output PATH` overrides its path; `--webengine-mode` selects
`auto`, `system`, or `bundled`).

Packaging tools: Python 3.11+, dpkg-dev, binutils, patchelf,
desktop-file-utils and optionally appstream for metadata validation.

```sh
python3 scripts/collect_package_notices.py \
  --ghostty /path/to/ghostty --json /path/to/json --cli11 /path/to/CLI11 \
  --uucode /path/to/uucode --output build-release/package-notices
python3 scripts/package_linux.py --build build-release \
  --qt /usr --notices build-release/package-notices \
  --output build-release/shellstead_0.5.0-19_amd64.deb
```

The first command downloads dependency/Qt source archives when collecting notices (omit
`/usr` Qt download checks when reusing already-collected notices). The package build
itself does not download or install anything. Both packages can be inspected without
installing:

```sh
dpkg-deb --info build-release/shellstead_0.5.0-19_amd64.deb
dpkg-deb --contents build-release/shellstead_0.5.0-19_amd64.deb
dpkg-deb --info build-release/shellstead-webengine_0.5.0-19_amd64.deb
dpkg-deb --contents build-release/shellstead-webengine_0.5.0-19_amd64.deb
dpkg-deb --extract build-release/shellstead_0.5.0-19_amd64.deb /tmp/shellstead-package
/tmp/shellstead-package/usr/bin/shellstead --version
```

## Validation boundary

Extracted `.deb` smoke tests (both base-only and with `shellstead-webengine` extracted
into the same root) ran against a real daemon under Xvfb and `dbus-run-session`, and are
recorded in `docs/validation.md`. Interactive `apt`/Discover installation, upgrade, and
removal on a live desktop session remain manual checks.

Primary references:

- [Kubuntu 26.04 release notes](https://www.kubuntu.org/news/kubuntu-26-04-release-notes/)
- [Discover PackageKit backend](https://apps.kde.org/discover.packagekit/)
- [Qt deployment](https://doc.qt.io/qt-6.8/linux-deployment.html)
- [Qt path configuration](https://doc.qt.io/qt-6.8/qt-conf.html)
- [AppStream catalog format](https://www.freedesktop.org/software/appstream/docs/chap-CatalogData.html)
