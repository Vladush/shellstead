# Engineering handover — Shellstead 0.5.0

Continue from `shellstead-repository.zip`, which contains the complete Git history,
source, tests, CI and architecture atlas. Import it with `bash install.sh` into a
new directory (default `/home/vlad/Projects/shellstead`). No external remote exists.
The four original commits remain unchanged; the rebrand is a new commit. Read
`DELIVERY.json` for the exact exported revision.

The rename is complete across executables, C++ namespace/headers, QML, build flags,
package/desktop assets, hooks and current documentation. Primary interfaces are
`shellstead`, `shellsteadctl` and `SHELLSTEAD_*`; legacy executable/environment
aliases remain. Servers accept both extension RPC prefixes, and clients keep the
established wire spelling. See [migration and compatibility](rebrand-0.5.0.md).

Start with [README](../README.md), [compatibility](compatibility.md),
[validation](validation.md), and [remaining work](remaining-work.md). Release build,
six CTests, original 0.4.1 regressions, GUI/launcher/package checks and the 32-diagram
atlas checks passed in the available Linux runner. Native Kubuntu/Discover,
Wayland, AF_UNIX, Windows and macOS verification remain open. The package was tested
by extraction; it was not installed on the user's computer.

The next development priorities remain the pinned upstream compatibility inventory
and native-platform validation (R01–R04). Preserve process ownership in the daemon,
independent event/frame cursors, and the distinction between live reconnect and
fresh-shell layout restore. Do not claim full parity or hardware performance.

The following historical handover preserves the broader design, provenance and
known gaps. Its 0.4.1 executable/package names, workspace path and old continuation
status are superseded by the section above. Source links point to current files.

---

# Engineering handover — Gemini Argon 4 High

**Project:** agterm-x\
**Handover date:** 2026-11-08\
**Current product version:** 0.4.1, engineering prototype\
**Requested local repository:** /home/vlad/Projects/agterm-x\
**Branch:** main\
**Canonical delivery:** agterm-x-repository.zip, containing agterm-x.bundle and a source export\
**Exact delivered revision:** read DELIVERY.json or run git rev-parse HEAD after importing the bundle.

This document is a continuation brief for Gemini Argon 4 High. Read it together
with the repository; it records implemented behavior, actual verification and
remaining work. It does not ask the next agent to recreate the project from the
original starter snippets.

### Latest continuation: Kubuntu desktop packaging

The user next requested installation on Kubuntu 26.04.1 with normal menu/icon and
Discover integration. The accessible machine was a Debian/Xfce runner, not the
user's computer. **No installation on their Kubuntu machine has occurred.** A real
amd64 Debian package was built as the deliverable; do not reinterpret extraction
and GUI launch tests as proof of a native installation.

`agterm-x_0.4.1-1_amd64.deb` installs `agterm-x`, `agtermctl` (also `agterm-xctl`),
a desktop entry, scalable icon and AppStream metainfo/catalog. Runtime files are
private under `/usr/lib/agterm-x`. Qt 6.8.3, its QML import closure, ICU 73.2 and
X11/Wayland plugins are bundled; system Qt is unchanged. Relative ELF runtime
paths plus `qt.conf` avoid Qt environment overrides leaking into child shells.
The GUI now sets its desktop-file identity and window icon and supports --version.

The launcher defaults to `${XDG_STATE_HOME:-$HOME/.local/state}/agterm-x`, honoring
explicit AGTERM_SOCKET, AGTERM_STATE_DIR and --socket. Closing the GUI leaves the
daemon alive. No service/autostart is installed. Package scripts only refresh
desktop/icon/AppStream caches; they do not kill sessions or modify hook configs.
Upgrades need the user to stop old sessions at a convenient time before starting
the new daemon. Removal leaves user state intact. No apt update repository exists.

Continue from [Linux installation](installation-linux.md),
[package recipe](../scripts/package_linux.py),
[dependency notices collector](../scripts/collect_package_notices.py),
[desktop assets](../packaging/linux/local.shellstead.Shellstead.desktop),
[dependency map](../packaging/linux/system-libraries.json), and
[package regression](../tests/package_smoke.py).

Evidence: release build and 5/5 CTests passed; the extracted package launched via
its public wrapper with software Vulkan/Xvfb, using only bundled Qt/ICU. Its real
window class/icon were inspected, child-shell Qt environment stayed clean, and
reopening preserved shell PID/session/variable. All 35 required Ubuntu packages
and the recommended font package exist in the Resolute archive with satisfying
minimum libc/libstdc++ versions. AppStream has no errors but retains the expected
missing-public-homepage warning and private-ID/developer informational hints.
Native Discover install/upgrade/remove, Wayland compositor behavior, AF_UNIX and
physical GPU verification remain unperformed. The package has its current dark
terminal interface, not a newly implemented Breeze theme. R11 is partly addressed.

## 1. Copy/paste starting instruction

