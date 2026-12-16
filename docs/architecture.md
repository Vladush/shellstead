# Architecture and milestone boundaries

See the [32-diagram architecture atlas](architecture/README.md) for all four C4
levels, supporting deployment/dynamic views, class diagrams, threads and flows.
The [decision records](decisions.md) explain the implemented trade-offs, and
[remaining work](remaining-work.md) defines the outstanding release gates.
This overview was reconciled with the 0.5.0 source on **2026-11-16**; dated test
results live in the [validation record](validation.md).

## Ownership

`shellstead-muxd` owns the model, PTYs, Ghostty terminals, event ring and control listeners.
`shellstead` owns Qt windows, QML controls, glyph atlases and GPU resources. `shellsteadctl`
is a stateless client. No GUI destructor can destroy a PTY. Each GUI has a renewable
viewer lease; losing every viewer preserves shells but cancels prompts requiring UI.
The daemon also accepts headless control without a GUI.

One model mutex protects targeting, validation, tree/job state and metadata copies.
Runtime process creation, live-pane VT/platform operations, file reads/probes,
layout writes and final process cleanup execute outside it on bounded workers.
Requests retain pane owners or reserve destinations; completion revalidates IDs and
generations before publishing state. Close replies wait for the exact detached
owners' retirement, including outstanding operation leases.

A window holds workspaces; each workspace holds root sessions and one level of
companions. A session retains primary, optional split and optional scratch PTYs.
Hiding split/scratch does not destroy it; closing a split does. Quick Terminal has
one daemon-wide PTY. Overlay processes have separate PTYs and never replace the
underlying pane, so exit restores the previous process state and viewport.

## Rendering and input — Milestone 2

`PtySession::frame(since)` calls the pinned Ghostty render API under the VT mutex,
records dirty rows and a monotonically increasing revision, and preserves a copy
of the latest cell rows. Every viewer tracks its own revision; one view cannot
consume another view's damage. Resize forces a complete grid update. Cells carry
UTF-8 graphemes, resolved RGB colors, basic style flags and wide-cell markers.

The GUI worker targets a capture interval of 8.333 ms (120 Hz), with at most one
queued delivery to the GUI thread. It negotiates `snapshot-metadata-cursor` and
`snapshot-frame-runs`: unchanged metadata can be omitted using `sinceRevision`,
and compact run-length rows reduce frame payloads. Older peers retain full metadata
and cell frames. Attach epochs and subscription generations reject stale responses;
cursors advance only after GUI application. The GUI frame cache retains at most
32 referenced pane frames within a 16 MiB encoded-size budget. That budget excludes
transient JSON/QVariant data, TerminalItem copies and GPU resources.

