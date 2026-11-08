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
    mode{"Explicit daemon restore mode?"}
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
    restore -->|"No"| fresh --> attach
    restore -->|"Yes"| mode
    mode -->|"layout, launcher default"| layout --> attach
    mode -->|"commands, explicit"| commands --> attach
```

- The GUI launcher's restart default is layout mode. Command replay requires an explicitly started daemon with --restore-mode commands.
- Mode 1 and Mode 2 create new session IDs/PIDs. Mode 3 preserves them only because the original daemon, PTYs and VT state still exist.
- After the launch polling window, Bridge reports connection failures and retries. A remote TCP endpoint or --no-start never causes an automatic local daemon launch.

**Source:** [src/gui/main.cpp](../../src/gui/main.cpp), [src/muxd_main.cpp](../../src/muxd_main.cpp), [src/mux.cpp](../../src/mux.cpp)

## 15. Keyboard and output round trip

**C4 dynamic / sequence**

Keyboard and paste encoding happens next to Ghostty VT state in the daemon, so application-mode decisions use the current terminal modes.

[Editable Mermaid](diagrams/15-keyboard-roundtrip.mmd) · [Rendered SVG](rendered/15-keyboard-roundtrip.svg)

```mermaid
sequenceDiagram
    participant UI as TerminalItem
    participant B as Bridge worker
    participant M as MuxState
    participant P as PtySession
    participant S as Shell
    UI->>B: Enqueue key / paste / raw input
    B->>M: NDJSON command with pane ID
    M->>P: key_input / paste_input / write_input
    P->>P: Encode with current Ghostty modes
    P->>P: Enqueue bytes within 4 MiB budget
    M-->>B: Accepted or error response
    P->>S: Dedicated writer sends PTY bytes
    S-->>P: Output reader receives terminal bytes
    P->>P: Feed VT under mutex, increment revision
    B->>M: snapshot with pane revision
    M->>P: frame(since)
    P-->>B: Changed rows and cursor via snapshot
    B-->>UI: Queued frameReceived update
```

- Each Bridge command and each snapshot are separate request/response connections. Queue admission is the control acknowledgment; it does not mean the child has consumed input.
- CLI session.type replaces LF with Return. GUI paste instead uses Ghostty's bracketed-paste encoder. Dashboard views send neither input nor resize commands.

**Source:** [src/gui/terminal_item.cpp](../../src/gui/terminal_item.cpp), [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/pty_input.cpp](../../src/pty_input.cpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/mux.cpp](../../src/mux.cpp)

## 16. Damage capture and GPU rendering

**C4 dynamic / sequence**

Dirty rows are captured once into a revisioned cache, then each viewer receives the rows newer than its own cursor.

[Editable Mermaid](diagrams/16-damage-and-render.mmd) · [Rendered SVG](rendered/16-damage-and-render.svg)

```mermaid
sequenceDiagram
    participant P as PtySession
    participant V as Ghostty VT
    participant B as Bridge worker
    participant I as TerminalItem / GUI thread
    participant R as TerminalRenderer / render thread
    P->>V: Feed output under VT mutex
    B->>P: frame(since) via mux snapshot
    P->>V: Update render state, inspect damaged rows
    V-->>P: Cells, styles, colors and cursor
    P->>P: Cache rows with revisions
    P-->>B: Full grid or per-viewer delta
    B-->>I: Queued immutable snapshot
    I->>I: Merge row cache, request update
    R->>I: synchronize while Qt protects GUI state
    I-->>R: Frame, DPI, selection and dimensions
    R->>R: Rasterize missing glyphs into atlas
    R->>R: Upload atlas if dirty and changed vertex rows
    R->>R: Submit QRhi draw commands and cursor
