# Architecture decisions and trade-offs

This record documents the implementation as it exists at prototype 0.4.0. It
reconciles the starter handoff with the actual code; it does not imply that all
release requirements have passed. See [the atlas](architecture/README.md) for the
structure and [remaining work](remaining-work.md) for acceptance gates.

## ADR-01 — C++23 with a Qt Quick/QRhi presentation process

**Status:** implemented; Linux build and software Vulkan execution verified.

Qt supplies windows, QML controls, font fallback, input methods and a rendering
interface. TerminalItem is a QQuickRhiItem and TerminalRenderer builds a glyph atlas
and per-row GPU vertices. shellsteadctl and shellstead-muxd do not depend on Qt.

| Alternative | Benefit | Cost relative to the implementation |
|---|---|---|
| Rust GUI toolkit | Different ecosystem and reusable terminal/UI crates | Rebuild current UI, platform integration and C++ interfaces |
| Native UI per OS | Direct platform integration | Multiple UI implementations and behavior to maintain |
| WezTerm shim | Quick reuse of a mature terminal | Different process/model ownership; raw CLI translation does not guarantee shellstead wire/tree parity |

**Consequences:** matching Qt 6.8+ private Gui/QRhi headers are a build constraint.
The renderer is custom: full terminal input, accessibility and text fidelity are
still the project's responsibility. GPU backend selection does not prove a
specific backend was tested on its native platform.

Sources: [CMake](../CMakeLists.txt), [renderer](../src/gui/terminal_renderer.cpp).

## ADR-02 — Real Ghostty VT C API plus native PTY adapters

**Status:** implemented; POSIX runtime tested on Linux, Windows cross-linked.

PtySession includes the actual pinned Ghostty headers. IPtyProcess hides forkpty
and ConPTY process creation, I/O, resize and stop operations. SpawnOptions contains
an argv vector; shell syntax is enabled only through explicit shell invocation.

| Alternative | Benefit | Cost |
|---|---|---|
| Another terminal engine | Different license/API/performance choices | New VT behavior and extraction integration to validate |
| Handwritten VT parser | Complete local ownership | Large correctness and compatibility burden |
| Cross-platform PTY library | Less platform code | Additional dependency and lifecycle semantics to audit |

**Consequences:** Ghostty is built with Zig and immutable source pins. The current
configuration disables Kitty graphics. Windows host pipe endpoints are overlapped;
ConPTY-facing endpoints are synchronous. Resize releases the VT mutex before the
native console call so output can continue draining.

Sources: [PTY interface](../include/shellstead/pty_session.hpp),
[POSIX adapter](../src/pty_posix.cpp), [Windows adapter](../src/pty_windows.cpp).

## ADR-03 — Upstream-shaped JSON over AF_UNIX, optional token-authenticated loopback

**Status:** implemented; authenticated TCP exercised; native AF_UNIX execution open.

Ordinary messages use nested args/result envelopes and newline framing. The shared
protocol helpers use nlohmann/json; CLI11 handles command syntax. This differs from
the starter's flattened glaze structs and matches the verified upstream shape.

| Alternative | Benefit | Cost |
|---|---|---|
| Qt QLocalServer / Windows named-pipe control | Convenient Qt integration | Qt dependency or different transport for the standalone CLI; different upstream endpoint semantics |
| HTTP/gRPC | Familiar RPC tooling and schemas | Additional transport/protocol surface; not ordinary upstream wire compatibility |
| Only AF_UNIX | Smaller local protocol surface | Does not address every guest/native boundary |

**Consequences:** TCP binds only 127.0.0.1 and requires a per-launch random token
stored in a private file. It is an extension, not a promise of universal WSL/Docker
connectivity. Native clients remain same-user control clients with broad terminal
authority. Request and response caps are explicit.

Sources: [IPC](../src/ipc_server.cpp), [platform helpers](../src/platform.cpp),
[compatibility](compatibility.md).

## ADR-04 — Detached daemon owns processes and terminal state

**Status:** implemented and covered by actual GUI close/reopen tests on Linux.

shellstead-muxd owns the model, PTYs, Ghostty terminals, jobs and event ring. GUI clients
hold renewable viewer leases and local frame caches. Closing the GUI detaches its
lease but does not release a PTY owner.

| Alternative | Benefit | Cost |
|---|---|---|
| GUI owns PTYs | Simpler startup | GUI exit kills live session ownership |
| Layout-only restore | Small persistence model | New shells lose variables/jobs/process state |
| External platform multiplexer | Reuse existing process persistence | Additional runtime and platform constraints; integration semantics differ |

**Consequences:** Mode 3 is reconnect to a surviving process. Mode 1 reconstructs
fresh shells and Mode 2 reruns recorded startup commands from layout JSON. Daemon
crash/logout/reboot cannot preserve process memory. Service startup, migrations and
upgrade behavior remain separate work.

Sources: [mux](../src/mux.cpp), [daemon entry](../src/muxd_main.cpp),
[launcher smoke](../tests/launcher_smoke.py).

## ADR-05 — Separate PTYs for split, scratch, Quick and overlays

**Status:** implemented with bounded surface topology.

A session retains one primary, at most one split and at most one scratch pane.
A companion is a separate session with a parent ID. Quick has one daemon-wide PTY.
An overlay job owns another PTY and is presented above the continuing underlying
surface.

