# Shellstead

[![CI](https://github.com/Vladush/shellstead/actions/workflows/ci.yml/badge.svg)](https://github.com/Vladush/shellstead/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Vladush/shellstead?include_prereleases)](https://github.com/Vladush/shellstead/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

C++23 terminal multiplexer and native Qt 6.8+ QRhi GUI built around a detached PTY daemon (`shellstead-muxd`), Ghostty VT rendering, POSIX `forkpty` / Windows ConPTY, a generated 104-command control CLI (`shellsteadctl`), and an integrated MCP server.

Closing GUI windows leaves `shellstead-muxd` and its running shells alive; reopening the GUI reattaches cleanly to live processes, while closing/restarting restores workspaces, splits, themes, fonts, window geometry, and swarm panel layouts.

> **Status:** Linux builds, unit/protocol/lifecycle suites, and KDE Wayland / Xwayland / Xvfb GUI smoke tests pass. Native Windows 11 and macOS runtime validation remain open ([release gates](docs/remaining-work.md)).

![Shellstead Architecture](docs/architecture/rendered/03-containers.svg)

## Key Features

- **Detached Daemon & Live Reconnect:** `shellstead-muxd` owns all PTYs and Ghostty VT grids independently of GUI windows (`AF_UNIX` by default, or authenticated loopback TCP with 256-bit token).
- **Qt Quick / QRhi Terminal Surface:** GPU-accelerated rendering via LRU `GlyphAtlas` and compact frame runs, plus workspace/session/companion sidebar, 4-state agent indicators (`idle`, `active`, `blocked`, `completed`), splits, scratch panes, and floating Quick Terminal.
- **Swarm & Interactive Dashboard:** Promote companions to lead, switch between Solo / Main + Stack / Grid / Columns / Rows layouts, resize tiles independently, or inspect up to 16 live panes in Dashboard view.
- **Control CLI & MCP Server:** 104-command schema-validated CLI (`shellsteadctl`, including `batch` NDJSON streaming), blocking `pick` / `ask` / `msg.wait` / `session.wait` primitives, `long-poll` (`waitMs`) on `session.text` / `events.read` / `shellstead.snapshot`, compact `tree` and revision-delta polling, native text/markdown/image/process overlays, optional runtime-loaded Qt WebEngine HTML/URL overlays, per-pane HMAC token identity with rate limiting, and a built-in stdio MCP server (`--profile full|compact|minimal`, `--compact-replies`, `--external-peer`) that lets sandboxed and IDE/GUI agents talk to `shellstead-muxd` without `BypassSandbox` or shell-quoting workarounds.
- **Coding Agent Integrations:** Fail-open lifecycle hooks and MCP setup (`shellsteadctl agent install`) for Antigravity, Claude Code, Codex, Pi, and OpenCode, plus direct swarm participation for Mistral Vibe and any other MCP-capable or TUI worker.

## Build from Source

Requirements:

- **Core / Headless (`shellstead-muxd`, `shellsteadctl`, `shellstead-headless`):** CMake 3.28+, C++23 compiler (GCC 14+/Clang 18+/MSVC), Git, Zig 0.17.x (`0.17.1` tested), Python 3.11+.
- **Native GUI (`-DSHELLSTEAD_BUILD_GUI=ON`):** Qt **6.8 or newer** (`Core`, `Gui`, `Widgets`, `Quick`, `QuickControls2`, `ShaderTools`, and matching private Gui headers; `DBus` + optional `X11` on Linux; `Test` for `gui-driver`). Pass `-DSHELLSTEAD_WEBENGINE=OFF` to omit the optional `shellstead-webengine` plugin.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSHELLSTEAD_BUILD_GUI=ON \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

Omit `-DSHELLSTEAD_BUILD_GUI=ON` to build only the non-Qt binaries (`shellstead-muxd`, `shellsteadctl`, `shellstead-headless`).

CMake pins `nlohmann/json` (`v3.11.3`), `CLI11` (`v2.4.2`), and `ghostty` (`v1.4.0`) to full commit SHAs. Offline overrides are supported via `-DFETCHCONTENT_SOURCE_DIR_GHOSTTY=...`, `-DFETCHCONTENT_SOURCE_DIR_JSON=...`, and `-DFETCHCONTENT_SOURCE_DIR_CLI11=...`, alongside `python3 scripts/prefetch_ghostty.py --zig /path/to/zig`. See [dependencies](docs/dependencies.md) for license details.

## Start the GUI and Daemon

Linux/macOS:

```sh
mkdir -p "$HOME/.shellstead"
chmod 700 "$HOME/.shellstead"
build/shellstead --socket "$HOME/.shellstead/shellstead.sock"
```

Windows (PowerShell):

```powershell
$state = Join-Path $env:LOCALAPPDATA 'shellstead'
New-Item -ItemType Directory -Force $state | Out-Null
.\build\Release\shellstead.exe --socket (Join-Path $state 'shellstead.sock')
```

Closing a window (`X`, **Quit**, `Ctrl+Shift+Q`, or tray **Quit Window (Keep Sessions)**) detaches only that window; use tray **Stop Daemon & Exit** or `shellsteadctl daemon stop` to stop the daemon too. Running an uninstalled build from `build/` suppresses Qt's `qt.qpa.services` host-portal warning and prints one note that `io.github.vladush.Shellstead.desktop` is not installed (in-window `` Ctrl+` `` still works; installing the desktop entry enables the global hotkey).

Runtime options:

- `--no-start` — attach without launching a daemon.
- `--no-webengine` / `--webengine off|auto|PATH` — control optional `shellstead-webengine` plugin loading.
- `--graphics auto|vulkan|opengl|metal|d3d11|d3d12` — choose QRhi backend (Qt software scenegraph is unsupported).
- `--tcp-only` — explicit authenticated `127.0.0.1` loopback TCP transport when `AF_UNIX` is unavailable.
- Windows GUI defaults to authenticated loopback TCP because AF_UNIX peer-process checks vary by Windows build; pass `--unix-socket` to opt into AF_UNIX.
- Without `--socket`, `shellsteadctl` and the MCP server discover a TCP-only GUI daemon from the private `<socket>.ready.json` metadata and its paired `shellstead.token`; an existing AF_UNIX endpoint still takes precedence.

## Packages & Releases

GitHub Actions ([CI](.github/workflows/ci.yml) and [tag releases](.github/workflows/release.yml)) build and smoke-test:

- Linux amd64: `shellstead_<ver>-<rev>_amd64.deb` plus optional `shellstead-webengine_<ver>-<rev>_amd64.deb`
- macOS arm64: `shellstead-<ver>-<rev>-macos-arm64.dmg` and `shellstead-<ver>-<rev>-macos-arm64.zip`
- Windows x64: `shellstead-<ver>-<rev>-windows-x64-setup.exe` and `shellstead-<ver>-<rev>-windows-x64-portable.zip`

Linux split amd64 `.deb` packages (`shellstead_0.5.0-19_amd64.deb` + optional `shellstead-webengine_0.5.0-19_amd64.deb` without Chromium in the base package) are generated with `scripts/package_linux.py`. Release packages bundle the matching private Qt WebEngine runtime in the optional add-on; local distro-Qt builds use the distribution's Qt WebEngine packages.

```sh
sudo apt install ./shellstead_0.5.0-19_amd64.deb
# Optional HTML/URL overlay support:
sudo apt install ./shellstead_0.5.0-19_amd64.deb ./shellstead-webengine_0.5.0-19_amd64.deb
```

On Windows (MSVC + Qt 6.8+ + Inno Setup 6), `scripts/package_windows.py` produces both the portable ZIP and `shellstead-<ver>-<rev>-windows-x64-setup.exe` after running `scripts/collect_package_notices.py --platform windows`.

See [Linux installation & package reproduction](docs/installation-linux.md) for details.

## Control CLI & Agent Hooks

Spawned shells receive `SHELLSTEAD_SOCKET`, `SHELLSTEAD_STATE_DIR`, `SHELLSTEAD_SESSION_ID`, `SHELLSTEAD_PANE_ID`, and `SHELLSTEAD_PANE_TOKEN_FILE`:

```sh
shellsteadctl tree --json
shellsteadctl session new --name build --cwd /path/to/project
shellsteadctl session split on --axis horizontal
shellsteadctl session type 'echo hello_shellstead' --pane right
shellsteadctl session text --pane right --all
shellsteadctl session companion new --name watcher --command 'tail -f app.log' --no-select
shellsteadctl session scratch on
shellsteadctl quick show
shellsteadctl overlay 'python3 -m my_interactive_tool' --size-percent 80
printf 'alpha\nbeta\n' | shellsteadctl pick --prompt 'Choose a project'
shellsteadctl ask 'Continue?' --input line --button yes=Continue --button cancel=Cancel --json
shellsteadctl session status blocked --target "$SHELLSTEAD_SESSION_ID"
shellsteadctl events read --json
shellsteadctl msg wait --target "$SHELLSTEAD_SESSION_ID" --pane left --ack --timeout-ms 5000
printf '{"cmd":"version"}\n{"cmd":"tree","args":{"compact":true}}\n' | shellsteadctl batch
```

Install agent hooks, skills, and MCP server entries (use `--dry-run` to preview):

```sh
shellsteadctl agent install --agent all --dry-run
shellsteadctl agent install --agent all
```

Unlike CLI-only socket wrappers, Shellstead's stdio MCP server (`shellsteadctl mcp --profile compact --compact-replies`) runs directly between the agent client and `shellstead-muxd`. Sandboxed agents such as Antigravity can inspect panes, send and wait on inbox messages (`msg.send`, `msg.read`, `msg.wait`, `msg.broadcast`), and dispatch work without setting `BypassSandbox` or escaping payloads through a shell.

- **Agents outside terminal panes:** IDE/GUI clients (Antigravity, Cursor, Claude Desktop) and bridge processes can join with `--external-peer` using a leased `ext:<uuid>` inbox restricted to read/messaging commands (no `session.type` or daemon lifecycle access).
- **Waking pull-only CLIs:** Guarded `session.type` (`bracketed: true`, `guardActive: true`), `send_and_read`, `session.wait`, and `long-poll` (`waitMs`) wake terminal agents without native auto-wake hooks (such as Codex, Grok, or other TUI tools) and wait on status/revision changes instead of sleep-polling.
- **Human-in-the-loop prompts:** Any agent can trigger native blocking `ask` / `pick` dialogs, `notify`, `session.hud`, or overlays for approval and selection workflows.

See [multi-agent and remote workflows](docs/multi-agent-workflows.md), [hook details](docs/hooks.md), and [protocol specification](docs/protocol.md).

## Keyboard & Restore Modes

- **Shortcuts:** `Ctrl+Shift+T` new session, `Ctrl+Shift+P` add companion panel, `Ctrl+Shift+D` split right, `Ctrl+Shift+E` split down, `Ctrl+Shift+O` focus other pane, `Ctrl+Shift+B` toggle sidebar, `Ctrl+Shift+M` toggle dashboard, `Ctrl+J` scratch (`Command+J` on macOS), `` Ctrl+` `` Quick Terminal, `Ctrl++`/`-`/`0` font size, `Ctrl+Shift+Q` quit window.
- **Restore Modes:** **Live** reconnects to surviving daemon PTYs; **Layout** (`--restore-mode layout`) recreates workspaces, sessions, splits, selection, theme, font, window geometry, and swarm panel layouts with fresh shells; **Commands** (`--restore-mode commands`) also reruns recorded startup commands.

## Documentation & Architecture

- [Multi-agent & remote workflows](docs/multi-agent-workflows.md) (external peers, guarded wake, HITL prompts, SSH forwarding, gateway-pane meshes)
- [Architecture overview](docs/architecture.md) & [Decisions (ADRs)](docs/decisions.md)
- [32-Diagram Architecture Atlas](docs/architecture/README.md) ([interactive offline HTML atlas](docs/architecture/atlas.html))
- [Validation record](docs/validation.md) & [Open release gates](docs/remaining-work.md)
- [Contributing](CONTRIBUTING.md), [Code of Conduct](CODE_OF_CONDUCT.md), and [Security policy](SECURITY.md)

## License

Shellstead is licensed under the [MIT License](LICENSE). Third-party components retain their respective licenses; see [dependencies](docs/dependencies.md).