```

- Capturing Ghostty damage does not consume another viewer's update: row revisions and cached cell rows are retained.
- A new viewer or resize receives a complete grid. Glyph atlas changes upload the atlas; unchanged glyphs reuse it. Changed row vertex ranges are uploaded independently.
- The capture loop targets 120 Hz; monitor refresh, JSON cost and GPU execution determine actual presentation. Sustained 120 FPS has not been measured.

**Source:** [src/pty_frame.cpp](../../src/pty_frame.cpp), [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/gui/terminal_item.cpp](../../src/gui/terminal_item.cpp), [src/gui/terminal_renderer.cpp](../../src/gui/terminal_renderer.cpp)

## 17. Blocking prompt and cancellation

**C4 dynamic / sequence**

The open RPC returns a job ID. A second RPC waits on the job promise while normal snapshots present the dialog.

[Editable Mermaid](diagrams/17-blocking-dialog.mmd) · [Rendered SVG](rendered/17-blocking-dialog.svg)

```mermaid
sequenceDiagram
    participant C as shellsteadctl
    participant S as ControlServer worker
    participant M as MuxState / Job
    participant G as GUI / Bridge
    participant U as Developer
    C->>S: ask.open or pick.open
    S->>M: Validate viewer availability, create promise
    M-->>C: Job ID, first connection closes
    C->>S: agterm-x.wait with job ID
    S->>M: Obtain future and cancellation callback
    G->>M: Periodic snapshot
    M-->>G: Pending dialog arguments
    G-->>U: Display prompt or fuzzy picker
    alt Developer answers
        U->>G: Choose / enter text / Escape
        G->>M: agterm-x.answer with viewer lease
        M->>M: Resolve once, retain result
        M-->>S: Future ready
        S-->>C: One response, wait connection closes
    else Waiting caller disconnects
        C--xS: EOF / Ctrl+C disconnect
        S->>M: cancel callback
        M->>M: Resolve cancelled and remove UI job
        G->>M: Next snapshot
        M-->>G: Dialog removed
    else Last viewer disappears
        M->>M: Tick expires lease, presentation-lost
        M-->>S: Future ready with cancelled result
        S-->>C: Cancellation result, CLI exits 130
    end
```

- The open-to-wait interval has no socket-owned cancellation yet. --no-block intentionally leaves ownership with explicit result/cancel commands.
- A missing GUI prevents opening pick/ask. Viewer loss cancels existing UI jobs; ordinary shells continue. A valid attached viewer/window is checked before an answer is accepted.
- Only one blocking waiter is accepted per job. Retention of completed job results is limited to 64.

**Source:** [src/cli_extended.cpp](../../src/cli_extended.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/mux.cpp](../../src/mux.cpp), [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/gui/qml/Main.qml](../../src/gui/qml/Main.qml)

## 18. Overlay lifetime and underlying pane

**State diagram**

An overlay runs in a separate pane owned by a Job. Closing it removes only that overlay process and its presentation.

[Editable Mermaid](diagrams/18-overlay-lifecycle.mmd) · [Rendered SVG](rendered/18-overlay-lifecycle.svg)

```mermaid
stateDiagram-v2
    [*] --> OverlayRunning: session.overlay.open creates job
    state OverlayRunning {
        [*] --> OwnPTY
        OwnPTY --> Visible: GUI snapshot presents surface
        Visible --> OwnPTY: GUI disconnects
        OwnPTY --> OwnPTY: underlying pane continues running
    }
    OverlayRunning --> Finishing: child exits
    OverlayRunning --> Finishing: close / cancel / session close
    Finishing --> RetainedResult: stop overlay PTY and resolve promise
    note right of RetainedResult
        Overlay removed from next snapshot.
        Underlying surface becomes visible.
    end note
    RetainedResult --> Evicted: completed result retention exceeds 64
    Evicted --> [*]
```

- The primary/split/scratch process remains alive and may continue emitting output while covered; its screen is not frozen or restored from a saved text buffer.
- Overlay completion can be natural exit, explicit close, blocking-client disconnect, session close or daemon shutdown. Losing GUI presentation alone does not cancel an overlay.
- The state labels describe behavior; they are not an enum in the source.

**Source:** [src/mux.cpp](../../src/mux.cpp), [src/gui/qml/SessionView.qml](../../src/gui/qml/SessionView.qml), [src/cli_extended.cpp](../../src/cli_extended.cpp)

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

**Source:** [include/shellstead/protocol.hpp](../../include/shellstead/protocol.hpp), [tests/event_ring.cpp](../../tests/event_ring.cpp), [src/shellsteadctl_main.cpp](../../src/shellsteadctl_main.cpp), [docs/compatibility.md](../../docs/compatibility.md)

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
    N->>M: Probe endpoint, attach new viewer
    M-->>N: Existing model and session IDs
    N->>M: snapshot since=0
    M-->>N: Full current grid and cursor
    N->>M: Later input / incremental snapshots
    M->>S: Input to original process
```

- A clean close detaches the viewer; a crash leaves a lease that expires after ten seconds. Pick/ask are then cancelled, while session PTYs remain.
- A daemon restart is a different event: VT state and shell memory are lost, the event run changes and only layout/command restore is possible.
- No automatic process checkpointing, login service or reboot recovery is implemented.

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

- The child environment supplies SHELLSTEAD_SESSION_ID, SHELLSTEAD_PANE_ID and the endpoint. emit.py passes explicit session/pane targets to avoid relying on whichever GUI session is selected.
- The emitter has a two-second subprocess timeout, no stdin consumption and suppressed output/errors. Agent prompts and tool payloads are not retained.
- The fixture tests exercise this path against the real CLI/daemon. They do not establish behavior for every installed version of all four agent products.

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
    Running --> Stopping: pane close / daemon shutdown
    ExitedRetained --> Stopping: owner releases pane
    Stopping --> Released: stop I/O, reap or terminate, free handles
    Released --> [*]