> Continue development of the existing agterm-x repository at
> /home/vlad/Projects/agterm-x. First read this handover, README.md,
> docs/compatibility.md, docs/remaining-work.md and docs/validation.md, then inspect
> the actual implementation. Preserve the working C++23/Qt/Ghostty/PTY/daemon
> architecture and its regression coverage. The original handoff contained
> incorrect wire envelopes and invented Ghostty C functions; the current pinned
> implementation and compatibility record supersede those snippets.
>
> The intended product is a native GPU terminal for Windows 11, Linux and macOS,
> with agterm-style automation and eventual full compatibility with an explicitly
> pinned upstream agterm revision. Today it is a documented compatibility subset.
> Work from the prioritized release gates, starting with the compatibility inventory
> and native validation. Make concrete local changes, test the behavior affected,
> commit coherent increments and update documentation. Distinguish implemented,
> compiled, executed and unverified behavior. Do not claim full parity, 120 FPS,
> native-platform success or real-agent compatibility without evidence.
>
> The user wants all code and documentation kept in a local Git repository, with
> all C4 levels and supporting architecture diagrams. Keep diagram sources,
> rendered outputs and this handover synchronized when architecture changes.
> No external remote or publication is part of the current delivery.

## 2. User objective and scope

The original specification requested four milestones:

| Milestone | Intended outcome | Present state |
|---|---|---|
| M1 | Headless PTY/VT engine, CLI, local IPC, TCP bridge, event cursors and integration test | Implemented and exercised on Linux through explicit TCP; Windows core cross-linked; native AF_UNIX/Windows/macOS runtime gaps remain |
| M2 | Qt QRhi terminal renderer, sidebar hierarchy and agent status glyphs | Working GUI prototype with real Ghostty cell extraction; rich terminal interaction and performance validation incomplete |
| M3 | Splits, scratch, Quick Terminal, overlays, blocking prompts/pickers and cancellation | Implemented bounded topology and basic interaction; advanced upstream behavior and native desktop checks remain |
| M4 | Claude/Codex/Pi/OpenCode hooks and detached daemon persistence | Installer/adapters and live GUI reconnect implemented; actual agent applications and production daemon lifecycle still need validation |

The latest requests added a complete architecture package, a local Git repository,
an explicit remaining-work assessment and this handover.

Linux should remain well supported. Debian/Ubuntu and building from source are
primary delivery paths; Arch and other Linux distributions remain valid additional
targets. Windows 11 and macOS are still part of the product goal.

No terminal runtime behavior was changed during the architecture/handover pass.
The changes in this pass are documentation, diagram tooling, repository export/import
tooling and a CI documentation check.

## 3. Repository identity and obtaining the exact state

The local Git history begins with:

| Commit | Meaning |
|---|---|
| 0c6fdbf | Imported the previously validated 55-file milestones 1–4 source prototype |
| c605b1a | Added the architecture atlas, release gaps, decisions and portable Git handoff |
| Later handover commit | Adds this document and final delivery validation; use DELIVERY.json for the exact final SHA |

The source baseline was compared byte-for-byte with the earlier
agterm-x-milestones2-4.zip. Its SHA-256 was:

    e4e18d8185f1e641507bd5146ce6a4b0dd4d3d7ef83c01259561ebf4632d0c9f

A real repository was created at /home/vlad/Projects/agterm-x in the execution
environment. The user's computer was not mounted there. The portable bundle is
the durable transfer mechanism to the actual machine.

After extracting the delivery ZIP on that machine:

    bash install.sh

The installer defaults to /home/vlad/Projects/agterm-x, verifies the bundle checksum,
refuses an existing destination, clones main, removes the temporary bundle origin
and runs git fsck. It neither builds the application nor installs real agent hooks.

To use another new folder:

    bash install.sh /absolute/new/path/agterm-x

Manual import is also possible:

    git clone --branch main /absolute/path/agterm-x.bundle /home/vlad/Projects/agterm-x

The manual command retains the bundle path as origin; remove that remote if a
purely local repository is desired. No external remote was configured or pushed.
Commit identity was supplied only to commit commands; global Git identity was not
changed.

The delivery includes a plain agterm-x/ source export for browsing. That export has
no .git directory; use the bundle to preserve history. Ignore any older loose source
folder when a newer bundle/repository exists.

## 4. Read these files first

| File | Why it matters |
|---|---|
| [README.md](../README.md) | Build, launch, CLI examples, restore modes and shortcuts |
| [Compatibility](compatibility.md) | Exact implemented contract and corrections to the original specification |
| [Remaining work](remaining-work.md) | Twelve prioritized release gates and code-level concerns |
| [Validation](validation.md) | Evidence already obtained and explicit NOT RUN boundaries |
| [Architecture overview](architecture.md) | Ownership, rendering, jobs and persistence |
| [Architecture atlas](architecture/README.md) | All diagrams and source links |
| [Offline atlas](architecture/atlas.html) | 32 embedded SVG diagrams with searchable navigation |
| [Decision records](decisions.md) | Implemented choices, alternatives and consequences |
| [Agent hooks](hooks.md) | API generation assumptions, installation paths and limits |
| [Dependencies](dependencies.md) | Immutable source pins and deployment notice obligations |
| [Local repository](local-repository.md) | Import/export workflow and provenance |

