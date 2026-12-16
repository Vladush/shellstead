# Runtime flows and lifecycles

[Atlas index](README.md) · [Offline rendered atlas](atlas.html)

Generated from the reviewed diagram sources and catalog. Solid relationships describe current code;
dashed relationships are qualified reference, conditional or planned links, as labelled.

## 14. Startup and restore selection

**C4 dynamic / startup flow**

The GUI first probes an endpoint. A missing local daemon can be launched; an existing daemon is reused without recreating its sessions.

[Editable Mermaid](diagrams/14-startup-and-restore.mmd) · [Rendered SVG](rendered/14-startup-and-restore.svg)

```mermaid
flowchart TD
    launch["Start shellstead"]
    resolve["Resolve endpoint and optional token / readiness file"]
    probe{"tree request succeeds?"}
    allowed{"Local path and launch allowed?"}
    spawn["Start sibling shellstead-muxd detached"]
    restore{"Saved layout exists?"}
    mode{"Restore mode: explicit override, saved mode, then layout default"}
    validate["Read bounded file and validate entire layout"]
    commit["Publish complete staged tree; enqueue initial save"]
    failed["Fail startup; release staged PTYs; preserve source layout"]
    fresh["Create default workspace and shell"]
    layout["Mode 1: reconstruct tree with fresh shells"]
    commands["Mode 2: reconstruct tree and rerun startup commands"]
    attach["Attach viewer, fetch current model and VT frames"]
    retry["Bridge reports error and retries attach"]
    live["Mode 3: existing daemon retains original PTYs and IDs"]
    launch --> resolve --> probe
    probe -->|"Yes"| live --> attach
    probe -->|"No"| allowed
    allowed -->|"Yes"| spawn --> restore
    allowed -->|"No"| retry
    restore -->|"No"| fresh --> commit
    restore -->|"Yes"| validate --> mode
    validate -->|"Invalid"| failed
    mode -->|"layout"| layout --> commit
    mode -->|"commands"| commands --> commit
    layout -->|"Spawn failure"| failed
    commands -->|"Spawn failure"| failed
    fresh -->|"Spawn failure"| failed
    commit --> attach
```

- The GUI launcher passes the saved layout path without overriding its restoreMode. The default is layout when no mode is saved; a stored commands mode replays startup commands. An explicit daemon --restore-mode overrides the stored mode.
- Mode 1 and Mode 2 create new session IDs/PIDs. Mode 3 preserves them only because the original daemon, PTYs and VT state still exist.
- After the launch polling window, Bridge reports connection failures and retries. A remote TCP endpoint or --no-start never causes an automatic local daemon launch.
- The complete v1 document is validated before spawn. Candidate PTYs are released on later failure; publication and initial autosave begin only after all spawns succeed. An initial write failure leaves the live daemon running with persistence diagnostics and retry.

**Source:** [src/gui/main.cpp](../../src/gui/main.cpp), [src/muxd_main.cpp](../../src/muxd_main.cpp), [src/mux.cpp](../../src/mux.cpp), [src/layout.cpp](../../src/layout.cpp), [tests/mux_restore_test.cpp](../../tests/mux_restore_test.cpp)

## 15. Keyboard and output round trip

**C4 dynamic / sequence**

Keyboard and paste encoding happens next to Ghostty VT state in the daemon, so application-mode decisions use the current terminal modes.

[Editable Mermaid](diagrams/15-keyboard-roundtrip.mmd) · [Rendered SVG](rendered/15-keyboard-roundtrip.svg)

```mermaid
sequenceDiagram
    participant UI as TerminalItem
    participant B as Bridge worker
    participant M as MuxState
    participant O as PaneOperations worker
    participant P as PtySession
    participant S as Shell
    UI->>B: Enqueue key / paste / raw input
    B->>M: NDJSON command with pane ID
    M->>O: Admit copied input and pane lease
    O->>P: key_input / paste_input / write_input outside model lock
    P->>P: Encode with current Ghostty modes
    P->>P: Enqueue bytes within 4 MiB budget
    O-->>B: Accepted or error response via ControlReply
    P->>S: Dedicated writer sends PTY bytes
    S-->>P: Output reader receives terminal bytes
    P->>P: Feed VT under mutex, increment revision
    B->>M: snapshot with pane revision
    M->>O: Copy metadata and admit ordered frame capture
    O->>P: frame(since)
    P-->>B: Changed rows and cursor via snapshot
    B-->>UI: Queued frameReceived update
```

