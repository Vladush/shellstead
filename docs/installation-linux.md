# Install Shellstead on Kubuntu

The local package is `shellstead_0.5.0-1_amd64.deb`, for Intel/AMD 64-bit Linux.
It includes the binaries and a private matching Qt 6.8.3 runtime, with Wayland and
X11 plugins. Kubuntu's system Qt and graphics drivers remain distribution-managed.

## Install and launch

Download the `.deb`. In Dolphin, open it with Discover and select **Install**.
If your file association opens another application, use **Open With → Discover**,
or run this command in the directory containing the downloaded file:

```sh
sudo apt install ./shellstead_0.5.0-1_amd64.deb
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
| Desktop entry | `/usr/share/applications/local.shellstead.Shellstead.desktop` |
| Icon | `/usr/share/icons/hicolor/scalable/apps/local.shellstead.Shellstead.svg` |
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

- Launch from a terminal to see errors; inspect `shellstead.sock.log` in the state
  directory for daemon errors.
- The normal GPU backend is selected by Qt. `shellstead --graphics opengl` selects
  OpenGL explicitly. The Qt software scenegraph cannot render the QRhi surface.
- To compare the X11 path on a Wayland desktop with Xwayland installed, use
  `QT_QPA_PLATFORM=xcb shellstead`. Native Wayland plugins are included in the package.
- On Wayland and Xwayland, shellstead registers the Quick Terminal shortcut
  (`Ctrl+\`` preferred trigger) through `org.freedesktop.portal.GlobalShortcuts`
  over D-Bus using an exclusive lock so only one GUI instance holds the global
  binding at a time, and applies `XDG_ACTIVATION_TOKEN` when raising the Quick
  window; compositors that withhold or remap the binding still support the
  in-window `Ctrl+\`` shortcut. When launching an uninstalled build directly from
  a build directory without `local.shellstead.Shellstead.desktop` installed in
  `/usr/share/applications` or `~/.local/share/applications`, Shellstead
  suppresses Qt's host-portal warning and logs a single note that the desktop
  entry is not installed and the global hotkey is inactive; installing the `.deb`
  or placing `packaging/linux/local.shellstead.Shellstead.desktop` and the SVG
  icon into your applications and icon directories enables portal registration
  and the global shortcut.
- Use the notification-area tray icon context menu to **Show Window**, toggle
  the **Quick Terminal**, **Quit Window (Keep Sessions)**, or **Stop Daemon & Exit**.
- After installing while Discover is open, close and reopen Discover to refresh
  its view. Menu entries are installed as normal system desktop files.

## Reproduce the package

Build the source as described in the repository README, using one Qt SDK with
qtbase, qtdeclarative, qtsvg, qtwayland, qtshadertools and ICU. The GUI uses private
QRhi headers, so the build and bundled runtime must match. The package script
verifies the Qt SDK path and copies only the needed Qt libraries and QML imports.
It uses relative ELF runtime paths and `qt.conf`, never an `LD_LIBRARY_PATH`
override inherited by child shells.

Packaging tools: Python 3.11+, dpkg-dev, binutils, patchelf,
desktop-file-utils and optionally appstream for metadata validation.

```sh
python3 scripts/collect_package_notices.py \
  --ghostty /path/to/ghostty --json /path/to/json --cli11 /path/to/CLI11 \
  --uucode /path/to/uucode --output build/package-notices
python3 scripts/package_linux.py --build build \
  --qt /path/to/Qt/6.8.3/gcc_64 --notices build/package-notices \
  --output build/shellstead_0.5.0-1_amd64.deb
```

The first command downloads Qt source archives to collect unmodified license and
copyright notices. The package build itself does not download or install anything.
The matching dependency source URLs are recorded alongside notices in the package.
The package can be inspected without installing it:

```sh
dpkg-deb --info build/shellstead_0.5.0-1_amd64.deb
dpkg-deb --contents build/shellstead_0.5.0-1_amd64.deb
dpkg-deb --extract build/shellstead_0.5.0-1_amd64.deb /tmp/shellstead-package
/tmp/shellstead-package/usr/bin/shellstead --version
```

## Validation boundary

The available execution desktop is Debian/Xfce, not the user's Kubuntu machine.
No installation on the user's machine has been performed from this session.
Package validation and launch-test results are recorded in the repository's
`docs/validation.md`. Actual Discover installation/removal, native Wayland,
AF_UNIX and a physical Kubuntu GPU still need verification on the target machine.

Primary references:

- [Kubuntu 26.04 release notes](https://www.kubuntu.org/news/kubuntu-26-04-release-notes/)
- [Discover PackageKit backend](https://apps.kde.org/discover.packagekit/)
- [Qt deployment](https://doc.qt.io/qt-6.8/linux-deployment.html)
- [Qt path configuration](https://doc.qt.io/qt-6.8/qt-conf.html)
- [AppStream catalog format](https://www.freedesktop.org/software/appstream/docs/chap-CatalogData.html)