The atlas includes C4 context, containers, daemon/GUI/control components and
code-level class diagrams. Supporting views cover the system landscape,
Linux/Windows/macOS deployment, input/rendering, startup/restore, blocking dialogs,
overlays, event cursors, live reconnect, locks/threads, hooks, PTY lifecycle, surface
selection, trust boundaries, build dependencies, validation and layout data.

C4 views use labelled Mermaid flowcharts; class diagrams supply level 4. C4 is
notation-independent. Diagrams describe current code, with conditional or planned
relationships labelled separately.

## 5. Executables and ownership

| Executable / module | Responsibility | Must not be confused with |
|---|---|---|
| agterm | Qt Quick GUI, input, QML controls, atlas/GPU resources and daemon client | A PTY owner |
| agterm-muxd | Detached process owning the model, every PTY, every Ghostty terminal, events and jobs | A process checkpoint service that survives its own death |
| agtermctl | Stateless CLI using shared JSON/transport helpers | An alias or raw WezTerm adapter |
| agterm-headless | Original M1 single-session host retained for regression tests | The full multi-session product host |
| Hook adapters | Advisory lifecycle-to-status mapping through agtermctl | A complete upstream agent-state/ownership inference engine |

Core invariants:

1. All process and VT ownership is in agterm-muxd. A GUI destructor cannot destroy
   a session's shell.
2. A companion is another Session linked by parent ID. It is stored in the same
   workspace vector and nested only when serializing the tree.
3. A session has one primary, optional one split and optional one scratch pane.
   This is not a recursive split tree.
4. Hide preserves a split/scratch process; explicit split close destroys that pane.
5. Quick has one daemon-wide PTY and a logical window owner for presentation.
6. Overlay jobs own separate PTYs. The underlying terminal continues running while
   covered; its state is never replaced by the overlay.
7. Each viewer has its own frame revision. Event cursors are also per reader.
8. Viewer leases indicate UI availability. They are not authorization boundaries
   between mutually untrusted applications under the same OS account.
9. Mode 3 preserves live state only while the daemon remains alive.

## 6. Source map and important types

| Source | Main implementation |
|---|---|
| [protocol.hpp](../include/shellstead/protocol.hpp) | Json alias, success/failure envelopes, limits and EventRingBuffer |
| [ipc.hpp](../include/shellstead/ipc.hpp) | ServerOptions, ControlReply, ControlServer and rpc |
| [mux.hpp](../include/shellstead/mux.hpp) | MuxOptions and MuxState interface |
| [pty_session.hpp](../include/shellstead/pty_session.hpp) | SpawnOptions, IPtyProcess and PtySession |
| [ipc_server.cpp](../src/ipc_server.cpp) | Socket ownership, accept loop, worker pool, framing, authentication and deferred waits |
| [platform.cpp](../src/platform.cpp) | UTF-8 filesystem helpers, environment lookup, endpoint resolution, random IDs and private files |
| [mux.cpp](../src/mux.cpp) | Windows/workspaces/sessions/panes/jobs/leases, dispatch, targeting, layout and tick |
| [pty_session.cpp](../src/pty_session.cpp) | Ghostty ownership, bounded input writer, output feed, dump and resize |
| [pty_frame.cpp](../src/pty_frame.cpp) | Revisioned damaged-row and cursor extraction |
| [pty_input.cpp](../src/pty_input.cpp) | Ghostty key and bracketed-paste encoding |
| [pty_posix.cpp](../src/pty_posix.cpp) | forkpty, prepared argv/environment, nonblocking I/O, process-group cleanup |
| [pty_windows.cpp](../src/pty_windows.cpp) | ConPTY, overlapped host pipes, Job Object, Unicode launch and cleanup |
| [windows_util.hpp](../src/windows_util.hpp) | Windows handles, private security descriptors and string/error helpers |
| [muxd_main.cpp](../src/muxd_main.cpp) | Daemon startup, readiness, 20 ms lifecycle tick and shutdown |
| [agtermctl_main.cpp](../src/shellsteadctl_main.cpp) | Basic commands and event polling |
| [cli_extended.cpp](../src/cli_extended.cpp) | Session creation, surfaces, interactive jobs and extended commands |
| [GUI main](../src/gui/main.cpp) | Daemon probe/launch, QML registration, new native windows and hotkey setup |
| [Bridge](../src/gui/bridge.cpp) | Network worker, command queue, viewer attach/snapshot and GUI cache |
| [TerminalItem](../src/gui/terminal_item.cpp) | QQuickRhiItem input, selection, clipboard, IME commits, timers and geometry |
| [TerminalRenderer](../src/gui/terminal_renderer.cpp) | Glyph atlas, per-row vertices, shader bindings and QRhi drawing |
| [GlobalHotkey](../src/gui/hotkey.cpp) | Win32, Carbon and optional X11 integration |
| [Main.qml](../src/gui/qml/Main.qml) | Sidebar, dialogs, Quick window, dashboard and application shortcuts |
| [SessionView.qml](../src/gui/qml/SessionView.qml) | Primary/split/scratch selection and overlay layers |