- Each Bridge command and each snapshot are separate request/response connections. Queue admission is the control acknowledgment; it does not mean the child has consumed input.
- CLI session.type replaces LF with Return. GUI paste instead uses Ghostty's bracketed-paste encoder. Dashboard views send neither input nor resize commands.
- Mouse-wheel gestures ride the same pipeline: TerminalItem::wheelEvent sends shellstead.wheel when the daemon advertises semantic-wheel (falling back to shellstead.scroll otherwise), and the Bridge coalesces same-signature wheel commands before dispatch. PtySession::wheel_input consults live Ghostty modes — mouse tracking, active screen, alternate scroll (1007), SGR-pixels (1016) — to encode mouse reports or arrow keys (rejecting app-routed wheel on exited panes with pane_unavailable), and scrolls the viewport when no app route applies (Shift override, primary viewport including exited panes, or a mouse mode/format that declines wheel reporting such as X10).

**Source:** [src/gui/terminal_item.cpp](../../src/gui/terminal_item.cpp), [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/pty_input.cpp](../../src/pty_input.cpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/mux.cpp](../../src/mux.cpp), [src/pane_operations.cpp](../../src/pane_operations.cpp)

## 16. Damage capture and GPU rendering

**C4 dynamic / sequence**

Dirty rows are captured once into a revisioned cache, then each viewer receives the rows newer than its own cursor.

[Editable Mermaid](diagrams/16-damage-and-render.mmd) · [Rendered SVG](rendered/16-damage-and-render.svg)

```mermaid
sequenceDiagram
    participant P as PtySession
    participant V as Ghostty VT
    participant B as Bridge worker
    participant M as MuxState
    participant O as PaneOperations worker
    participant I as TerminalItem / GUI thread
    participant R as TerminalRenderer / render thread
    P->>V: Feed output under VT mutex
    B->>M: Snapshot with negotiated metadata and independent frame cursors
    M->>O: Full or unchanged metadata at admission revision, retained pane lease
    O->>P: frame(since) outside model lock
    P->>V: Update render state, inspect damaged rows
    V-->>P: Cells, styles, colors and cursor
    P->>P: Cache rows with revisions
    P-->>B: Full grid or per-viewer delta
    B-->>I: One pending immutable delivery, epoch and subscription tickets
    I->>I: Reject obsolete tickets, merge bounded cache, advance applied cursors
    I-->>B: Delivery consumed, capture may resume
    R->>I: synchronize while Qt protects GUI state
    I-->>R: Frame, DPI, selection and dimensions
    R->>R: Rasterize missing glyphs into atlas
    R->>R: Upload atlas if dirty and changed vertex rows
    R->>R: Submit QRhi draw commands and cursor
```

- Capturing Ghostty damage does not consume another viewer's update: row revisions and cached cell rows are retained.
- A new viewer or resize receives a complete grid. The bounded 2048x2048 glyph atlas uses LRU slot eviction and partial dirty-tile uploads, falling back to a full upload for large dirty batches. A frame exceeding visible-glyph capacity uses fallback glyphs. Changed vertex rows upload independently.
- The capture loop targets 120 Hz. Recorded Release KDE Wayland/XWayland single-pane presentation reached 117.3/119.0 swaps/s on a 120 Hz display; 16 scrolling Dashboard panes reached 37.0/38.0 swaps/s. These are workload-specific observations, not a universal 120 FPS guarantee.
- Snapshot metadata and membership are copied at admission. Frame capture happens later with independent viewer cursors, outside the model lock; this is not a simultaneous snapshot of all PTY output.
- The snapshot-metadata-cursor capability enables sinceRevision. A known unchanged metadata revision omits metadata; frame revisions remain independent. snapshot-frame-runs enables compact frameFormat: runs rows. Legacy clients retain full metadata and cell frames.
- Bridge advances each frame cursor only after a matching epoch/subscription response is applied. One pending Qt delivery backpressures capture, so daemon row revisions coalesce output without losing rows.