**Alternative:** reuse or suspend the underlying pane process. That saves a process
but makes restoration, cancellation and terminal-mode ownership much harder.

**Consequences:** hide and close have different semantics. Hiding a split or scratch
preserves its shell. Explicit split close releases it. Overlay close ends only the
overlay process. The current model is not an arbitrary recursive split tree.

Sources: [mux domain](../src/mux.cpp), [session presentation](../src/gui/qml/SessionView.qml).

## ADR-06 — Promise-backed jobs for interactive requests

**Status:** implemented with a project-specific open/wait protocol.

Open creates a job, then the CLI issues a separate agterm-x.wait RPC (also accepted as shellstead.wait). A worker polls
the future and socket, invoking cancellation on disconnect. GUI answers arrive as
ordinary commands and validate the viewer/window relationship.

| Alternative | Benefit | Cost |
|---|---|---|
| Block the GUI thread until CLI interaction finishes | Minimal synchronization code | Frozen rendering/input and deadlock risk |
| Poll result from the CLI | Simpler socket workers | Polling latency and weaker disconnect ownership |
| Keep one streaming request connection for all interaction | More direct lifetime ownership | Requires another framing/handshake contract |

**Consequences:** the implementation has eight socket workers and at most four
unresolved interactive jobs. Completed results retain only the latest 64 jobs.
The open-to-wait interval remains an ownership gap; nonblocking jobs intentionally
need explicit cancellation/result retrieval. Upstream remote-overlay streaming is
not implemented by this wait extension.

Sources: [ControlReply](../include/shellstead/ipc.hpp), [worker loop](../src/ipc_server.cpp),
[extended CLI](../src/cli_extended.cpp).

## ADR-07 — Revisioned row snapshots and independent event cursors

**Status:** implemented; correctness fixtures and GUI rendering exercised.

VT damage is copied into cached rows tagged with revisions. Each GUI tracks its own
per-pane revision. Separately, events use a 4096-entry non-destructive ring with a
run UUID and sequence cursor. Reading either channel cannot consume another
client's update.

**Alternative:** destructive damage/event drains are simpler but break multiple
viewers. Binary or shared-memory frames could reduce copying but add protocol and
lifecycle complexity.

**Consequences:** JSON snapshots are intentionally straightforward. A 120 Hz timer
is not a latency or presentation guarantee. Profiling must precede a transport
rewrite. Event expiry is reported as a gap with a new anchor, not silently replayed.

Sources: [VT frames](../src/pty_frame.cpp), [event ring](../include/shellstead/protocol.hpp),
[Bridge](../src/gui/bridge.cpp).

## ADR-08 — Bounded queues and explicit thread ownership

**Status:** implemented; broader stress and resource validation remain open.

Output readers feed Ghostty under the VT mutex. A separate bounded input queue and
writer avoid blocking the reader on terminal replies. Server workers serialize
model operations with one mutex. Bridge RPC runs off the Qt GUI thread, and Qt's
synchronize boundary transfers state to the renderer.

**Alternative:** lock-free model snapshots, a single actor loop, or per-session
actors can reduce contention but require a more explicit operation/lifetime model.

**Consequences:** bounded queues reject excess work. Spawn/stop/layout I/O still
occur while the model mutex is held, so worker count does not guarantee low latency.
Viewer frame-cache retirement and glyph-atlas capacity require long-running tests.

Sources: [daemon concurrency](architecture/runtime.md),
[PTY writer](../src/pty_session.cpp), [Bridge worker](../src/gui/bridge.cpp).

## ADR-09 — Advisory hooks with explicit installation

**Status:** installer and fixtures implemented; real agent validation outstanding.

The installer preflights configuration, preserves unrelated settings, creates
backups and replaces individual files atomically. Agent adapters report only the
four status values through the CLI. Errors time out and are suppressed.

**Alternative:** scrape agent output or inspect process internals. That can avoid
installation but couples state inference to unstable output and risks collecting
irrelevant content.

**Consequences:** mappings are version-sensitive and advisory. Installation is not
a multi-file transaction; rollback/uninstall and interrupted upgrade behavior need
work. No hook installation into the user's actual agent configuration was performed
during project creation.

Sources: [hook installer](../scripts/install_hooks.py), [hooks contract](hooks.md).

## ADR-10 — Source-first delivery with pinned dependencies

**Status:** CMake build and CI definitions present; Linux local .deb implemented;
native package-manager transactions and other-platform bundles remain open.

Keep source builds supported alongside Debian/Ubuntu packages; Arch and other
distributions remain valid additional targets. Third-party C++/VT sources are
pinned, Qt is supplied externally for source builds and optional documentation
tools have their own lockfile. The local Linux binary package includes its matching
Qt runtime privately, because the GUI uses QRhi private headers and the target
Kubuntu version supplies a different Qt minor version.

**Consequences:** Linux package files include relative runtime search paths,
Wayland/X11 plugins, desktop/icon/AppStream integration and dependency notices.
They do not change system Qt, inject private Qt paths into child-shell environments,
enable services, or terminate sessions on upgrade/removal. Native installation and
upgrade tests, other-platform installers and signing remain release deliverables.
This Git repository/bundle is the source handoff; the separate .deb is installed
with the target system's package manager.

Sources: [dependencies](dependencies.md), [CI](../.github/workflows/ci.yml),
[repository handoff](local-repository.md), [Linux package](installation-linux.md).