MuxState and ControlServer use pimpl. MuxState::Impl contains Window, Workspace,
Session, Pane, Job and Client types. Most domain logic currently remains in that
one implementation file; responsibility boxes in the C4 component view do not
mean separate classes already exist.

Pane's exit callback captures a shared ExitState containing atomics, rather than
the Pane itself. Preserve this distinction: acquiring the last Pane owner on its
own reader/waiter thread can cause self-destruction and self-join.

## 7. Actual protocol and CLI contract

### Envelopes and connections

Ordinary requests use nested args:

    {"cmd":"session.type","target":"active","args":{"text":"echo hello\n","select":false}}

Ordinary successful responses use nested result:

    {"ok":true,"result":{"id":"SESSION-UUID","pane":"left"}}

Failure:

    {"ok":false,"error":"pane unavailable"}

A connection carries one newline-terminated JSON request and one response.
A deferred wait keeps that connection open until its response is ready. A new
ordinary request uses another connection. Upstream's special remote-overlay
streaming handshake is not implemented.

TCP adds a top-level token string. It binds only tcp://127.0.0.1:PORT, uses no TLS
and is intended for explicit local bridging. Do not describe it as generally
reachable from default WSL NAT or Docker networking. Native AF_UNIX files do not
make Linux/Win32 namespaces interchangeable.

### Endpoint lookup

The implemented precedence is:

1. Explicit leaf-command --socket.
2. AGTERM_SOCKET.
3. AGTERM_STATE_DIR/agterm.sock.
4. OS default.

Defaults are LOCALAPPDATA/agterm/agterm.sock on Windows,
XDG_RUNTIME_DIR/agterm.sock on Linux, or HOME/Library/Application Support/agterm/agterm.sock
on macOS. Linux without XDG_RUNTIME_DIR uses /tmp/agterm-UID/agterm.sock. macOS
without HOME uses /tmp/agterm/agterm.sock. Windows requires LOCALAPPDATA or an
explicit endpoint.

Token selection uses --token-file or AGTERM_TOKEN_FILE for TCP. Shells receive
AGTERM_SOCKET, AGTERM_STATE_DIR, AGTERM_SESSION_ID and AGTERM_PANE_ID; TCP launches
also receive AGTERM_TOKEN_FILE. A dedicated agterm-x state directory avoids
colliding with an upstream agterm installation.

### Events

Bootstrap:

    {"cmd":"events.read"}

Read after a cursor:

    {"cmd":"events.read","args":{"run":"APP-RUN-UUID","after":"42","limit":100}}

Response shape:

    {"ok":true,"result":{"events":{"run":"APP-RUN-UUID","next":43,"items":[]}}}

The example illustrates shape, not a guarantee that an empty batch always advances.
Important details:

- after is a decimal string on the wire; next is the numeric last scanned sequence.
- Bootstrap anchors at the current tail and returns no history.
- Capacity is 4096, default page size 100, maximum 1000.
- Filters advance over nonmatching events; a full page stops at its last match.
- Different-run, future and expired cursors fail and include a fresh anchor under
  result.events. They do not silently replay or consume shared history.
- Event run identity changes when the daemon is recreated.
- The upstream catalog uses session.closed, not the starter's session.exited.
  Not every accepted filter kind has a producer implemented in this prototype.

CLI events continuously polls and prints bare event objects with --json.
events read is a one-shot project extension.

### Supported public surface

The full current matrix and limitations are in compatibility.md. Key commands:

    agtermctl tree --json
    agtermctl window new --name work --json
    agtermctl workspace new work --json
    agtermctl session new --name build --cwd /path/to/project
    agtermctl session companion new --name watcher --command 'tail -f app.log' --no-select
    agtermctl session split on --axis vertical
    agtermctl session split off
    agtermctl session split close
    agtermctl session scratch on
    agtermctl session focus right
    agtermctl session resize --split-ratio 0.6
    agtermctl quick show
    agtermctl quick text --all
    agtermctl session type 'echo hello' --target active
    agtermctl session text --pane right --all
    agtermctl session status blocked --target SESSION_ID
    agtermctl overlay 'python -m my_tool' --size-percent 80
    agtermctl session overlay open 'python -m my_tool' --block
    agtermctl ask 'Continue?' --input line --button yes=Continue --button cancel=Cancel --json
    agtermctl events read --run RUN_UUID --after SEQUENCE --json

Options belong after the leaf subcommand. Add --socket when outside an injected
child environment. Use --all or --lines for text; do not assume the starter's
--scrollback flag is implemented.

The stored split axis vertical means side-by-side in QML; horizontal means
top-and-bottom. Targets support active, UUID/prefix and surface suffix resolution;
explicit session targets can resolve across windows, while --window restricts lookup.

session.type turns LF into Return. GUI paste is a different internal command using
Ghostty's current bracketed-paste mode. Generic successful CLI output is simplified;
JSON output is the reliable inspection surface for companions and detailed metadata.

