# Shellstead

C++23 terminal prototype with a native Qt 6.8 QRhi interface, real Ghostty VT cells,
POSIX `forkpty` / Windows ConPTY, a detached PTY daemon, and a dedicated control CLI.
Milestones 2–4 extend the original headless milestone; this repository includes the
complete source, shaders, hook installer, tests, and three-platform CI workflow.

**Implemented:** workspace/session/companion sidebar with agent status colors;
horizontal and vertical splits; persistent scratch and floating Quick Terminal;
process overlays; blocking fuzzy pickers and prompts; a 16-session workspace-grouped
interactive dashboard; independently resizable grid tiles, sidebars, companion
panels, and overlays; and live shells/screens across GUI exits. The native GUI
is a client of `shellstead-muxd`; closing it leaves the daemon and its PTYs
running.

This is an engineering prototype with a persistent multiplexing daemon. See
[architecture](docs/architecture.md) and [actual validation](docs/validation.md).
Native Windows/macOS runtime verification and release hardening remain open.

## Kubuntu desktop package

The local amd64 base package **shellstead_0.5.0-10_amd64.deb** includes the
application-menu entry, icon, AppStream metadata and Wayland/X11 configuration without
Chromium or Qt WebEngine (`Suggests: shellstead-webengine (= 0.5.0-10)`). To enable
optional HTML and HTTP/HTTPS overlays, install
**shellstead-webengine_0.5.0-10_amd64.deb** alongside it; that add-on contains only the
startup plugin and `WebOverlay.qml` and depends on Kubuntu's distribution Qt WebEngine
packages:

```sh
sudo apt install ./shellstead_0.5.0-10_amd64.deb
# Optional HTML/URL overlay add-on:
sudo apt install ./shellstead_0.5.0-10_amd64.deb ./shellstead-webengine_0.5.0-10_amd64.deb
```

Then search the application menu for **Shellstead**. See [Linux installation](docs/installation-linux.md)
and [validation](docs/validation.md) for state locations, upgrades, removal, plugin
overrides, and package reproduction.

## Engineering handoff

The source, tests, hooks, CI and documentation are now organized as a local Git
repository. Start with [what remains](docs/remaining-work.md), the
[32-diagram architecture atlas](docs/architecture/README.md), or the
[offline visual atlas](docs/architecture/atlas.html). The atlas includes all four
C4 levels, class diagrams, deployment, concurrency and runtime flows.
[Architecture decisions](docs/decisions.md) record the implemented trade-offs.

The current local checkout is `/home/vlad/Projects/shellstead`. The optional portable
Git bundle preserves history for importing a revision on another machine. See
[local repository setup and original handoff provenance](docs/local-repository.md).

## Build

