# Architecture decisions and trade-offs

This record tracks decisions from the original prototype through 0.5.0. It was
reconciled with the source on **2026-11-16**. Dated updates preserve the evidence
and limitations at that time; later entries supersede earlier validation gaps.
In particular, the 13 November GPU measurements and portal implementation supersede
earlier statements that those features or measurements were absent. See the
[current overview](architecture.md), [atlas](architecture/README.md), and
[remaining work](remaining-work.md) for current behavior and acceptance gates.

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

## ADR-03 — Shellstead JSON over AF_UNIX, optional token-authenticated loopback

**Status:** implemented; Linux AF_UNIX and authenticated TCP exercised; native Windows/macOS execution remains open.

Ordinary messages use nested args/result envelopes and newline framing. The shared
protocol helpers use nlohmann/json; CLI11 handles command syntax. This differs from
the starter's flattened glaze structs and defines the Shellstead wire shape.

| Alternative | Benefit | Cost |
|---|---|---|
| Qt QLocalServer / Windows named-pipe control | Convenient Qt integration | Qt dependency or different transport for the standalone CLI; different endpoint semantics |
| HTTP/gRPC | Familiar RPC tooling and schemas | Additional transport/protocol surface; not the Shellstead wire protocol |
| Only AF_UNIX | Smaller local protocol surface | Does not address every guest/native boundary |

**Consequences:** TCP binds only 127.0.0.1 and requires a per-launch random token
stored in a private file. It is an extension, not a promise of universal WSL/Docker
connectivity. Native clients remain same-user control clients with broad terminal
authority. Request and response caps are explicit.

Sources: [IPC](../src/ipc_server.cpp), [platform helpers](../src/platform.cpp),
[remaining work](remaining-work.md).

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

**Status:** implemented with promise-backed deferred replies; the original
two-RPC CLI open/wait handoff has been superseded.

The CLI sends `block: true` on the opening request for blocking pick/ask/overlay
operations. The opening connection receives the final result and owns disconnect
cancellation. Ordinary workers transfer pending replies to the completion monitor;
they do not stay occupied until the user answers. A separate `shellstead.wait`
remains supported for independently opened jobs. GUI answers arrive as ordinary
commands and validate the viewer/window relationship.

| Alternative | Benefit | Cost |
|---|---|---|
| Block the GUI thread until CLI interaction finishes | Minimal synchronization code | Frozen rendering/input and deadlock risk |
| Poll result from the CLI | Simpler socket workers | Polling latency and weaker disconnect ownership |
| Keep a persistent streaming session for all commands | Reuse transport connections | Requires additional framing/lifetime handling beyond one deferred opening RPC |

**Consequences:** the implementation has eight ordinary socket workers, a default
64 deferred-reply limit and at most four unresolved interactive jobs. Completed
results retain only the latest 64 jobs. Nonblocking jobs intentionally need explicit
cancellation/result retrieval; the blocking CLI no longer has an open-to-wait
ownership gap. Remote overlay streaming is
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