### Internal GUI/job extension

Attach returns protocol:1 and a viewer ID. These commands are project-private:

| Command | Purpose |
|---|---|
| agterm-x.attach / detach | Viewer lifetime |
| agterm-x.snapshot | Tree, dialogs, Quick state and up to 32 requested pane frames |
| agterm-x.input / key / paste | Raw input or terminal-mode-aware encoding |
| agterm-x.resize / scroll | Pane geometry and viewport |
| agterm-x.answer | Resolve a UI job with a matching viewer/window |
| agterm-x.wait | Suspend one request on a job future |
| agterm-x.cancel / overlay.result | Job cancellation/result access |
| agterm-x.shutdown | Explicit daemon shutdown |

Do not silently promote these commands into a claim of upstream compatibility.
The GUI currently receives full tree metadata with frame snapshots; it does not
subscribe to a pushed binary frame stream.

## 8. Threads, locks and rendering

The server owns one accept thread and eight control workers. Each PtySession has a
dedicated input writer. POSIX has an output/reaping thread; Windows has an output
reader and a process waiter. The daemon main loop calls tick approximately every
20 ms.

MuxState::Impl's mutex serializes dispatch and tick. It currently also spans spawn,
stop, frame extraction and layout I/O. This is a real potential responsiveness
bottleneck; eight workers do not imply eight simultaneous model operations.

PtySession's VT mutex protects Ghostty state and frame capture. Its queue mutex
protects a bounded input queue. The writer releases the queue mutex before native
writes. Terminal reply callbacks enqueue bytes instead of blocking or reentering
VT parsing. Resize releases the VT mutex before ConPTY resize, allowing output
draining to continue.

On Windows, ConPTY-facing pipe endpoints are synchronous; host endpoints use
overlapped named-pipe I/O. Keep the reader alive through ClosePseudoConsole.
A Job Object owns the launched process group. Native execution remains unverified.

The GUI has:

- Qt GUI thread: QML, TerminalItem, input and application of queued Bridge updates.
- Bridge worker: synchronous RPC, command queue and frame capture target of 8333 μs.
- Qt rendering boundary: synchronize copies item state; TerminalRenderer owns
  QRhi buffers, texture/sampler/bindings and pipeline.

Ghostty render damage is cached by row revision. Each viewer requests frame(since).
A new viewer or resize receives a full frame, so one viewer cannot consume another's
damage. Cells include UTF-8 content, colors, basic style flags and width markers.

The 2048×2048 atlas uses QPainter font rendering and fallback. Only dirty row vertex
ranges are updated; atlas uploads happen when glyphs are added. The renderer
supports basic selection, cursor, bold/italic, underline/strike and other current
flags. Atlas capacity has a replacement-glyph fallback, not a production eviction
scheme.

Full IME preedit decoration, terminal mouse reporting, accessibility text exposure,
hyperlinks, color emoji and all VT style variants remain incomplete. Kitty graphics
is disabled at build time. A 120 Hz capture target is not evidence of 120 FPS.

## 9. Interactive jobs and persistence

Opening pick/ask/overlay creates a promise-backed Job. pick/ask require an attached
GUI and block by default. session overlay open returns immediately unless --block;
the overlay shortcut blocks by default. --no-block returns a job ID for supported
modal commands.

Blocking uses two RPCs: open, then agterm-x.wait. A worker waits on the future and
polls socket disconnect every 50 ms. Only one blocking waiter is accepted per job.
Closing that wait connection invokes job cancellation. There is an ownership gap
between open and wait; intentional nonblocking jobs remain explicitly controlled.

Viewer leases expire after ten seconds without refresh. Losing the final viewer
cancels pick/ask with presentation-lost. It does not terminate ordinary shells, and
GUI loss alone does not cancel a process overlay. Completion is resolved once.
Cancelled/escaped CLI operations return 130; a blocking overlay forwards its exit
code.

Persistence modes:

| Mode | What survives | What does not |
|---|---|---|
| 1 — layout | Saved reconstruction inputs: workspace/session/companion topology, cwd, split and startup strings | Original processes, IDs, variables, VT grid and scrollback |
| 2 — commands | Same layout plus explicit startup-command reexecution | Arbitrary interactive shell history or process memory |
| 3 — live | Existing PTY/VT owners in a surviving daemon, including IDs/PIDs and shell state | Daemon death, logout or reboot |

Layout schema version 1 saves window/workspace names; session IDs for parent remapping;
parent/name/cwd/command; split presence/visibility/command/axis/ratio; and scratch
presence/command. New IDs are allocated on reconstruction. Selection, status, Quick,
overlays, viewer leases, event history, scrollback and process memory are live-only.

Layout writes use a private temporary file and replacement. There is no database,
migration framework or full crash-durable process checkpoint. The GUI launcher
defaults to layout restore when it has to start a new daemon. Command replay is
an explicit daemon mode.

## 10. Current bounds