**Source:** [src/pty_frame.cpp](../../src/pty_frame.cpp), [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/gui/terminal_item.cpp](../../src/gui/terminal_item.cpp), [src/gui/terminal_renderer.cpp](../../src/gui/terminal_renderer.cpp), [src/pane_operations.cpp](../../src/pane_operations.cpp)

## 17. Blocking prompt and cancellation

**C4 dynamic / sequence**

The open RPC with block=true returns a deferred response on the original connection while normal snapshots present the dialog.

[Editable Mermaid](diagrams/17-blocking-dialog.mmd) · [Rendered SVG](rendered/17-blocking-dialog.svg)

```mermaid
sequenceDiagram
    participant C as shellsteadctl
    participant S as ControlServer worker
    participant D as Deferred completion monitor
    participant M as MuxState / Job
    participant G as GUI / Bridge
    participant U as Developer
    C->>S: ask.open or pick.open, block=true
    S->>M: Validate viewer availability, create promise
    M-->>S: Deferred future and cancellation callback
    S->>D: Transfer socket and future, free ordinary worker
    Note over C,D: The original connection stays open until completion
    G->>M: Periodic snapshot
    M-->>G: Pending dialog arguments
    G-->>U: Display prompt or fuzzy picker
    alt Developer answers
        U->>G: Choose / enter text / Escape
        G->>M: shellstead.answer with viewer lease
        M->>M: Resolve once, retain result
        M-->>D: Future ready
        D-->>C: One response, original connection closes
    else Waiting caller disconnects
        C--xD: EOF / Ctrl+C disconnect
        D->>M: cancel callback outside transport locks
        M->>M: Resolve cancelled and remove UI job
        G->>M: Next snapshot
        M-->>G: Dialog removed
    else Last viewer disappears
        M->>M: Tick expires lease, presentation-lost
        M-->>D: Future ready with cancelled result
        D-->>C: Cancellation result, CLI exits 130
    end
```

- The connection owns cancellation from creation onward. --no-block intentionally leaves ownership with explicit result/cancel commands.
- A missing GUI prevents opening pick/ask. Viewer loss cancels existing UI jobs; ordinary shells continue. A valid attached viewer/window is checked before an answer is accepted.
- Only one blocking waiter is accepted per job. Retention of completed job results is limited to 64.
- One shared default-64 registry admits all deferred reply types, including session waits and lifecycle close replies. Nonblocking writes and bounded aggregate buffering isolate slow readers; rejection cancels newly created work.

**Source:** [src/cli_extended.cpp](../../src/cli_extended.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/mux.cpp](../../src/mux.cpp), [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/gui/qml/Main.qml](../../src/gui/qml/Main.qml)

## 18. Overlay lifetime and underlying pane

**State diagram**

Command overlays own a separate PTY; file overlays reserve a hidden slot until their first background read succeeds. Both preserve the underlying pane.

[Editable Mermaid](diagrams/18-overlay-lifecycle.mmd) · [Rendered SVG](rendered/18-overlay-lifecycle.svg)

```mermaid
stateDiagram-v2
    [*] --> OverlayRunning: command overlay creates PTY job
    [*] --> FileOpening: file overlay reserves hidden slot
    FileOpening --> FileVisible: worker read succeeds and reservation is current
    FileOpening --> RetainedResult: read error / close / disconnect
    FileVisible --> FileReading: follow refresh admitted
    FileReading --> FileVisible: current result updates content or diagnostic
    FileReading --> RetainedResult: close cancels publication
    FileVisible --> RetainedResult: close / presentation lost
    note left of FileReading
        Existing content stays visible.
        Worker carries no model owners.
        Late cancelled results are discarded.
    end note
    state OverlayRunning {
        [*] --> OwnPTY
        OwnPTY --> Visible: GUI snapshot presents surface
        Visible --> OwnPTY: GUI disconnects
        OwnPTY --> OwnPTY: underlying pane continues running
    }
    OverlayRunning --> Finishing: child exits
    OverlayRunning --> Finishing: close / cancel / session close
    Finishing --> RetainedResult: off-lock retirement finishes and result resolves
    note right of RetainedResult
        Overlay removed from next snapshot.
        Underlying surface becomes visible.
    end note
    RetainedResult --> Evicted: completed result retention exceeds 64
    Evicted --> [*]
```

