# What remains

Reviewed **2026-11-16** against 0.5.0 source at `a06ad8c`. The control implementation
now has a generated 93-command registry, strict validation, grouped C++ MCP tools,
agent provisioning and native overlay/UI controls. The release gates below remain
separate from those implemented features; native Windows/macOS and real agent runs
still need evidence.

The daemon isolates process creation and retirement, live-pane operations, file reads,
configuration/image probes, and layout persistence outside the model mutex under
bounded queues, generation/ownership validation, and explicit dirty tracking. The Qt
GUI supports negotiated snapshot metadata cursors (`sinceRevision`), compact run-length
encoded frame rows (`frameFormat: "runs"`), attach/subscription generations, LRU
`GlyphAtlas` slot eviction with partial tile uploads, and a bounded 32-entry / 16 MiB
encoded frame cache.

**Recorded Linux validation:** headless CTest (`30/30`), GUI CTest (`33/33`
on normal, Release, and ASan+UBSan/LSan builds including `portal-shortcut`; TSan passes
`32/32` excluding `portal-shortcut`, which reports a race in uninstrumented external
Qt/D-Bus code), `clang-tidy` Core Guidelines checks, Xvfb smoke runs,
Release (`-O3 -DNDEBUG` / Ghostty `ReleaseFast`) stage/snapshot benchmarks, physical
KDE Wayland and XWayland (`120.00 Hz`) smoke/cadence checks (`117.3/119.0 swaps/s`
single-pane; `37.0/38.0 swaps/s` across 16 simultaneously scrolling Dashboard panes),
and 1,000-round sequential Release TCP/AF_UNIX stress soaks (`7`/`8` FDs, `32` threads,
`2` children, 0 leaked descriptors/threads/children) have passed on Linux. Rendered GUI
execution under TSan fails (`exit 66`) inside uninstrumented system `libQt6Core.so.6`,
and `launcher_smoke.py` under Wayland ASan with `detect_leaks=1` fails on a 192-byte
leak in external `libwayland-client`/`libQt6WaylandClient` (`detect_leaks=0` passes). See
the [validation record](validation.md) and [native test guide](native-validation.md). Native
Windows/macOS execution, standalone non-XWayland X11, and extended multi-hour soaks
remain open release gates alongside the broader product gates below.