| Resource | Current value / behavior |
|---|---|
| Ordinary request | 1 MiB |
| Response | 64 MiB; text formatter has a smaller 48 MiB budget |
| Initial request read / send operations | Five-second bounds |
| Deferred wait completion | No completion timeout; disconnect cancellation |
| Socket workers / pending connections | 8 / 64 |
| Unresolved interactive jobs / retained completed results | 4 / 64 |
| Windows / new workspaces per window / total sessions | 8 / 32 / 128 |
| Snapshot surfaces | Up to 32 |
| GUI command queue | Up to 256 |
| Input bytes queued per PtySession | 4 MiB |
| GUI resize request | Maximum 512 columns × 256 rows |
| Ghostty scrollback configuration | 20,000 lines and 32 MiB |
| Viewer lease | Ten seconds |
| Dashboard | First nine root sessions, view-only |

These are current code limits, not capacity benchmarks. Saved-layout validation
does not uniformly mirror all creation-path limits; see remaining-work.md.

## 11. Agent integration

The installer uses Python 3.11+ and accepts --agent, --cli, --python, --root,
--opencode and --dry-run. Default adapters target:

| Agent | Integration |
|---|---|
| Claude Code | settings.json lifecycle command hooks using exec form |
| Codex | config.toml lifecycle hooks plus Windows command override |
| Pi | Extension using current agent_start, agent_settled and UI prompt events |
| OpenCode | Current TUI plugin with local environment/session ownership; optional legacy v1 plugin |

Shared emit.py/reporting code invokes the real CLI with explicit session/pane
targets. It inherits endpoint/token lookup, has bounded subprocess timeouts and
suppresses transport errors. Node reports are serialized to preserve order.
Prompt and tool contents are not collected.

OpenCode's reducer gives pending requests precedence over running sessions, then
failures, then completed/idle. Other agents use their own lifecycle mapping.
These are advisory glyphs, not a universal four-state transition validator.

The installer preflights malformed configuration before writing, preserves unrelated
settings, creates timestamped backups, keeps restrictive modes and is idempotent.
Individual replacements are atomic; the whole installation is not a transaction.
Uninstall, interrupted-upgrade rollback, custom roots and adapter-generation changes
need more work. Mid-execution OpenCode attachment can stay idle until another event.

Real agent applications were not run. Fixture success does not prove every current
agent version accepts the generated configuration. Verify primary agent docs and
installed versions before changing mappings. No actual user agent configuration
was modified during this project work.

## 12. Build and reproduce

### Dependencies

| Component | Exact recorded version / pin |
|---|---|
| C++ | C++23; GCC 14.2 used on Linux |
| CMake / Ninja used | 4.4.4 / 1.13.2; project minimum CMake 3.28 |
| Qt | 6.8+; verified with 6.8.3 and matching private Gui headers |
| Zig | 0.17.x; verified with 0.17.1 |
| Python | 3.11+; Node also required for JavaScript hook fixtures |
| Ghostty | 83fb95624b0439ee660c2679b43b38c8b63769cd, v1.4.0 |
| nlohmann/json | 9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03, v3.11.3 |
| CLI11 | 6c7b07a878ad834957b98d0f9ce1dbe0cb204fc9, v2.4.2 |
| Upstream protocol reference | umputun/agterm 71a9483fd6b4cec0039241f995e1cf659f7849a7 |

The project does not use glaze, the invented starter ghostty_vt_new API, Rust
terminal crates or a WezTerm backend. It does not copy source from the reviewed
agwinterm/agliteterm/Linux/macOS forks. Their presence in the ecosystem document is
context, not a hidden dependency or implementation claim.

Linux GUI build:

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAGTERM_BUILD_GUI=ON \
      -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
    cmake --build build --config Release --parallel 2
    ctest --test-dir build -C Release --output-on-failure

Use the matching MSVC Qt SDK on Windows and Qt clang SDK on macOS. Linux requires
graphics/xkbcommon development files and optionally X11 headers for the global
hotkey. A distribution SDK older than Qt 6.8 is insufficient.

For core-only builds, omit AGTERM_BUILD_GUI=ON. That builds agtermctl, agterm-muxd,
agterm-headless and enabled core tests without Qt.

Offline CMake overrides are FETCHCONTENT_SOURCE_DIR_GHOSTTY,
FETCHCONTENT_SOURCE_DIR_JSON and FETCHCONTENT_SOURCE_DIR_CLI11. ZIG_EXECUTABLE can
select a specific Zig binary. scripts/prefetch_ghostty.py fetches pinned transitive
packages if the normal mirror is unavailable. Do not commit SDKs or build trees.

The Ghostty build disables themes, SIMD dependencies and Kitty image decoding and
selects a baseline CPU target. Retain baseline CPU portability unless a deliberate
target-specific build is being tested.

### Runtime smoke path

From a built repository on a graphical desktop:

    mkdir -p "$HOME/.agterm-x"
    chmod 700 "$HOME/.agterm-x"
    build/agterm --socket "$HOME/.agterm-x/agterm.sock"