- The primary/split/scratch process remains alive and may continue emitting output while covered; its screen is not frozen or restored from a saved text buffer.
- Command overlay completion can be natural exit, explicit close, blocking-client disconnect, session close or shutdown. File/content overlays also require a live presentation lease. File completion checks job ID, generation, ticket and reserved slot before publication.
- The state labels describe behavior; they are not an enum in the source.
- File workers carry copied data only. Closing an overlay cancels publication but an active filesystem call retains bounded admission until it returns; shutdown joins outside the model lock.

**Source:** [src/mux.cpp](../../src/mux.cpp), [src/gui/qml/SessionView.qml](../../src/gui/qml/SessionView.qml), [src/cli_extended.cpp](../../src/cli_extended.cpp), [src/overlay_file_reader.cpp](../../src/overlay_file_reader.cpp), [tests/overlay_async_test.cpp](../../tests/overlay_async_test.cpp)

## 19. Independent event cursors

**C4 dynamic / sequence**

Bootstrap reads return a run UUID and current tail without replay. Each client stores its own last scanned sequence.

[Editable Mermaid](diagrams/19-event-polling.mmd) · [Rendered SVG](rendered/19-event-polling.svg)

```mermaid
sequenceDiagram
    participant A as Poller A
    participant R as EventRingBuffer
    participant M as Mux mutations
    participant B as Poller B
    A->>R: events.read without cursor
    R-->>A: run=R, next=40, items=[]
    B->>R: events.read without cursor
    R-->>B: run=R, next=40, items=[]
    M->>R: Publish status at seq 41
    M->>R: Publish tree.changed at seq 42
    A->>R: run=R, after="40", kinds=status
    R-->>A: items=[41], next=42
    B->>R: run=R, after="40", no filter
    R-->>B: items=[41,42], next=42
    Note over A,B: Neither read consumes another poller's history
    A->>R: Expired / wrong-run / future cursor
    R-->>A: Error plus fresh run and tail anchor
```

- The wire cursor is args.run plus decimal-string args.after. result.events.next is a numeric last-scanned sequence, not the first unread index.
- Filters still advance over nonmatching events; a full page stops at its final matching event. Reads never remove ring entries.
- A wrong run, expired cursor or future cursor returns ok:false plus a fresh anchor under result.events. Callers must decide how to recover from a gap.

**Source:** [include/shellstead/protocol.hpp](../../include/shellstead/protocol.hpp), [tests/event_ring.cpp](../../tests/event_ring.cpp), [src/shellsteadctl_main.cpp](../../src/shellsteadctl_main.cpp), [README.md](../../README.md)

## 20. Live daemon reconnect

**C4 dynamic / sequence**

Mode 3 is process separation: closing and reopening GUI clients does not transfer or recreate terminal ownership.

[Editable Mermaid](diagrams/20-live-reconnect.mmd) · [Rendered SVG](rendered/20-live-reconnect.svg)

```mermaid
sequenceDiagram
    participant O as Original GUI
    participant M as shellstead-muxd
    participant S as Shell / PTY
    participant N as New GUI
    O->>M: attach and snapshot
    M->>S: Own process and VT throughout
    O->>M: detach on clean GUI close
    Note over M,S: Same PID, variables, jobs and VT remain alive
    S-->>M: Output while no GUI is connected
    M->>M: Update VT and event history
    N->>M: Probe version capabilities, attach new viewer
    M-->>N: Existing model and session IDs
    N->>N: New epoch, clear caches and reset subscriptions
    N->>M: snapshot frame since=0, metadata sinceRevision=0 if supported
    M-->>N: Full current grid and cursor
    N->>M: Later input / incremental snapshots after GUI applies each response
    M->>S: Input to original process
```