**Consequences:** bounded queues reject excess work. Runtime spawn/initial VT setup,
config/image reads and probes, live-pane operations, layout writes and final pane
destruction run outside the model mutex on dedicated bounded workers. The dated
updates below describe reservations, ownership fences and shutdown ordering. Pure
model validation and metadata copies still hold the mutex. Viewer cache retirement
and glyph-atlas eviction have bounded regression coverage; multi-hour workloads
and native platforms still need evidence. Client connect/write cancellation and
PTY write backpressure remain [known defects](remaining-work.md#confirmed-open-defects--2026-11-16).

Sources: [daemon concurrency](architecture/runtime.md),
[PTY writer](../src/pty_session.cpp), [Bridge worker](../src/gui/bridge.cpp).

### Reliability update — 2026-11-10

Restore validates the whole bounded v1 layout before staging new process owners.
The model is published only after every spawn succeeds. A failed restore preserves
the source layout; destruction never implicitly saves it. Saved commands survive
layout-only restore so a later explicit commands restore can execute them.

`LayoutStore` accepts immutable snapshots, coalesces pending saves, serializes clears
after earlier writes, and reports failures through `version.result.persistence`.
Failed latest state retries with capped backoff. Explicit capture acknowledges an
actual attempt; explicit shutdown attempts queued state once and reports any error.
Transient model changes do not advance persistence generations. After a clear,
only a subsequent persisted-layout change or explicit capture recreates the file.

Private temporary files and atomic replacement provide atomic visibility. The POSIX
writer does not fsync the file/directory, and the Windows writer uses
`MOVEFILE_WRITE_THROUGH` without a separate `FlushFileBuffers`; power-loss durability
is not guaranteed. Shutdown bounds retry scheduling, not a filesystem syscall that
the OS has blocked. Process cleanup and off-lock lifecycle execution are
documented in the updates below.

File overlays retain at most 1 MiB of valid UTF-8. A truncated leading code point is
omitted; malformed bytes and incomplete trailing sequences become U+FFFD. Line-tail
selection follows decoding. A serialization failure produces a fixed error envelope
before socket writes begin; a partially sent response is closed without appending
another envelope.

Sources: [layout validation](../src/layout.cpp), [layout writer](../src/layout_store.cpp),
[overlay reader](../src/overlay_text.cpp), [transport](../src/ipc_server.cpp).

### Lifecycle and deferred IPC update — 2026-11-11

Ordinary control workers transfer deferred replies to a shared registry (default
64). One monitor handles disconnects, completion and fair nonblocking response
writes, with bounded buffers and write deadlines. Overload cancels any newly
created waiting operation. Cancellation callbacks execute outside transport locks
and enqueue process cleanup instead of joining a PTY.

PTY shutdown now cancels input before joining the writer. Spawn/resize/stop share
a lifecycle mutex; ConPTY output remains draining during console close. POSIX
observes shell exit independently from PTY EOF and retains the waitable child until
cleanup. It terminates processes still in that owned session even after the shell
exits, including leaderless groups. Linux uses pidfds; macOS/old-kernel fallback
revalidates birth time/session immediately before signalling but retains a small
PID-reuse race. A child that deliberately creates another session is excluded.

Four retirement workers perform final pane cleanup outside the model lock. Close
responses and overlay completion remain fenced on actual teardown. Admission
counts live owners and outstanding retirement sequences, bounding metadata even
when later work finishes before an earlier cleanup. Queues are bounded; kernel
process or filesystem stalls can still delay shutdown. The off-lock pane, file,
and creation queues below complete this separation.

Sources: [retirement](../src/retirement.cpp), [POSIX backend](../src/pty_posix.cpp),
[Windows backend](../src/pty_windows.cpp), [transport](../src/ipc_server.cpp).

## ADR-09 — Advisory hooks with explicit installation

**Status:** installer and fixtures implemented; real agent validation outstanding.

The installer preflights configuration, preserves unrelated settings, creates
backups and replaces individual files atomically across Antigravity, Claude Code,
Codex CLI, Pi, and OpenCode. Agent adapters report only the four status values
through the CLI (with `--antigravity` also emitting Antigravity's required stdout
JSON response and auto-allowing `shellstead` MCP calls). Errors time out and are
suppressed.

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
tools have their own lockfile. On Linux, the base `shellstead` binary and package
stay Chromium-free, and optional HTML/URL overlay support builds as a separate
startup-loaded plugin (`shellstead-webengine.so` + `WebOverlay.qml`) packaged into an
optional `shellstead-webengine` add-on `.deb` that depends on the distribution's
Qt WebEngine runtime packages. Packaging supports both system distro Qt (`--qt /usr`,
where runtime packages match the build Qt minor version) and private bundled Qt
(`--qt /path/to/Qt/...`, when the host distribution ships a different Qt minor
version for QRhi private headers). Same-minor Qt WebEngine patch differences (for example,
a distro `6.10.3` Qt WebEngine update on a `6.10.2` runtime) are permitted by `QPluginLoader`
and the Debian package bounds (`>= <qt>~, << <next-minor>~`) and surfaced with both version
numbers in **About Shellstead**, whereas cross-minor mismatches remain disallowed because
`libQt6WebEngineCore` imports minor-coupled `Qt_6_PRIVATE_API` symbols. Startup plugin
auto-loading can be overridden on the command line (`--no-webengine` or `--webengine
auto|off|PATH`) or via `SHELLSTEAD_WEBENGINE_PLUGIN`.

**Consequences:** Linux package files include relative runtime search paths,
Wayland/X11 plugins, desktop/icon/AppStream integration and dependency notices.
They do not change system Qt, inject private Qt paths into child-shell environments,
enable services, or terminate sessions on upgrade/removal. Native installation and
upgrade tests, other-platform installers and signing remain release deliverables.
This Git repository/bundle is the source handoff; the separate .deb is installed
with the target system's package manager.

Sources: [dependencies](dependencies.md), [CI](../.github/workflows/ci.yml),
[offline export](../CONTRIBUTING.md#offline--air-gapped-export), [Linux package](installation-linux.md).

## Overlay file execution boundary — 2026-11-11

`OverlayFileReader` owns two threads and at most eight queued, active or unread
completion records. Requests carry copied paths/options, job IDs, generations and
cancellation tickets. Workers never retain model or pane owners. The model applies
results only to the matching live overlay reservation and viewer lease.

Initial file opens reserve a hidden slot and return a deferred response containing
the first content or a read error. Follow refreshes leave existing content in place
until completion. Close/disconnect cancels publication and frees the model slot;
the reader retains capacity while an active filesystem call finishes. Queue
saturation fails a new open and defers a follow refresh until capacity returns.

Shutdown resolves pending opens before joining workers outside the model mutex.
Filesystem call duration cannot be bounded by cancellation; this is an explicit
operational limit. Tick hold times and file-reader occupancy are exposed by
`version`. The pane-operation and creation boundaries are recorded below.

## Ordered pane operations and close ownership — 2026-11-11

Live-pane terminal work uses four `PaneOperations` workers with 64 queued/active
requests. The scheduler preserves admission order for every pane in a request;
blocked work holds queue capacity without consuming a worker. Callables own copied
arguments and strong pane leases, never references into the mutable model. Queued
reads may be cancelled; accepted mutations continue if the requester disconnects.
Shutdown cancels queued work and joins active operations before model destruction.

Close barriers track exact detached-pane retirement futures, including panes still
held by operations and already-finishing overlay jobs. Final-owner cleanup remains
on retirement workers. Snapshot metadata is fixed at admission and frames are
captured later with independent cursors; it is not a simultaneous cross-pane VT
snapshot. Delayed snapshots do not mutate the model; epoch and subscription
retirement in Bridge handles stale GUI replies as documented below.

The IPC worker gives futures at most 1 ms to finish before transferring them to the
existing deferred registry. This keeps short operations from routinely paying the
monitor's poll interval without allowing long waits to consume ordinary workers.
Queue counters are available in `version.paneOperations`; formal 60/120 Hz
hardware presentation budgets remain open.


## Reserved runtime session creation — 2026-11-11

Session/companion creation, new windows and recent-group reopen use `CreationQueue`
with two workers and 16 queued/active tasks. Model capacity includes pending
reservations. Workers receive copied launch data and stable destination IDs, stage
all owners outside the model lock, then re-find the workspace/parent and check the
window's theme generation before publication. Moves, closure, disconnect and
shutdown invalidate pending work. A recent group publishes completely or retains
its source for retry; a failed new window leaves no empty window in the model.

Every reservation has a retirement-queue completion event, including work cancelled
before its worker starts. Failed/stale candidates release all owners and await
actual cleanup before the reservation completes. Close/move responses fence that
event. Shutdown joins creation workers before releasing model owners or stopping
retirement workers. OS calls remain potentially blocking for an individual worker.

A staged shell can send commands before its session becomes visible. Up to 64
early session/message requests with globally routed explicit session IDs wait for
publication. Commit replays them before later callers can overtake startup updates;
tick polls deferred results and invokes cancellation callbacks outside the model
lock. Failure settles waiting requests after rollback. This preserves startup hooks
without occupying ordinary IPC workers. Queue occupancy and commit lock-hold
metrics are exposed through `version`.

Split, scratch replacement, first Quick creation and command-overlay creation were
subsequently moved onto the bounded creation queue as well.


## Runtime pane slots and bounded file operations — 2026-11-12

All runtime pane creation now uses reservations. Split/scratch hide and parent or
workspace move invalidate pending candidates. Scratch replacement keeps the old
pane published until success and retains its reservation through old-owner cleanup;
parent close therefore also fences a replaced pane still held by a capture lease.
Command overlays reserve job capacity but remain hidden until the PTY is ready.
Quick theme admission occurs under the model lock, with execution/waiting outside.

Config reads and image probes use a separate instance of the bounded work executor:
two workers, eight queued/active requests. Ordinary IPC workers return deferred
responses. Config parsing reads a complete regular file of at most 64 KiB, rejects
JSON nesting beyond 16, and commits only to its captured window/UI generation.
Image work reserves the exact overlay slot and counts toward the four-job limit;
close/move/cancellation cannot publish a late result into that slot. Filesystem
exceptions become protocol errors. Pending file work participates in shutdown and
reservation fences; an active kernel call remains non-interruptible.

Pure transient changes do not mark the layout dirty. Split visibility is persisted,
including when changed through focus; scratch visibility and Quick are transient.
Temporary GUI prompt/command logging was removed; no prompt text or commands are
written to the former fixed debug paths by the bridge.


## Snapshot metadata negotiation and GUI backpressure — 2026-11-12

`snapshot-metadata-cursor` and `snapshot-frame-runs` are negotiated through `version`. A viewer may send
`sinceRevision`; only the current revision previously offered to that lease can
omit metadata, and `frameFormat: "runs"` opts into compact run-length encoded rows.
Full bootstrap, unknown/stale/future cursors and legacy requests
return complete metadata and `"cells"` rows. `metadataIncluded=false` means retain the previous UI,
not clear it. Model revisions, per-pane VT revisions and layout generations remain
separate. Process exit metadata publishes at tick's model revision.

Bridge uses attach epochs, reference-counted subscription generations and
metadata-derived pane ownership. It retires frames on unsubscribe/closure/reconnect,
keeps at most 32 entries / 16 MiB of compact encoded cache data, and resets evicted
cursors to zero. This budget excludes transient wire/JSON objects, TerminalItem
copies and GPU allocations. Oversized frames may render but are not retained.
`GlyphAtlas` bounds texture tile slots in a single `2048×2048` LRU atlas with
active-frame touch protection and partial `QRhiTextureUploadDescription` uploads
(collapsing to a full upload above 64 dirty tiles).

A single queued delivery applies backpressure to the worker. After the GUI consumes
it, the next capture uses the last applied frame cursor, so daemon row revisions
coalesce every intervening change. Commands/results are not silently discarded.
Stop-aware waits and cancellable RPC prevent shutdown waiting for a blocked GUI.
This keeps the current transport and avoids a second full-frame merger in the
network worker. Formal 60/120 Hz hardware budgets and native Windows/macOS execution
remain open release gates in [remaining work](remaining-work.md).


## ADR-11 — Concurrent protocol validation and bounded Linux evidence

**Status:** implemented and verified on Linux (2026-11-12).

Concurrent per-request `std::regex` compilation exposed a TSan report in the
shared libstdc++ locale facet cache. Exact deterministic predicates now handle
all three registry patterns (plain names, optional hex colors and decimal digits).
The fallback retains at most 16 compiled expressions in a FIFO queue, with
compilation/cache access serialized; each match owns a regex copy across eviction.
The fallback returns false on invalid regex or matching failure. It is available
for future schemas; schema patterns are application-owned, not supplied by RPC clients.

The regression checks cold concurrent validation, concurrent fallback compilation
and eviction, backreferences, search semantics and all-byte differential equivalence
of the optimized predicates. The bounded mixed workload records exact quiescent
FD/thread/child recovery separately from RSS. Headless C++ sanitizer coverage does
not imply instrumentation of Zig/Ghostty, Qt/GUI or native Windows/macOS.

The manual frame-stage benchmark isolates VT/capture/JSON elapsed costs without
privileged sampling. Its unoptimized-build data guides further measurement;
optimized end-to-end budgets and hardware 120 Hz presentation remain R07.

Sources: [validator](../include/shellstead/protocol_schema.hpp),
[concurrent regression](../tests/protocol_validation_test.cpp),
[resource stress](../tests/stress_integration.py),
[frame-stage benchmark](../tests/frame_benchmark.cpp), [validation](validation.md).

## Wayland GlobalShortcuts portal and single GUI owner — 2026-11-13

Linux Wayland builds (`SHELLSTEAD_HAVE_PORTAL`, linking `Qt6::DBus`) implement the
`Ctrl+\`` Quick Terminal shortcut via [`PortalShortcut`](../src/gui/portal_shortcut.hpp)
when `QGuiApplication::platformName()` starts with `wayland` or `XDG_SESSION_TYPE` is
`wayland`. Each active instance opens an isolated `QDBusConnection::connectToBus`
session connection so `org.freedesktop.host.portal.Registry.Register` establishes the
`local.shellstead.Shellstead` application identity before `CreateSession` and
`BindShortcuts` (`toggle-quick`, `preferred_trigger` `CTRL+grave`), while tolerating
`UnknownMethod`/`UnknownInterface` responses on older portals. Requests subscribe to
`org.freedesktop.portal.Request::Response` before invoking portal methods, enforce
timeout cancellation and stale-reply filtering via generation/request serials, ignore
duplicate key repeats until `Deactivated`, track `ShortcutsChanged` and
`Session::Closed`, and re-register when `org.freedesktop.portal.Desktop` restarts. When
`Activated` supplies an activation token, [`main.cpp`](../src/gui/main.cpp) applies
`XDG_ACTIVATION_TOKEN` only across `quick->requestActivate()` and restores or clears
the variable synchronously afterwards so child processes do not inherit it. When
`XDG_SESSION_TYPE` is `wayland`, [`GlobalHotkey`](../src/gui/hotkey.cpp) never falls
back to `XGrabKey`.

Only one GUI process owns the global shortcut at a time. `GlobalHotkey` acquires a
non-expiring `QLockFile` (`shellstead-global-shortcut.lock` in
`QStandardPaths::RuntimeLocation`) before calling `PortalShortcut::start()` or
`registerNative()`, and secondary GUI processes poll at `1000 ms` intervals so they take
over cleanly only after the primary owner exits instead of opening competing
compositor prompts or split registration state across windows.

**Limits:** [`tests/portal_shortcut_test.cpp`](../tests/portal_shortcut_test.cpp) verifies
portal registration races, denials, timeouts, service restarts and cross-process
`QLockFile` ownership takeover against an isolated session D-Bus fixture (`FakePortal`);
live desktop compositor permission prompts on KDE/GNOME Wayland and standalone
non-XWayland X11 / Windows / macOS hotkey behavior remain open native validation gates.

Sources: [`portal_shortcut.hpp`](../src/gui/portal_shortcut.hpp),
[`portal_shortcut.cpp`](../src/gui/portal_shortcut.cpp),
[`hotkey.hpp`](../src/gui/hotkey.hpp), [`hotkey.cpp`](../src/gui/hotkey.cpp),
[`main.cpp`](../src/gui/main.cpp), [`portal_shortcut_test.cpp`](../tests/portal_shortcut_test.cpp),
[validation](validation.md).

## Hardware GPU presentation measurements and budget — 2026-11-13

Release (`-O3 -DNDEBUG`, Ghostty `ReleaseFast`) GPU measurements on the local `120.00 Hz`
KDE desktop (`1280×820`, `AF_UNIX`, [`gui_performance.py`](../tests/gui_performance.py),
[`gui_driver.cpp`](../tests/gui_driver.cpp)) establish the single-pane presentation budget
and record the current multi-pane ceiling:

- **Single-pane (`127×41`):** sustains `117.32 swaps/s` (`704` swaps / `6.00 s`;
  interval median `8.39 ms`, p95 `8.90 ms`, max `17.36 ms`) on Wayland and
  `118.99 swaps/s` (`714` swaps / `6.00 s`; interval median `8.38 ms`, p95 `8.92 ms`,
  max `16.66 ms`) on XWayland, with `8.65 ms` / `8.91 ms` median Enter-to-GUI merge,
  `14.30 ms` / `10.15 ms` median Enter-to-next-swap, `~204–206 MiB` RSS, `47` `GlyphAtlas`
  slots, `0` evictions, `0` fallback hits, and `1` cached frame (`1,686` encoded bytes).
- **16-pane Dashboard (`8` split sessions scrolling concurrently at `~66 lines/s` each):**
  sustains `37.00 swaps/s` (interval median `27.23 ms`, p95 `28.47 ms`, max `34.65 ms`)
  on Wayland (`127×41` panes) and `38.00 swaps/s` (median `27.08 ms`, p95 `28.27 ms`,
  max `36.68 ms`) on XWayland (`100×30` panes), while `control_tree_rpc` stays at
  `1.16 ms` / `1.15 ms` median (`1.64 ms` / `1.57 ms` p95), RSS measures
  `473.86` / `478.11 MiB`, cache occupancy stays `16` entries (`58,735` / `57,470`
  encoded bytes), and `GlyphAtlas` stays at `704` slots (`44` max/pane, `0` evictions,
  `0` fallback hits).

The Linux GPU single-pane budget is therefore set at `120 Hz` (`<= 9 ms` p95 swap
interval, `< 2 ms` p95 control RPC, `0` atlas evictions/fallback hits). Sustaining `60 Hz`
when all 16 Dashboard panes scroll continuously remains an open optimization gate
alongside idle-power telemetry and extended multi-hour soaks.

Sources: [`gui_performance.py`](../tests/gui_performance.py),
[`gui_driver.cpp`](../tests/gui_driver.cpp),
[`remaining-work.md`](remaining-work.md), [validation](validation.md).

## Full GUI and workspace layout persistence — 2026-11-19

**Status:** implemented and verified on Linux (headless, Qt offscreen, and XCB Xvfb across both live GUI reconnect and full daemon restart).

To remember the user's last layout across both GUI reconnects (Mode 3) and full daemon
restarts (Mode 1/2) without bloating the daemon control protocol or introducing a new QML
runtime dependency (`QtCore.Settings`), persistence is split along ownership boundaries:

- **Daemon layout (`<socket>.layout.json`, backward-compatible v1 extension):** persists
  optional root `selectedWindow`, per-window `selected` session ID, and per-window `ui`
  (`fontSize`, `theme`). Selection, font, and theme commands mark the layout dirty so
  `LayoutStore` persists them automatically; `MuxState::start()` restores font/theme
  before spawning panes (so restored PTYs immediately inherit the saved theme) and maps
  `selected` to the newly generated session/workspace IDs.
- **Local GUI layout (`<socket>.gui-layout.json` / `<token_dir>/shellstead.gui-layout.json`,
  v1):** managed in C++ by [`gui_layout_store.cpp`](../src/gui/gui_layout_store.cpp) via
  `QSaveFile` atomic writes (`0600` on POSIX), `1 MiB` read cap, and strict field
  clamping/sanitization. It stores window size/position/maximized/fullscreen state
  (omitting client-side positioning on Wayland), `sidebarVisible`,
  `sidebarPreferredWidth`, `lastMultiPanelSwarmMode`, and per-root swarm state (`mode`,
  custom resized `layout` weights/ratio, `leadId`/`leadName`, `hiddenIds`/`hiddenNames`).
  On startup [`Main.qml`](../src/gui/qml/Main.qml) restores window/sidebar geometry
  immediately and hydrates swarm state once the workspace tree arrives — matching by
  exact session UUID on live reconnect and remapping by `(workspaceName, rootName)` /
  `(workspaceIndex, rootIndex)` and companion names after daemon restarts.

Sources: [`layout.cpp`](../src/layout.cpp), [`mux.cpp`](../src/mux.cpp),
[`gui_layout_store.hpp`](../src/gui/gui_layout_store.hpp),
[`gui_layout_store.cpp`](../src/gui/gui_layout_store.cpp),
[`bridge.hpp`](../src/gui/bridge.hpp), [`bridge.cpp`](../src/gui/bridge.cpp),
[`main.cpp`](../src/gui/main.cpp), [`Main.qml`](../src/gui/qml/Main.qml),
[validation](validation.md).

## Daemon-side semantic wheel routing — 2026-12-16

**Status:** implemented; Linux conformance, lifecycle, integration and GUI tests
pass. Win11 ConPTY SGR passthrough remains an R02 acceptance gate.

Wheel gestures were viewport-only: TUIs that enabled mouse tracking or alternate
scroll received nothing. Routing the gesture in the GUI from cached frame state was
rejected because terminal modes can change between the frame and the gesture —
stale mouse bytes delivered to a plain shell are input corruption, not a no-op.
Shellstead instead routes at apply time in the daemon: `shellstead.wheel` reads
tracking, screen, alt-scroll and SGR-pixels state under the VT mutex and encodes
with the pinned Ghostty encoders, and the byte-identical legacy `shellstead.scroll`
path remains the fallback when the `semantic-wheel` capability is absent. Exited
panes keep viewport scrollback but reject PTY-write routes (`pane_unavailable`);
alt-scroll emits plain arrows regardless of modifiers, matching Ghostty;
fractional-DPR geometry is format-aware (integer cell-basis rescale for cell
formats, true device pixels for SGR-pixels); the GUI clears the local selection
only on an unmodified app-routed wheel. State-read and mouse-encode failures degrade directly
to viewport scroll — the daemon never emits arrow bytes while mouse tracking is
active — so no separate state-unavailable error code exists.

| Alternative | Benefit | Cost relative to the implementation |
|---|---|---|
| GUI-side routing from frame modes | No new command; full GUI-side rollback | Stale-mode races can inject escape bytes into plain shells; duplicates Ghostty encoders in the GUI |
| Upstream libghostty-vt routing helper | One routing policy for every embedder; tested in upstream CI | Fork/pin maintenance and upstream review latency; does not ship this cycle |

**Consequences:** `semantic-wheel` is advertised unconditionally, so the Windows
ConPTY SGR mouse round-trip and fractional-DPI mouse coordinates stay hard R02
acceptance gates. Pointer click/drag/motion reporting remains out of scope; only
the wheel is routed. Wheel rate and ordering ride the existing per-pane input
serialization; the Bridge coalesces same-cell, same-sign wheel commands within the
±256-row schema bound.

Sources: [`pty_input.cpp`](../src/pty_input.cpp), [`mux.cpp`](../src/mux.cpp),
[`terminal_item.cpp`](../src/gui/terminal_item.cpp),
[`bridge.cpp`](../src/gui/bridge.cpp),
[`commands.json`](../protocol/commands.json).