Requirements: CMake 3.28+, C++23, Git, Zig 0.17.x (tested 0.17.1), Python 3.11+ for
hooks/tests. GUI: Qt **6.8 or newer**, with Core, Gui, Quick, QuickControls2,
ShaderTools, and private Gui development headers. Qt Test is needed when building
the GUI test driver. Use one matching Qt SDK: QRhi's private headers are version
specific. Earlier Linux validation used GCC 14.2 and Qt 6.8.3; the current local
Linux builds use GCC 15 and Qt 6.10.2. See the dated [validation record](docs/validation.md)
for the toolchains and scope of each run.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSHELLSTEAD_BUILD_GUI=ON \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
```

Omit `SHELLSTEAD_BUILD_GUI=ON` to build only `shellsteadctl`, `shellstead-muxd`, and the original
single-session `shellstead-headless`. None of those binaries depends on Qt.
With `SHELLSTEAD_BUILD_GUI=ON`, `SHELLSTEAD_WEBENGINE` defaults to `ON` and compiles the
optional `webengine/shellstead-webengine.so` startup plugin and `WebOverlay.qml` outside
`shellstead`, keeping Chromium out of the base GUI binary unless the plugin and a
runtime Qt WebEngine installation are present (pass `-DSHELLSTEAD_WEBENGINE=OFF` to omit
the plugin target).
For Windows use the MSVC Qt SDK and a recent Windows SDK with ConPTY/AF_UNIX.
For macOS use the corresponding Qt clang SDK. Linux needs OpenGL development
libraries, xkbcommon, and optionally X11 development headers for the global hotkey.
A distribution's Qt older than 6.8 is insufficient; use an official Qt SDK.

CMake pins Ghostty, nlohmann/json, and CLI11 to immutable commits. Offline overrides:
`FETCHCONTENT_SOURCE_DIR_GHOSTTY`, `FETCHCONTENT_SOURCE_DIR_JSON`, and
`FETCHCONTENT_SOURCE_DIR_CLI11`. Set `ZIG_EXECUTABLE` to an installed Zig binary.
If Ghostty's mirror is unavailable, `python scripts/prefetch_ghostty.py --zig /path/to/zig`
prefetches its pinned transitive packages and verifies their hashes.
The build disables Ghostty themes, SIMD dependencies, and Kitty image decoding,
and selects a baseline CPU target for portable binaries.

## Start the GUI and daemon

Start with a dedicated socket endpoint:

```sh
mkdir -p "$HOME/.shellstead"
chmod 700 "$HOME/.shellstead"
build/shellstead --socket "$HOME/.shellstead/shellstead.sock"
```

The GUI starts its sibling `shellstead-muxd` if needed. Reopen the same command to
reattach. Closing the window (`X`, **Quit**, `Ctrl+Shift+Q`, or **Quit Window (Keep Sessions)**
from the notification-area tray menu) detaches only that GUI window and leaves
the daemon and live shells running; use **Stop Daemon & Exit** in the tray menu
or `shellsteadctl daemon stop` to stop the daemon too. Running an uninstalled build
direct from `build/` suppresses Qt's `qt.qpa.services` host-portal warning and
prints a single note that `local.shellstead.Shellstead.desktop` is not installed
so the global hotkey is inactive while in-window Ctrl+backtick continues to work;
installing the `.deb` package or copying the desktop entry enables the global hotkey.
The daemon's layout, readiness and diagnostic files sit beside the socket.
`--no-start` attaches without launching a daemon. `--no-webengine` (or `--webengine off`)
disables loading the optional `shellstead-webengine` plugin, while `--webengine auto`
or `--webengine PATH` forces discovery or an explicit plugin path, overriding
`SHELLSTEAD_WEBENGINE_PLUGIN`; **About Shellstead** reports the loaded Qt WebEngine and
Chromium versions, allowed same-minor patch mismatches, or why WebEngine is inactive.
`--graphics` selects `auto`, `vulkan`, `opengl`, `metal`, `d3d11`, or `d3d12`; availability
depends on Qt and the host driver. The Qt **software scenegraph** cannot draw `QQuickRhiItem`
surfaces.

On Windows, run from PowerShell after building:

```powershell
$state = Join-Path $env:LOCALAPPDATA 'shellstead'
New-Item -ItemType Directory -Force $state | Out-Null
.\build\Release\shellstead.exe --socket (Join-Path $state 'shellstead.sock')
```

The **Window +** button creates and opens another native window. Multiple GUI
processes share one daemon. To attach explicitly, create a logical window with
`shellsteadctl window new --json`, then pass its `result.id` to `shellstead --window ID`.
The CLI alone creates the logical window; it does not launch a GUI process.

## Control examples

Spawned shells receive `SHELLSTEAD_SOCKET`, `SHELLSTEAD_STATE_DIR`, `SHELLSTEAD_SESSION_ID`, and
`SHELLSTEAD_PANE_ID`. Put the built `shellsteadctl` on PATH, then from such a shell:

```sh
shellsteadctl tree --json
shellsteadctl session new --name build --cwd /path/to/project
shellsteadctl session split on --axis horizontal
shellsteadctl session type 'echo hello_shellstead
' --pane right
shellsteadctl session text --pane right --all
shellsteadctl session companion new --name watcher --command 'tail -f app.log' --no-select
shellsteadctl session scratch on
shellsteadctl quick show
shellsteadctl overlay 'python -m my_interactive_tool' --size-percent 80
printf 'alpha\nbeta\n' | shellsteadctl pick --prompt 'Choose a project'
shellsteadctl ask 'Continue?' --input line --button yes=Continue --button cancel=Cancel --json
shellsteadctl session status blocked --target "$SHELLSTEAD_SESSION_ID"
shellsteadctl events read --json
```

Options follow the leaf subcommand. Outside the terminal, append `--socket PATH`.
Overlays execute an explicit command in `/bin/sh -c` or Windows `cmd.exe /D /S /C`.
A blocking overlay returns its exit code. Picker/prompt cancellation exits with 130.
`session overlay open COMMAND` returns immediately; add `--block` to wait.
`pick` and `ask` block by default; `--no-block` returns a job ID for `result`/`cancel`.
For blocking commands, the opening connection stays open until completion;
disconnecting it cancels its job. Up to four interactive jobs may wait simultaneously,
leaving normal control requests responsive.

For a second event read, pass the returned `result.events.run` and `.next` using
`--run UUID --after SEQUENCE`. `events` without `read` continuously prints events.

Keyboard: Ctrl+Shift+T new session, Ctrl+Shift+P add companion panel, Ctrl+Shift+D
split right, Ctrl+Shift+E split down, Ctrl+Shift+O focus other pane, Ctrl+Shift+B
toggle sidebar, Ctrl+Shift+M toggle dashboard, Ctrl+J scratch (Command+J on macOS),
Ctrl+backtick Quick Terminal, Ctrl++ / Ctrl+= / Ctrl+- / Ctrl+0 terminal font
size, Ctrl+Shift+Q quit. Mouse: double-click word selection, middle-click primary/clipboard
paste, right-click context menu (Copy, Paste, Select All Visible, Split Right,
Split Down, Toggle Scratch). Copy/paste: Ctrl+Shift+C/V, Command+C/V on macOS.
Quick Terminal has a native Win32 global hotkey, a Carbon macOS implementation,
an optional standalone X11 grab, and a Wayland `GlobalShortcuts` portal integration
(also used under XWayland in a Wayland session). A `QLockFile` gives one GUI process
ownership of the global shortcut; another GUI can take over when that owner exits.
Colliding/unavailable registrations are reported. Live compositor permission prompts
and native Windows/macOS/standalone X11 behavior still need validation. The dashboard scales
existing grids and never sends input or resizes their PTYs.

## Restore modes

* **Live (Mode 3):** normal GUI reconnect to the still-running daemon. PID, variables,
  background jobs, terminal modes, scrollback and visible grid remain in that process.
* **Layout (Mode 1):** after the daemon stops, start it with a saved `--layout-file`
  and `--restore-mode layout`. Rebuilds workspaces/sessions/companions/splits with fresh
  shells. The GUI launcher uses the saved `restoreMode`, defaulting to `layout`
  when none is stored; an explicit daemon `--restore-mode` overrides it.
* **Commands (Mode 2):** manually launch `shellstead-muxd --restore-mode commands` with the
  same layout path to rerun recorded **startup commands**. It does not capture and
  replay arbitrary interactive shell history.

Live restore requires the daemon to survive. It does not preserve processes through
logout, reboot or daemon crashes. `shellsteadctl daemon stop` shuts down the daemon and
its owned PTYs; closing a GUI window merely disconnects it.

## Agent hooks

```sh
shellsteadctl agent install --agent all --dry-run
shellsteadctl agent install --agent all
```

The installer merges Antigravity (`hooks.json` and `mcp_config.json`), Claude Code, and Codex hooks and MCP definitions, copies the packaged `shellstead` skill, and installs Pi/OpenCode status adapters (`scripts/install_hooks.py --agent all --mcp --cli /absolute/path/to/shellsteadctl` is the underlying entry point).
It preserves unrelated config, backs up changes, and is idempotent. `--root PATH`
selects an alternate agent home. The current OpenCode TUI adapter is the default;
`--opencode v1` selects the legacy server plugin. See [hook details](docs/hooks.md)
for supported APIs, version boundaries and installation locations. Tests use
isolated homes; fixture results do not establish compatibility with real agent versions.

## TCP bridge and tests

`shellstead-muxd --tcp-port 0 --socket PATH` adds authenticated IPv4 loopback TCP alongside
AF_UNIX. The readiness JSON gives the port; the token is a private file beside the
socket. Clients use `--socket tcp://127.0.0.1:PORT --token-file PATH`.
For runners that prohibit AF_UNIX, choose `--tcp-only` explicitly; configure tests
with `-DSHELLSTEAD_TEST_TCP_ONLY=ON`. The GUI's `--tcp-only --socket PATH` launcher writes
and reuses a private readiness file. No transport fallback is silent.

WSL mirrored networking/localhost forwarding may reach the listener. Default WSL
NAT and Docker networking are not transparently covered; the server does not bind
to a public interface. The bridge is a local loopback transport.

On a graphical desktop, run the actual GUI regression separately:

```sh
python tests/gui_smoke.py --daemon build/shellstead-muxd --cli build/shellsteadctl \
  --driver build/gui-driver --output build/gui-results
```

It drives real QML controls and restarts the GUI against the same real PTY daemon.
Linux CI uses Xvfb/Mesa. Source builds need their matching Qt runtime libraries and
plugins available. The separate Linux packages provide deployment wiring; Windows
and macOS application bundles remain release work.