The GUI starts its sibling daemon and reconnects to an existing one. From another
shell, append --socket to CLI calls:

    build/agtermctl tree --socket "$HOME/.agterm-x/agterm.sock" --json
    printf 'echo hello_agterm\n' | build/agtermctl session type --stdin \
      --socket "$HOME/.agterm-x/agterm.sock"
    build/agtermctl session text --socket "$HOME/.agterm-x/agterm.sock"

Read-back is asynchronous; the automated integration test polls for output. Closing
the GUI leaves the daemon running. Reopening it should preserve shell IDs/PIDs.
daemon stop is explicit teardown and terminates that daemon's owned sessions.

If the execution environment prohibits AF_UNIX, select --tcp-only and the matching
test configuration explicitly. There is no silent fallback. A manually started
daemon can add --tcp-port 0 and write a readiness file; clients use the reported
127.0.0.1 endpoint and the private token file.

### GUI regressions

    python3 tests/gui_smoke.py --daemon build/agterm-muxd --cli build/agtermctl \
      --driver build/gui-driver --output build/gui-results
    python3 tests/launcher_smoke.py --app build/agterm --cli build/agtermctl \
      --output build/gui-results

These need a real graphical session or supported Linux Xvfb/GPU configuration.
Qt's software scenegraph does not exercise QQuickRhiItem. Add --tcp-only only when
that explicit transport mode is needed.

### Sanitizers

Use the recipe in validation.md. The recorded run used ASan+UBSan with
detect_leaks=0 because the runner could not support LeakSanitizer process inspection.
Do not report that as a leak-check pass. Ghostty's Zig library was not instrumented.

### Documentation

The SVG and HTML outputs are already committed. Validate without Node or a browser:

    python3 scripts/build_architecture_docs.py --check