```

- These are conceptual lifecycle states, not an enum in PtySession. The implementation uses running_, platform stopping flags and Pane::ExitState.
- Explicit close or daemon destruction stops owned processes and releases terminal state. Hiding split/scratch or closing a GUI does neither.
- POSIX cleanup signals the known shell/foreground process groups; it is not a general cgroup-based descendant supervisor.

**Source:** [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp), [src/mux.cpp](../../src/mux.cpp)

## 31. Explicit daemon shutdown

**C4 dynamic / sequence**

Daemon shutdown stops request handling before releasing model and PTY ownership. Closing a GUI does not enter this sequence.

[Editable Mermaid](diagrams/31-daemon-shutdown.mmd) · [Rendered SVG](rendered/31-daemon-shutdown.svg)

```mermaid
sequenceDiagram
    participant C as shellsteadctl
    participant S as ControlServer
    participant M as Daemon main / MuxState
    participant P as PtySession / platform adapter
    participant A as Child process
    C->>S: agterm-x.shutdown
    S->>M: Set stopping flag
    S-->>C: Success response
    M->>S: stop listeners and queued work
    S->>S: Flush briefly, shutdown active sockets, join workers
    S->>M: Cancel deferred jobs on disconnect
    M->>M: Destroy model, release pane owners
    M->>P: stop()
    P->>P: Stop bounded input writer
    P->>A: Platform termination and console close
    A-->>P: Remaining output / process exit
    P->>P: Join I/O threads, close handles, free VT
    M->>M: Exit daemon
```

- The server gives short active replies a bounded flush opportunity, then closes active sockets and joins workers. Disconnect callbacks resolve waiting jobs.
- PtySession stops its input writer before platform cleanup. The platform write path is bounded, but a slow write can still delay close.
- On Windows the output reader remains active through ClosePseudoConsole to drain output. On POSIX the process groups are signalled and the shell is reaped.

**Source:** [src/muxd_main.cpp](../../src/muxd_main.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/mux.cpp](../../src/mux.cpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp)

## 32. Endpoint resolution and framing

**Control flow**

The implementation supports both Shellstead and legacy environment families and authenticated loopback option.

[Editable Mermaid](diagrams/32-endpoint-resolution.mmd) · [Rendered SVG](rendered/32-endpoint-resolution.svg)

```mermaid
flowchart TD
    flag{"Explicit --socket?"}
    env{"SHELLSTEAD_SOCKET set?"}
    state{"SHELLSTEAD_STATE_DIR set?"}
    legacyEnv{"AGTERM_SOCKET set?"}
    legacyState{"AGTERM_STATE_DIR set?"}
    legacyPath["Use legacy directory / agterm.sock"]
    os["OS runtime default | Windows, Linux or macOS"]
    statePath["Use state directory / shellstead.sock"]
    endpoint["Resolved endpoint"]
    kind{"Starts with tcp://127.0.0.1:PORT?"}
    token["Token file: flag, SHELLSTEAD, then AGTERM"]
    unix["Connect AF_UNIX"]
    tcp["Connect IPv4 loopback, include token"]
    frame["Send one bounded NDJSON request"]
    response["Read immediate or deferred response, close"]
    flag -->|"Yes"| endpoint
    flag -->|"No"| env
    env -->|"Yes"| endpoint
    env -->|"No"| state
    state -->|"Yes"| statePath --> endpoint
    state -->|"No"| legacyEnv
    legacyEnv -->|"Yes"| endpoint
    legacyEnv -->|"No"| legacyState
    legacyState -->|"Yes"| legacyPath --> endpoint
    legacyState -->|"No"| os --> endpoint
    endpoint --> kind
    kind -->|"Yes"| token --> tcp --> frame
    kind -->|"No"| unix --> frame
    frame --> response
```

- Order is --socket, SHELLSTEAD_SOCKET, SHELLSTEAD_STATE_DIR/shellstead.sock, AGTERM_SOCKET, AGTERM_STATE_DIR/agterm.sock, then the OS default.
- Linux without XDG_RUNTIME_DIR uses /tmp/shellstead-UID/shellstead.sock. macOS without HOME uses /tmp/shellstead/shellstead.sock. Windows requires LOCALAPPDATA or an explicit path.
- The server accepts a single bounded frame, sends one response and closes; only deferred waits keep the response pending. Upstream remote-overlay streaming is not implemented.

**Source:** [src/platform.cpp](../../src/platform.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/shellsteadctl_main.cpp](../../src/shellsteadctl_main.cpp), [src/cli_extended.cpp](../../src/cli_extended.cpp), [docs/compatibility.md](../../docs/compatibility.md)