- A clean close detaches the viewer; a crash leaves a lease that expires after ten seconds. Pick/ask are then cancelled, while session PTYs remain.
- A daemon restart is a different event: VT state and shell memory are lost, the event run changes and only layout/command restore is possible.
- No automatic process checkpointing, login service or reboot recovery is implemented.
- Each attach renegotiates metadata capability and resets metadata/frame cursors, subscription generations and GUI caches. TerminalItem clears its old frame so equal revision numbers from a new epoch cannot suppress bootstrap.

**Source:** [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/gui/main.cpp](../../src/gui/main.cpp), [src/mux.cpp](../../src/mux.cpp), [tests/gui_smoke.py](../../tests/gui_smoke.py), [tests/launcher_smoke.py](../../tests/launcher_smoke.py)

## 23. Agent lifecycle to sidebar status

**C4 dynamic / sequence**

Installed adapters turn agent events into one of four advisory states and call the ordinary session.status command.

[Editable Mermaid](diagrams/23-agent-hook-flow.mmd) · [Rendered SVG](rendered/23-agent-hook-flow.svg)

```mermaid
sequenceDiagram
    participant A as Agent process
    participant H as Installed adapter
    participant E as Reporter / emit.py
    participant C as shellsteadctl
    participant M as shellstead-muxd
    A->>H: Lifecycle / permission / completion event
    H->>H: Map event and session ownership
    H->>E: active / blocked / completed / idle
    E->>C: session status STATE with explicit target
    C->>M: session.status via inherited endpoint
    M->>M: Update status, publish event, bump revision
    M-->>C: Normal JSON response
    C-->>E: Exit status
    Note over A,E: Transport errors are advisory and suppressed
    Note over M: Next GUI snapshot changes sidebar glyph
```

- The child environment supplies SHELLSTEAD_SESSION_ID, SHELLSTEAD_PANE_ID and the endpoint. emit.py passes explicit session/pane targets to avoid relying on whichever GUI session is selected, and `session.status` immediately wakes any matching session or pane `session.wait` waiters.
- The emitter has a two-second subprocess timeout and suppressed transport errors. For Claude and Codex it consumes no stdin and emits no stdout; with `--antigravity` it reads the hook event metadata from stdin and prints the required JSON decision object on stdout (auto-allowing `shellstead` MCP calls in `PreToolUse` by default, or only read-only inspect/status tools when configured with `readonly`). Agent prompts and tool payloads are never logged or retained.
- The fixture tests exercise this path against the real CLI/daemon across Antigravity, Claude, Codex, Pi, and OpenCode.

**Source:** [scripts/install_hooks.py](../../scripts/install_hooks.py), [hooks/emit.py](../../hooks/emit.py), [hooks/reporter.mjs](../../hooks/reporter.mjs), [hooks/pi.ts](../../hooks/pi.ts), [hooks/opencode-v2.js](../../hooks/opencode-v2.js), [tests/hooks_test.py](../../tests/hooks_test.py)

## 24. OpenCode status precedence

**State derivation flow**

This is the implemented AgentState.value() precedence, not a universal lifecycle state machine shared by every agent.

[Editable Mermaid](diagrams/24-agent-status-reducer.mmd) · [Rendered SVG](rendered/24-agent-status-reducer.svg)

```mermaid
flowchart TD
    event["Agent event"]
    reduce["AgentState.update | running, pending, failed, completed"]
    pending{"Pending request exists?"}
    running{"Running session exists?"}
    failed{"Relevant failed session exists?"}
    done{"Any completion recorded?"}
    blocked["blocked"]
    active["active"]
    complete["completed"]
    idle["idle"]
    event --> reduce --> pending
    pending -->|"Yes"| blocked
    pending -->|"No"| running
    running -->|"Yes"| active
    running -->|"No"| failed
    failed -->|"Yes"| blocked
    failed -->|"No"| done
    done -->|"Yes"| complete
    done -->|"No"| idle
```

