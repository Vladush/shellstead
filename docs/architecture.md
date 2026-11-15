# Architecture and milestone boundaries

See the [32-diagram architecture atlas](architecture/README.md) for all four C4
levels, supporting deployment/dynamic views, class diagrams, threads and flows.
The [decision records](decisions.md) explain the implemented trade-offs, and
[remaining work](remaining-work.md) defines the outstanding release gates.

## Ownership

`shellstead-muxd` owns the model, PTYs, Ghostty terminals, event ring and control listeners.
`shellstead` owns Qt windows, QML controls, glyph atlases and GPU resources. `shellsteadctl`
is a stateless client. No GUI destructor can destroy a PTY. Each GUI has a renewable
viewer lease; losing every viewer preserves shells but cancels prompts requiring UI.
The daemon also accepts headless control without a GUI.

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

The GUI worker targets a capture interval of 8.333 ms (120 Hz). It posts immutable
updates to the GUI thread. `QQuickRhiItem::synchronize` transfers state to the render
thread; `render` updates only changed row ranges in dynamic vertex buffers. A 2048²
QPainter-generated glyph atlas is uploaded only when new glyphs are inserted. Qt
ShaderTools builds portable shader packages. Presentation follows the monitor/Qt
render loop, **not a guaranteed 120 FPS**. No latency or frame-budget benchmark is
claimed. Polling JSON/tree snapshots is deliberately simple and will need profiling
before high-volume workloads or dozens of large panes.

Keyboard events are encoded inside the daemon using Ghostty's current application
cursor/keypad/Kitty state. Clipboard paste uses Ghostty's bracketed-paste encoder.
Qt provides font fallback, DPI metrics and committed IME text. The current surface
has basic selection/copy and wheel scrolling; full IME preedit decoration, mouse
reporting, hyperlinks, accessibility text exposure, color emoji, and all VT text
style variants remain incomplete. Kitty graphics is disabled. These are explicit
release gaps, not substitutes for the implemented QRhi terminal surface.

## Interactive commands — Milestone 3

Opening a picker, prompt or overlay creates a promise-backed job. The CLI opens it,
then holds one `shellstead.wait` connection until the job resolves. The control worker
polls both the future and client socket; EOF, trailing input or server shutdown
cancels the job. UI answers are marshaled through normal control commands and must
carry a valid viewer lease for that window. A completed job retains its result for
later inspection; retention is bounded to 64 jobs.

There are eight workers, 64 queued connections, four outstanding interactive jobs,
128 sessions, eight windows, and 32 workspaces per window. Requests are capped at
1 MiB and responses at 64 MiB. Initial frames have a five-second read deadline;
blocking waits have no completion deadline. Ordinary request/response handling
continues while dialogs wait. The open-to-wait handoff is two RPCs: disconnect
cancellation is attached after the wait request arrives. An intentionally nonblocking
job is controlled through explicit result/cancel calls instead.

Internal `shellstead.*` commands are versioned by the viewer attach result's
`protocol: 1`. Unless overridden with `--no-webengine`, `--webengine off|auto|PATH`, or
`SHELLSTEAD_WEBENGINE_PLUGIN`, `shellstead` loads the optional `shellstead-webengine` startup
plugin when present before `QApplication` initialization, queries the live Qt WebEngine
and Chromium versions (displaying status, versions, and any allowed same-minor Qt patch
mismatch in **About Shellstead**), and advertises `webengine: true` in `shellstead.attach`,
which enables the `html-overlay` capability (`html` and `url` overlays) in `shellstead-muxd`
without linking Chromium or Qt WebEngine into the base `shellstead` binary. They include attach/detach, snapshot, raw input, key, paste, resize,
scroll, answer, wait/cancel, overlay result and shutdown. Snapshot requests contain up to
32 `{id,since}` entries and return model metadata, active dialogs and changed frames.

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
arbitrary process memory or survive daemon death. Layout files contain a versioned
window/workspace/session tree, working directories, companion parent relationships,
split geometry and explicit startup commands. Writes use a private temporary file
and atomic replacement. Mode 1 recreates fresh shells; Mode 2 deliberately reexecutes
saved startup commands. GUI reconnect is Mode 3 and preserves the original IDs/PIDs.

## Remaining release work

Run native Windows/MSVC and macOS builds and stress ConPTY during continuous output,
resize, GUI crashes and shutdown. Exercise native hotkeys, IME, High-DPI monitors,
real agent versions and accessibility on each OS. Add Wayland global-shortcut portal
support. Measure rendering/IPC under sustained output; consider binary/shared-memory
frames if profiling justifies it. Provide platform deployment bundles, installers,
and a full protocol conformance suite.