The **2026-11-16 review** reran Release CTest (`33/33`), the configured `clang-tidy`
checks across all 29 Linux production translation units, and the real Qt GUI
exercise/reconnect smoke under Xvfb/software OpenGL with WebEngine disabled.
Sanitizer, hardware GPU and packaging results above are earlier dated evidence,
not reruns of those checks. Passing the suites did not catch the five
[confirmed open defects](#confirmed-open-defects--2026-11-16) below.

## Milestone assessment

| Milestone | Implemented | Still required |
|---|---|---|
| 1 — engine and IPC | Real Ghostty VT; forkpty/ConPTY implementations; CLI; AF_UNIX and authenticated loopback TCP; event cursors; real-shell integration | Native Windows/macOS execution and a longer sustained PTY soak; Linux AF_UNIX/TCP and bounded stress already passed |
| 2 — terminal and sidebar | Qt Quick/QRhi glyph atlas; damaged-row updates; workspace/session/companion sidebar; four status states; view-only dashboard | IME preedit, terminal mouse protocols, accessibility, hyperlinks, richer glyph/style support, 16-pane `60 Hz` cadence and extended soaks |
| 3 — surfaces and interaction | One split per session, retained scratch/Quick, separate process overlays, single-connection promise-backed pick/ask, disconnect cancellation, native content and optional startup-plugin WebEngine overlays, Wayland `GlobalShortcuts` portal + `QLockFile` owner, native hotkey code | Compositor-interactive Wayland portal permission check, native Win32/macOS/X11 hotkey/focus/HiDPI validation, advanced overlay/dialog semantics, launch/wait edge cases |
| 4 — hooks and persistence | Five agent integrations and installer; daemon-owned PTYs/VT; live GUI reconnect; fresh-shell and startup-command layout restore; staged rollback and recoverable serialized saves | Real agent-version tests, installer recovery/uninstall, daemon lifecycle policy, layout validation/migration and power-loss durability; no live restore after daemon death |

"Implemented" describes code and covered paths, not proof that every platform or
edge case works. [The validation record](validation.md) separates those claims.

## Release gates

Priorities reflect the stated goal: a dependable terminal on Windows 11, Linux and
macOS with complete protocol conformance. P0 gates that goal; P1 covers product and
operational readiness. These are engineering priorities, not invented completion
percentages or time estimates.

| ID | Priority | Work and concrete acceptance condition | Main source / current evidence |
|---|---|---|---|
| R01 | P0 | IMPLEMENTED: generated command registry, argument/result schemas, CLI help, MCP schemas, error handling and lifecycle/event conformance tests. Maintain this gate when changing the protocol. | [CLI](../src/shellsteadctl_main.cpp); [extended CLI](../src/cli_extended.cpp); 93 command lifecycle/capability paths and argument validation; official SDK exercises both MCP revisions |
| R02 | P0 | Build and execute on native Windows 11 with MSVC and the matching Qt SDK. Test continuous ConPTY output during resize/close, Unicode argv/environment, descendant cleanup, AF_UNIX ownership/ACLs, Direct3D and global shortcut focus. Repeatable logs and no deadlocks or orphan processes are required. | [Windows PTY](../src/pty_windows.cpp); cross-compilation/linking passed, native runtime not run |
| R03 | P0 | Build and execute on macOS with a matching Qt SDK. Exercise forkpty, Metal, Carbon shortcut registration/collision, keyboard modifiers, IME and multi-monitor scale changes. Record actual architecture/OS/toolchain and test results. | [POSIX PTY](../src/pty_posix.cpp); [hotkeys](../src/gui/hotkey.cpp); native macOS not run |
| R04 | P0 | Execute Linux AF_UNIX tests and real-desktop input/render checks on Debian/Ubuntu; retain reproducible source builds as an equally supported delivery path. Verify standalone X11 and Wayland behavior separately. | Native AF_UNIX plus authenticated TCP suites passed; Release hardware KDE Wayland and XWayland (`120 Hz` AMD Radeon `radeonsi`) smoke/cadence passed; standalone non-XWayland X11 session validation remains |
| R05 | P0 | Close the documented terminal-interaction gaps: IME preedit, mouse tracking/reporting, accessibility text, hyperlinks and necessary VT styles/Unicode behavior. Define terminal-app fixtures and demonstrate usable editors/TUIs on each OS. | [Terminal item](../src/gui/terminal_item.cpp); [renderer](../src/gui/terminal_renderer.cpp); basic committed IME, keyboard and selection exist |
| R06 | P1 | Validate each supported Claude Code/Codex/Pi/OpenCode version with real runs, permissions, cancellation, nested agents and session ownership. Record supported version ranges and ensure unrelated sessions never change status. | [Hooks](hooks.md); fixture and real emitter→CLI→daemon checks passed; actual agents not run |
| R07 | P1 | Measure idle, heavy-output and many-pane workloads on real GPUs at 60/120 Hz. Record input-to-presentation latency, frame time, CPU/GPU usage, memory and ordinary control latency while jobs wait. Set performance budgets from those measurements. | Single-pane KDE Wayland/XWayland Release meets a `120 Hz` budget (`117.3/119.0 swaps/s`, `8.39/8.38 ms` median interval, `< 15 ms` Enter-to-swap, `~204–206 MiB` RSS, `0` atlas evictions/fallbacks); 16 simultaneously scrolling Dashboard panes sustain `37.0/38.0 swaps/s` (`~1.16 ms` median control RPC, `~474–478 MiB` RSS). Idle power/GPU utilization, 16-pane `60 Hz` batching and extended soaks remain open |
| R08 | P1 | Validate the implemented Wayland portal against live compositor permission dialogs, and verify focus restoration/collision behavior for Win32/Carbon/standalone X11. Exercise single-owner takeover on those desktops. | [`PortalShortcut`](../src/gui/portal_shortcut.cpp) + [`GlobalHotkey`](../src/gui/hotkey.cpp) (`QLockFile` single-owner arbitration + cross-process takeover tested in [`portal_shortcut_test.cpp`](../tests/portal_shortcut_test.cpp)); live KDE/GNOME compositor permission dialog and native Win32/Carbon/standalone X11 validation remain open |
| R09 | P1 | Exercise failure/lifecycle recovery: daemon crash, stale readiness/token, concurrent launch, malformed/truncated layout, lost viewer, child exit and shutdown under blocked I/O. Add layout schema migration and define startup/service behavior. Acceptance must distinguish daemon survival from fresh-shell recovery. | [Mux](../src/mux.cpp); [launcher](../src/gui/main.cpp); modes 1–3 tested on the covered Linux path |
| R10 | P1 | Define terminal settings/font/color behavior and complete GUI usability: selection gestures, clipboard behavior, clear error recovery, window focus and complete human-readable CLI output/help. | Basic UI works; one split and one companion level are intentional current limits |
| R11 | P1 | Produce deployable Windows, macOS and Linux packages with Qt/plugin deployment, dependency notices, reproducible build instructions and upgrade/uninstall tests. Add signing/notarization where appropriate. | Split Linux amd64 `.deb` packages (`shellstead` Chromium-free base + optional `shellstead-webengine` add-on, `0.5.0-10`) include desktop/icon/AppStream metadata, distro/private Qt wiring and notices; extracted-package base and WebEngine smoke checks passed. Actual `apt`/Discover install, upgrade and remove plus Windows/macOS bundles remain open. See [installation](installation-linux.md) |
| R12 | P1 | Extend bounded churn/concurrency coverage to multi-hour workloads with sanitizers and resource tracking; check threads, processes, descriptors/handles, memory, job retention, slow clients and frame-size limits. | Recorded ASan+UBSan/LSan CTest `33/33`; TSan `32/32` excluding the external Qt/D-Bus race in `portal-shortcut`. Live Wayland `gui_smoke.py` passed ASan+UBSan/LSan; 1,000-round sequential Release TCP/AF_UNIX soaks recovered all tracked FDs/threads/children. Rendered GUI TSan and launcher leak checks retain the external-library limitations described above; native and extended soaks remain open |

## Protocol work in more detail

The wire model uses {cmd,target?,args?} and response shape {ok,result?,error?}.

- Keep the request shape {cmd,target?,args?} and response shape {ok,result?,error?}.
  Event cursors pair a run UUID with the last scanned sequence.
- Maintain the generated 93-command catalog, strict argument validation and
  lifecycle/capability fixtures. Align accepted persisted strings with layout
  validation and add save/restore round-trip coverage.
- HTML/HUD overlays and single-connection blocking prompts are implemented. Continue native platform and failure-recovery validation.
- Preserve schema-driven window routing and existing target/status/lifecycle
  coverage when adding surfaces or options; extend failure-path tests for the
  confirmed defects below.
- Treat WSL/container reachability as a tested deployment matrix. Loopback TCP plus
  a token establishes reachability across local environments.

## Confirmed open defects — 2026-11-16

These were reproduced during the source review at `a06ad8c` using temporary
Linux daemon/PTY and Qt GUI probes. They remain unfixed; the documentation update
does not change runtime behavior. P1/P2 here are defect priorities, separate from
the release-gate priorities above.

| ID | Priority | Observed behavior and source | Acceptance condition |
|---|---|---|---|
| D01 | P1 | A 256 KiB write to a raw-mode child that pauses reading for seven seconds hits the five-second backend deadline. [`PtySession`](../src/pty_session.cpp) treats the false return from [`Pty::write`](../src/pty_posix.cpp) as permanent failure, disabling input and resize even after the live child resumes. The Windows backend has the same timeout-to-false path, not runtime-tested here. | Preserve partial-write progress and distinguish cancellation/transient backpressure from permanent failure. Input must recover after a pause longer than five seconds, while shutdown remains cancellable. |
| D02 | P1 | `session.rename` accepts `valid\u0000name` and saves it, but the next daemon start rejects the entire layout. Runtime [`plain_name`](../src/mux.cpp) and the [protocol schema](../include/shellstead/protocol_schema.hpp) permit NUL; [`validate_layout`](../src/layout.cpp) rejects it. | Share validation for persisted names and other strings. Accepted values must survive save/restore; rejected mutations must leave state unchanged. Raw terminal byte input needs separate semantics. |
| D03 | P2 | [`rpc`](../src/ipc_server.cpp) calls blocking `connect()` before enabling nonblocking mode; only reply reads observe the stop token. A full AF_UNIX accept backlog kept a CLI request blocked beyond 6.5 seconds despite the normal five-second reply timeout. [`Bridge`](../src/gui/bridge.cpp) joins that worker on destruction. | Bound and cancel connection setup and request writes, including a full-backlog regression. Preserve intentionally unbounded interactive response waits. |
| D04 | P2 | In the [picker](../src/gui/qml/Main.qml), Up/Down changes `selectedIndex` without scrolling its delegate into view. With 40 choices and 20 Down presses, Enter can submit an off-screen option. | Keep keyboard selection visible after navigation/filter changes; verify long lists and use a view that avoids constructing all 1,000 supported choices at once. |
| D05 | P2 | The [main toolbar](../src/gui/qml/Main.qml) overflows at the supported 760×460 minimum window size: Quit's right edge reaches x=789. | Provide responsive layout/overflow actions and keyboard access at minimum size, with long labels and larger desktop fonts. |

## Further source and UX work

| Concern | Why it matters | Next verification or correction |
|---|---|---|
| Model lookup/validation and metadata copies still share one mutex | Runtime spawn/stop, VT operations and filesystem work already run outside it; large metadata work can still contend | Profile the remaining critical section and preserve owner/generation checks when splitting the large dispatch function into domain handlers |
| GUI uses JSON RPCs with negotiated metadata cursors and compact frame runs | Repeated metadata and cell payloads are reduced, but 16-pane scrolling remains below 60 Hz on the measured desktop | Profile batching/copying before choosing retained connections, binary frames or shared memory; preserve compatibility with older peers |
| Glyph atlas uses bounded LRU slot eviction and partial tile uploads | One frame exceeding the `2048×2048` atlas's distinct-glyph capacity uses fallback glyphs; memory stays bounded | Verify real Unicode-heavy workloads before adding a bounded multi-page atlas |
| Bridge retires stale frames and caps its cache at 32 entries / 16 MiB encoded size | The cap excludes transient JSON/QVariant, terminal copies and GPU memory; churn fixtures do not prove a multi-hour memory plateau | Extend memory/reattachment soaks while retaining generation invalidation and full-frame cache-miss recovery |
| Blocking ownership is socket-bound | The CLI now sends open with block=true; explicit nonblocking jobs retain result/cancel ownership | Keep disconnect, cancellation and GUI-loss coverage in conformance tests |
| GUI startup reads readiness/token state and binds to a logical window | Corrupt/stale state and restarted daemon IDs need predictable recovery | Cover malformed readiness, token rotation, daemon restart during a GUI session and simultaneous launch |
| Global shortcut ownership is implemented across GUI processes | [`GlobalHotkey`](../src/gui/hotkey.cpp) uses a `QLockFile`; Quick routes to the owner, and a peer takes over on owner exit | Native validation of Win32/Carbon/standalone X11 focus/collision behavior and live desktop Wayland portal prompts |
| Disk layout restore preserves documented model and GUI layout fields | Live status, Quick, overlays, scrollback and process memory remain intentionally non-persistent; D02 exposes validation drift on NUL names | Fix persisted-string validation, define migration, and keep the [persisted-state boundary](architecture.md#hooks-and-persistence--milestone-4) explicit |
| Installer writes files atomically one by one | A multi-file failure is not a transaction and there is no automatic uninstall | Add rollback/removal that preserves unrelated user configuration and test interrupted upgrades |
| Session/workspace close immediately terminates owned processes | A root session also owns companions; reopening a recent layout cannot undo process termination | Explain affected scope and distinguish process termination from GUI detach before destructive group actions |
| Errors and connection state are easy to miss | The footer elides errors and a later success clears them; connection status is in the hideable sidebar | Retain actionable errors, allow copying details, and keep connection/recovery status visible |
| Keyboard access, accessibility and small dashboard previews need refinement | Some controls lack a keyboard focus route, terminal text exposure is incomplete, and scaled previews can be unreadable | Audit focus/names/roles and IME preedit; offer readable activity summaries or quick enlargement without resizing the underlying PTYs |

No process can be live-restored after reboot by this daemon design. A future
"restart recovery" feature should promise fresh shells/commands or an explicit
checkpoint mechanism, not imply that disk layout JSON contains process memory.

## Recommended execution order

1. Fix D01–D03 and add targeted regression coverage, then fix D04–D05. Maintain
   the protocol inventory and native build/runtime matrix (R01–R04).
2. Complete terminal interaction and lifecycle correctness (R05, R08–R09), preserving the
   existing ownership and independent-reader invariants.
3. Validate real agents and measure workloads (R06–R07); use measurements to choose
   concurrency/transport changes.
4. Finish usability, packages, upgrade behavior and sustained resource checks
   (R10–R12), then update the release claim from measured evidence.

## Existing documentation and repository tooling

- Local Git repository containing source, tests, hooks, shaders and CI.
- All four C4 levels and supporting landscape/dynamic/deployment views.
- 32 Mermaid diagram sources with rendered SVGs and an offline HTML atlas.
- Explicit class ownership, thread/lock boundaries, event cursors, job cancellation,
  surface selection, restore semantics, input/render paths and deployment limits.
- Dated decision/validation records, this maintained release-gap assessment, and
  portable repository export/import tooling.