`QQuickRhiItem::synchronize` transfers state to the render thread; `render` updates
changed row ranges in dynamic vertex buffers. The 2048×2048 QPainter-generated
glyph atlas uses LRU slot eviction and partial tile uploads (a full upload for large
dirty batches). Glyphs visible in the current frame are protected; a frame exceeding
the single atlas's capacity uses fallback glyphs, without unbounded atlas growth.
Qt ShaderTools builds portable shader packages. Presentation follows the monitor/Qt
render loop, **not a guaranteed 120 FPS**. Recorded Release measurements on one
120 Hz KDE Wayland/XWayland system reached `117.3/119.0 swaps/s` for a single pane
and `37.0/38.0 swaps/s` for 16 simultaneously scrolling Dashboard panes. Those
[measurements](validation.md#wayland-globalshortcuts-portal-single-owner-lock-and-120-hz-gpu-measurements--2026-11-13)
do not establish a general performance guarantee or a 16-pane 60 Hz result.

Keyboard events are encoded inside the daemon using Ghostty's current application
cursor/keypad/Kitty state. Clipboard paste uses Ghostty's bracketed-paste encoder.
Wheel gestures route the same way: `shellstead.wheel` reads tracking, screen,
alt-scroll and SGR-pixels state under the VT mutex at apply time, then encodes mouse
reports or DECCKM-correct alternate-scroll arrows with the pinned Ghostty encoders,
or scrolls the viewport. State-read and mouse-encode failures degrade to viewport
scroll, and the byte-identical legacy `shellstead.scroll` path remains the fallback
when the `semantic-wheel` capability is absent. An unmodified app-routed wheel
clears the local selection.
Qt provides font fallback, DPI metrics and committed IME text. The current surface
has basic selection/copy; IME preedit decoration, pointer click/drag/motion
reporting, hyperlinks, accessibility text exposure, color emoji, and all VT text
style variants remain incomplete. Kitty graphics is disabled. These are explicit
release gaps, not substitutes for the implemented QRhi terminal surface.

## Interactive commands — Milestone 3

Opening a picker, prompt or overlay creates a promise-backed job. CLI `pick` and
`ask` set `block: true` on the opening RPC by default; process overlays block when
requested. That same connection carries the final result. A control worker gives
deferred operations up to 1 ms to complete, then transfers the socket, future and
cancellation callback to a bounded completion monitor and resumes ordinary work.
EOF, trailing input or server shutdown cancels the associated wait/job. UI answers
arrive through normal control commands and must carry a valid viewer lease for
that window. Completed job retention is bounded to 64 results.

There are eight ordinary control workers, 64 queued connections and, by default,
64 deferred replies, independent of the limit of four outstanding interactive jobs.
The model permits 128 sessions, eight windows, and 32 workspaces per window. Requests are capped at
1 MiB and responses at 64 MiB. Initial frames have a five-second read deadline;
blocking waits have no completion deadline. Ordinary request/response handling
continues while dialogs wait. An intentionally nonblocking job is controlled through
explicit result/cancel calls; `shellstead.wait` remains available for a separately
opened job. Client RPC cancellation currently applies to reply reads, not connection
setup or request writes; a stalled connect can delay GUI worker shutdown. This is
an [open correctness issue](remaining-work.md#confirmed-open-defects--2026-11-16).

Internal `shellstead.*` commands are versioned by the viewer attach result's
`protocol: 1`. Unless overridden with `--no-webengine`, `--webengine off|auto|PATH`, or
`SHELLSTEAD_WEBENGINE_PLUGIN`, `shellstead` loads the optional `shellstead-webengine` startup
plugin when present before `QApplication` initialization, queries the live Qt WebEngine
and Chromium versions (displaying status, versions, and any allowed same-minor Qt patch
mismatch in **About Shellstead**), and advertises `webengine: true` in `shellstead.attach`,
which enables the `html-overlay` capability (`html` and `url` overlays) in `shellstead-muxd`
without linking Chromium or Qt WebEngine into the base `shellstead` binary.
Internal commands include attach/detach, snapshot, raw input, key, paste, resize,
scroll, wheel, answer, wait/cancel, overlay result and shutdown. Snapshot requests contain up to
32 `{id,since}` entries and return changed frames plus model/dialog metadata when
required by the negotiated metadata cursor.

Quick Terminal's global shortcut has Win32, Carbon, optional standalone X11 and
Wayland `GlobalShortcuts` portal implementations. Wayland sessions use the portal
even with the XWayland Qt backend. A `QLockFile` elects one GUI owner, with peers
retrying ownership after it exits. Portal lifecycle and ownership takeover have
fixture coverage; interactive compositor permission and native platform checks
remain release gates.

## Hooks and persistence — Milestone 4

The hook installer and five agent integrations (Antigravity, Claude Code, Codex CLI,
Pi, and OpenCode) report the four basic status values via the real CLI. Hook processes
time out, swallow transport errors and do not retain agent prompt/tool contents; in
`--antigravity` mode `emit.py` also satisfies Antigravity's stdout JSON hook contract
and auto-allows `shellstead` MCP tool calls. `session.status` immediately resolves
matching session-level or pane-level (`pane` / `paneID`) `session.wait` waiters, and
MCP `send_and_read` resets the target pane to `idle` before typing when waiting on a
target status so split-pane agent coordination does not depend on text-settle polling.
Lifecycle mapping remains advisory: different agent versions, child agents and
permission automation may produce different event order.

Live persistence retains PTY and Ghostty owners in the daemon. It does not serialize
arbitrary process memory or survive daemon death. Daemon layout files (`<socket>.layout.json`,
version 1) store the window/workspace/session tree, `selectedWindow`, per-window
`selected` session ID and `ui` (`fontSize`, `theme`), working directories, companion
parent relationships, split existence/visibility/axis/ratio, scratch existence, explicit
startup commands, and workspace/session flags, tint, context and info. A companion local
GUI layout store (`<socket>.gui-layout.json`, version 1, written atomically with
`QSaveFile`) remembers window size/position/maximized/fullscreen state, sidebar visibility
and width, last multi-panel swarm mode, and per-root swarm layout state (mode, custom
resized panel weights, promoted lead panel, and hidden panels), matching by exact session
ID on live GUI reconnect and remapping by workspace/session name and position across
daemon restarts. Neither file stores live statuses, Quick, overlays, scrollback, or
process memory. Daemon writes use a private temporary file
and atomic replacement. Mode 1 recreates fresh shells; Mode 2 deliberately reexecutes
saved startup commands. Both disk modes create new IDs/PIDs; stored session IDs
reconnect companion relationships and active selection. GUI reconnect is Mode 3 and preserves
the original daemon-owned IDs/PIDs. The saved restore mode is used unless an
explicit daemon option overrides it. Runtime and restore string validation still
differ: an accepted NUL-containing name can make a saved layout unreadable on the
next startup; see the [open defects](remaining-work.md#confirmed-open-defects--2026-11-16).

## Remaining release work

Run native Windows/MSVC and macOS builds and stress ConPTY during continuous output,
resize, GUI crashes and shutdown. Exercise native hotkeys, IME, High-DPI monitors,
real agent versions and accessibility on each OS, including live Wayland portal
permission prompts. Fix the confirmed PTY backpressure, persistence validation,
RPC cancellation and GUI navigation/layout defects. Extend the measured rendering
baseline to 16-pane 60 Hz, idle power and long soaks. Maintain the implemented
protocol conformance suite; validate Linux package install/upgrade/removal and
provide Windows/macOS deployment bundles. See [remaining work](remaining-work.md)
for priorities and acceptance conditions.