To regenerate diagrams, follow tools/diagrams/README.md. Edit
docs/architecture/diagrams/*.mmd and catalog.json, render with the pinned Node
toolchain, then run the Python document builder. It checks source/config and SVG
hashes, source paths, generated output freshness and relative Markdown links.
The terminal build does not depend on the documentation renderer.

The GitHub Actions matrix defines Ubuntu 24.04, macOS 15 and Windows 2025 builds;
Linux also exercises GUI controls/launcher. This workflow was provided, not executed
remotely. A documentation check is now included.

## 13. Verification evidence and its boundaries

| Executed check | Result |
|---|---|
| Linux C++23 + actual Ghostty build | Passed |
| Qt 6.8.3 GUI and shader build | Passed |
| Release CTest | 5/5 passed |
| ASan+UBSan CTest | 5/5 passed; leak detection disabled; Zig library not instrumented |
| Core integration | Real shell input/read-back, UTF-8, ANSI, scrollback, resize, exit, transport/authentication and cleanup paths |
| Mux integration | Independent surfaces, companion status, jobs/cancellation, viewer leases, event cursors, terminal encoding and restore modes |
| GUI control tests | Actual QML/QTest keyboard, split, scratch, Quick, picker filtering/click, prompt input/click, Escape and dashboard |
| GUI close/reopen | Same session IDs, shell PID, shell variable and output produced while GUI absent |
| Actual GUI launcher | Detached daemon launch and reattach passed |
| QRhi execution | Vulkan through SwiftShader under Xvfb, not a hardware GPU benchmark |
| Hooks | Config preservation/idempotence/backups, malformed-input preflight, generated hook execution and Node lifecycle fixtures |
| Windows core cross-build | Ten translation units; agtermctl.exe and agterm-muxd.exe linked against real Windows Ghostty |
| Architecture | 32 Mermaid diagrams rendered, visually inspected, image/search/mobile checks and source/hash/link validation |
| Git delivery | Bundle checksum, object verification, exact source import, clean tree/no remote and existing-destination refusal tested |

Not run or not measured:

- Native Windows 11/MSVC/Qt/Direct3D/ConPTY/global-hotkey execution.
- Native macOS/Metal/Carbon execution.
- AF_UNIX runtime in the restricted runner.
- Global shortcut interaction, real IME composition and physical HiDPI monitors.
- Actual Claude Code, Codex, Pi and OpenCode application runs.
- Original Swift agtermctl/server differential suite.
- Hardware 120 FPS, input latency and large-workload performance.
- LeakSanitizer, ThreadSanitizer and long-duration resource/churn checks.
- Remote CI execution, signed installers, notarization and native upgrade transactions.

Earlier builds and GUI runs occurred before the documentation pass on the same
source baseline. The repository/handover pass preserved terminal, hook and regression
code byte-for-byte; it did not rerun native runtime suites just to regenerate docs.

The execution environment's /home tree can be recreated between sessions. The
conversation workspace's exported bundle was used successfully to restore the exact
repository when that occurred. Treat the delivered bundle as authoritative; do not
assume a temporary SDK/build/cache path exists on the next machine.

## 14. Remaining work and recommended first tasks

The full backlog with acceptance criteria is in remaining-work.md. There is no
honest single "percentage complete" for the original 100%-parity goal.

### First: establish the compatibility target and native evidence

1. Reproduce a clean local build and the existing test suite.
2. Inventory every command, option, default, response, event and exit code for the
   pinned upstream revision. Compare that inventory to the two current CLI parsers
   and MuxState::dispatch.
3. Add differential tests using the real upstream CLI/server when available, with
   normalization limited to volatile IDs and timestamps.
4. Reject unsupported optional arguments consistently, or implement them. Successful
   base commands must not silently imply unsupported features were honored.
5. Execute native Windows, macOS and Linux AF_UNIX checks. Keep separate evidence
   for compilation, linking, runtime and desktop interaction.

The broadest missing compatibility areas are remote-overlay streaming, HTML/HUD
overlays, advanced picker/prompt choice/style/follow semantics, creation options,
complete human output/help and the upstream agent ownership/status behavior.

### Then: interaction and lifecycle correctness

- Complete terminal IME, mouse reporting, accessibility, hyperlink and glyph/style
  behavior with concrete editor/TUI fixtures.
- Implement Wayland global-shortcut integration and validate global hotkey ownership
  with several GUI processes/windows.
- Test malformed/stale readiness, token rotation, concurrent launch and daemon
  restart while a GUI is still attached.
- Harden layout validation and schema migration; preserve the distinction between
  fresh-shell recovery and live daemon reconnect.
- Test prompt/overlay ownership around the open-to-wait gap and all cancellation
  routes.

### Then: real agents, measurements and deployment

- Run versioned end-to-end agent scenarios, including nested sessions and permission
  automation; update the supported agent-version matrix.
- Measure model-lock contention, snapshot serialization, frame time, input latency,
  memory, handle/thread counts and many-pane output before changing transport.
- Validate the new Linux .deb on Kubuntu/Discover, including upgrades/removal and
  native Wayland. Add a Windows installer and macOS bundle/signing workflow and
  maintain dependency notices. Linux packaging/source-build instructions now exist.
- Record a project licensing decision before public distribution; none was selected
  as part of this local repository handoff.

## 15. Concrete engineering concerns to investigate

These are source-grounded follow-up candidates, not changes already implemented.

| Concern | Location / consequence | Suggested bounded next experiment |
|---|---|---|
| Long work under model mutex | mux.cpp holds it through spawn/stop/layout/frame work | Measure a slow lifecycle operation while tree/text clients run; split operation preparation and ownership commit if needed |
| JSON polling and full tree metadata | Bridge snapshot loop targets 120 Hz | Profile serialization/allocation before adopting binary/shared-memory frames |
| Atlas capacity | terminal_renderer.cpp falls back when full | Add a deterministic Unicode-capacity fixture, then an eviction/rebuild/multi-atlas policy |
| Pane cache retirement | Bridge caches by pane ID | Churn sessions and measure retained cache size; retire only vanished owners without breaking independent-view full snapshots |
| Separate open/wait requests | Cancellation ownership starts at wait | Define TTL/owner semantics that preserve deliberate nonblocking jobs |
| Multiple hotkey registrations | Per-GUI GlobalHotkey object | Native multiwindow test and deliberate routing/ownership design |
| Persistence schema gaps | Layout omits selection/status/Quick/overlays/scrollback | Validate what should persist; add explicit migrations instead of promising process checkpointing |
| Saved-layout limit enforcement | Loading differs from creation checks | Consistent bounded validation before allocating processes |
| Installer partial failures | Atomic per file, not per installation | Recovery/rollback/uninstall fixtures preserving unrelated user settings |
| Advisory status ownership | Current adapters intentionally smaller than upstream | Real-agent session-family and permission ordering fixtures |

Keep the known invariants while addressing these concerns. In particular, do not
move PTY ownership back into Qt or make event/damage reads destructive to simplify
one test.

## 16. Completion and reporting expectations for the next agent

For each meaningful change:

- State the concrete behavior changed and its scope.
- Run the existing relevant regressions and a focused check for the corrected
  behavior. Do not substitute a screenshot or compile pass for lifecycle correctness.
- Record actual OS/toolchain/graphics/transport used.
- Keep current limitations and NOT RUN evidence visible.
- Update the compatibility contract when adding/changing wire or CLI behavior.
- Regenerate affected diagrams, validate docs and commit the work.
- Export the clean main branch using scripts/export_repository.py when producing
  another handoff. Record the final commit and verification status.

A release claim requires the relevant remaining-work acceptance gates to pass.
A documented subset can still be a useful development release, but it must be
named as such.

## 17. Final quick-start checklist

After importing the bundle:

    cd /home/vlad/Projects/agterm-x
    git status
    git log --oneline -3
    git fsck --full
    python3 scripts/build_architecture_docs.py --check

Then read compatibility.md and remaining-work.md, configure the available native
toolchain and reproduce the existing tests. Start with the narrowest unresolved
compatibility or lifecycle issue that can be demonstrated on that machine.

The next agent's first deliverable should be an evidence-backed compatibility/native
validation inventory and a concrete first correction, not another invented starter
architecture or a blanket assertion that milestones 1–4 are production-complete.