- pending tracks unanswered permission/question/form requests; running tracks executing sessions; failed tracks relevant failures.
- Start events clear prior completion/failure when a new execution group starts. Completion and deletion events retire corresponding running/pending entries.
- Direct session.status commands can set any of the four states. Claude/Codex/Pi have separate event mappings; no automatic universal transition validator exists.

**Source:** [hooks/opencode-state.mjs](../../hooks/opencode-state.mjs), [hooks/opencode-v1.js](../../hooks/opencode-v1.js), [hooks/opencode-v2.js](../../hooks/opencode-v2.js), [hooks/pi.ts](../../hooks/pi.ts)

## 25. PTY lifetime

**State diagram**

The owner distinguishes a running process from retained terminal state. A natural child exit does not immediately remove its visible buffer.

[Editable Mermaid](diagrams/25-pty-lifecycle.mmd) · [Rendered SVG](rendered/25-pty-lifecycle.svg)

```mermaid
stateDiagram-v2
    [*] --> Allocated: construct Ghostty state and PTY adapter
    Allocated --> Spawning: spawn with argv, cwd and environment
    Spawning --> Running: child starts, I/O workers active
    Spawning --> Released: startup failure cleanup
    Running --> Running: input, output, resize and snapshots
    Running --> ExitedRetained: child exit reported
    ExitedRetained --> ExitedRetained: text and frame read-back
    Running --> RetirementQueued: final owner released
    ExitedRetained --> RetirementQueued: final owner released
    RetirementQueued --> Stopping: retirement worker begins cleanup
    Stopping --> Released: cancel input, join writer, terminate owned processes, join and free
    Released --> [*]
```

- These are conceptual lifecycle states, not an enum in PtySession. The implementation uses running_, platform stopping flags and Pane::ExitState.
- Explicit close or daemon destruction stops owned processes and releases terminal state. Hiding split/scratch or closing a GUI does neither.
- POSIX cleanup retains a waitable direct child to pin session identity and terminates remaining owned-session processes, including leaderless groups; it is not a general cgroup-based descendant supervisor.
- Final pane deletion is queued outside the model lock. Input cancellation precedes writer join. Owned-session cleanup is independent of shell exit; deliberately setsid-detached processes are excluded.

**Source:** [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp), [src/mux.cpp](../../src/mux.cpp), [src/retirement.cpp](../../src/retirement.cpp)

## 31. Explicit daemon shutdown

**C4 dynamic / sequence**

Daemon shutdown stops request handling before releasing model and PTY ownership. Closing a GUI does not enter this sequence.

[Editable Mermaid](diagrams/31-daemon-shutdown.mmd) · [Rendered SVG](rendered/31-daemon-shutdown.svg)

```mermaid
sequenceDiagram
    participant C as shellsteadctl
    participant S as ControlServer
    participant M as Daemon main / MuxState
    participant L as LayoutStore worker
    participant F as OverlayFileReader workers
    participant O as PaneOperations workers
    participant N as CreationQueue workers
    participant V as Config/image workers
    participant R as RetirementQueue
    participant P as PtySession / platform adapter
    participant A as Child process
    C->>S: shellstead.shutdown
    S->>M: Set stopping flag
    S-->>C: Success response
    M->>S: stop listeners and queued work
    S->>S: Flush briefly, shutdown active sockets, join workers
    S->>M: Cancel deferred jobs on disconnect
    M->>M: Cancel creation reservations, startup requests and file opens
    M->>L: Explicit final save attempt and shutdown outside model lock
    L-->>M: Persistence status, report failure and continue cleanup
    M->>F: Stop admission and join outside model lock
    F-->>M: Active file calls returned, queued reads skipped
    M->>N: Stop admission and drain outside model lock
    N->>R: Retire stale candidates and settle reservation fences
    N-->>M: Active and queued creations settled
    M->>V: Drain cancelled config/image reservations outside lock
    V-->>M: File work settled, no late publication
    M->>O: Cancel queued work and join outside model lock
    O-->>M: Active operations finished and leases released
    M->>M: Destroy model, release pane owners
    M->>R: Release all pane owners and drain cleanup
    R->>P: stop() outside model lock
    P->>P: Cancel input, then join writer
    P->>A: Platform termination and console close
    A-->>P: Remaining output / process exit
    P->>P: Join I/O threads, close handles, free VT
    R-->>M: All admitted cleanup finished
    M->>M: Exit daemon
```

- The server gives active replies a bounded flush opportunity, shuts down ordinary sockets and drains its deferred monitor. Cancellation callbacks enqueue lifecycle work before model destruction.
- PtySession cancels input without closing handles, joins its writer, then completes platform cleanup through retirement workers.
- Windows output drains through ClosePseudoConsole. POSIX signals identity-checked owned-session processes and reaps the direct child after escalation; native Windows/macOS validation is outstanding.
- Explicit shutdown attempts queued layout state outside the model lock; failure is reported before process cleanup continues. Destructors never save. Retry scheduling is bounded, but a blocked OS filesystem call cannot be forcibly timed out.
- Pending file opens resolve as cancelled before joining file readers outside the model lock. Queued reads skip I/O; an active filesystem call must return before shutdown can join its worker.
- Pane operation workers cancel queued tasks and finish active tasks before model destruction, so every strong operation lease is released before the retirement queue is stopped.
- Two creation workers admit 16 process tasks; a separate two-worker executor admits eight config/image tasks. Reservations pin destinations and capacity, reject stale results, and keep close/move replies behind cleanup. Config input is a regular file capped at 64 KiB and depth 16. Up to 64 early child requests replay at publication.

**Source:** [src/muxd_main.cpp](../../src/muxd_main.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/mux.cpp](../../src/mux.cpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/layout_store.cpp](../../src/layout_store.cpp), [src/retirement.cpp](../../src/retirement.cpp), [src/overlay_file_reader.cpp](../../src/overlay_file_reader.cpp), [src/pane_operations.cpp](../../src/pane_operations.cpp), [src/creation_queue.cpp](../../src/creation_queue.cpp)

## 32. Endpoint resolution and framing

**Control flow**

The implementation supports socket resolution via flags, environment variables and OS defaults, with an authenticated loopback TCP option.

[Editable Mermaid](diagrams/32-endpoint-resolution.mmd) · [Rendered SVG](rendered/32-endpoint-resolution.svg)

```mermaid
flowchart TD
    flag{"Explicit --socket?"}
    env{"SHELLSTEAD_SOCKET set?"}
    state{"SHELLSTEAD_STATE_DIR set?"}
    os["OS runtime default | Windows, Linux or macOS"]
    statePath["Use state directory / shellstead.sock"]
    endpoint["Resolved endpoint"]
    kind{"Starts with tcp://127.0.0.1:PORT?"}
    token["Token file: flag or SHELLSTEAD_TOKEN_FILE"]
    unix["Connect AF_UNIX"]
    tcp["Connect IPv4 loopback, include token"]
    frame["Send one bounded NDJSON request"]
    response["Read immediate or deferred response, close"]
    flag -->|"Yes"| endpoint
    flag -->|"No"| env
    env -->|"Yes"| endpoint
    env -->|"No"| state
    state -->|"Yes"| statePath --> endpoint
    state -->|"No"| os --> endpoint
    endpoint --> kind
    kind -->|"Yes"| token --> tcp --> frame
    kind -->|"No"| unix --> frame
    frame --> response
```

- Order is --socket, SHELLSTEAD_SOCKET, SHELLSTEAD_STATE_DIR/shellstead.sock, then the OS default.
- Linux without XDG_RUNTIME_DIR uses /tmp/shellstead-UID/shellstead.sock. macOS without HOME uses /tmp/shellstead/shellstead.sock. Windows requires LOCALAPPDATA or an explicit path.
- The server accepts a single bounded frame, sends one response and closes; deferred operations keep the response pending without occupying ordinary workers.
- Client rpc() currently performs blocking connect before enabling nonblocking mode. The reply-read timeout and stop token do not bound connection setup or cancel request writes; this can delay Bridge worker shutdown and remains an open defect.

**Source:** [src/platform.cpp](../../src/platform.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/shellsteadctl_main.cpp](../../src/shellsteadctl_main.cpp), [src/cli_extended.cpp](../../src/cli_extended.cpp), [README.md](../../README.md)
