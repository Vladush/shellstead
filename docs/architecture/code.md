# Code-level class diagrams and persisted data

[Atlas index](README.md) · [Offline rendered atlas](atlas.html)

Generated from the reviewed diagram sources and catalog. Solid relationships describe current code;
dashed relationships are qualified reference, conditional or planned links, as labelled.

## 07. Domain model and ownership

**C4 level 4 / class diagram**

The classes shown are the nested implementation types in src/mux.cpp, plus PtySession and EventRingBuffer.

[Editable Mermaid](diagrams/07-model-classes.mmd) · [Rendered SVG](rendered/07-model-classes.svg)

```mermaid
classDiagram
    direction TB
    class MuxState {
        +start()
        +shutdown() Json
        +dispatch(Json) ControlReply
        +tick()
        +should_stop() bool
    }
    class MuxImpl["MuxState::Impl"] {
        -mutex
        -revision
        -selected_window
        -quick_visible
        -quick_window
    }
    class Window {
        +id
        +name
        +selected
        +creation_generation
        +ui_generation
    }
    class Workspace {
        +id
        +name
    }
    class Session {
        +id
        +parent
        +status
        +split_visible
        +scratch_visible
        +split_focused
        +axis
        +ratio
        +overlays
    }
    class Pane {
        +id
        +role
        +cwd
        +command
        +reported
    }
    class ExitState {
        +atomic exited
        +atomic code
    }
    class Job {
        +id
        +kind
        +session
        +window
        +done
        +waiting
        +promise
        +future
        +read_generation
        +read_ticket
        +opening_file
        +opening_process
    }
    class Client {
        +window
        +seen
    }
    class PtySession
    class Creation {
        +window
        +workspace
        +parent
        +generation
        +session_ids
        +cancelled
        +committed
        +retired
    }
    class CreationQueue {
        +submit(work) shared_future
        +status() Json
        +shutdown()
    }
    class PendingRequest {
        +request
        +cancelled
        +reply
        +completion
    }
    class RetirementQueue
    class PaneOperations {
        +submit(keys, work) ControlReply
        +status() Json
        +shutdown()
    }
    class OverlayFileReader {
        +submit() Ticket
        +take_completed() vector
        +shutdown()
    }
    class EventRingBuffer
    class LayoutStore {
        +submit(Json) shared_future
        +clear() shared_future
        +status() Json
        +shutdown()
    }
    MuxState "1" *-- "1" MuxImpl : unique_ptr
    MuxImpl "1" *-- "1..8" Window : vector
    Window "1" *-- "1..*" Workspace : vector
    Workspace "1" o-- "0..*" Session : shared_ptr vector
    Session "0..*" --> "0..1" Session : parent ID
    Session "1" o-- "1..3" Pane : primary / split / scratch
    Session --> Job : overlay job IDs
    Job "1" o-- "0..1" Pane : process
    Pane "1" *-- "1" PtySession : terminal
    Pane "1" o-- "1" ExitState : callback-safe state
    MuxImpl "1" o-- "0..*" Job : jobs map
    MuxImpl "1" *-- "0..*" Client : viewer leases
    MuxImpl "1" o-- "0..1" Pane : quick
    MuxImpl "1" *-- "1" EventRingBuffer : events
    MuxImpl "1" *-- "1" LayoutStore : serialized persistence
    MuxImpl "1" *-- "1" RetirementQueue : final pane cleanup
    MuxImpl "1" *-- "1" OverlayFileReader : copied file requests
    MuxImpl "1" *-- "1" PaneOperations : ordered live-pane work
    MuxImpl "1" *-- "2" CreationQueue : process and file executors
    MuxImpl "1" o-- "0..24" Creation : process and file reservations
    MuxImpl "1" o-- "0..64" PendingRequest : startup commands
    PendingRequest --> Creation : publication prerequisite
    CreationQueue o-- Creation : execute and settle
    PaneOperations o-- Pane : strong operation leases
```

- Companions are stored in the workspace's flat session vector and linked by Session.parent. tree() nests them for presentation; Session does not own a vector of children.
- A session owns primary, optional split and optional scratch panes through shared_ptr. Overlay jobs and the daemon-wide Quick Terminal own separate panes.
- Session.overlays maps a scope key to a job ID, not to a copied process. Window.selected identifies the selected session.
- Two creation workers admit 16 process tasks; a separate two-worker executor admits eight config/image tasks. Reservations pin destinations and capacity, reject stale results, and keep close/move replies behind cleanup. Config input is a regular file capped at 64 KiB and depth 16. Up to 64 early child requests replay at publication.

**Source:** [src/mux.cpp](../../src/mux.cpp), [include/shellstead/mux.hpp](../../include/shellstead/mux.hpp), [include/shellstead/pty_session.hpp](../../include/shellstead/pty_session.hpp), [include/shellstead/overlay_file_reader.hpp](../../include/shellstead/overlay_file_reader.hpp), [src/pane_operations.cpp](../../src/pane_operations.cpp), [src/creation_queue.cpp](../../src/creation_queue.cpp)

## 08. Control transport and event classes

**C4 level 4 / class diagram**

ControlReply is a variant by convention: either an immediate JSON response or a shared future plus a cancellation callback.

[Editable Mermaid](diagrams/08-control-classes.mmd) · [Rendered SVG](rendered/08-control-classes.svg)

```mermaid
classDiagram
    direction TB
    class ServerOptions {
        +socket_path
        +optional tcp_port
        +token_path
        +unix_enabled
        +max_deferred_requests
    }
    class ControlServer {
        +start()
        +stop()
        +tcp_port() uint16
        +deferred_requests() size_t
    }
    class ServerImpl["ControlServer::Impl"] {
        -handler
        -acceptor
        -workers
        -completion_monitor
        -incoming_deferred
        -deferred_count
        -pending
        -active
        -stopping
        +worker()
    }
    class ControlReply {
        +Json response
        +shared_future completion
        +function cancel
    }
    class EventRingBuffer {
        +capacity = 4096
        -run_
        -head_
        -ring_
        -mutex_
        +publish(kind, session, payload)
        +read(cursor, kinds, limit) Json
    }
    class Rpc["rpc(endpoint, request, timeout)"] {
        <<function>>
    }
    class MuxState {
        +dispatch(Json) ControlReply
    }
    ControlServer "1" *-- "1" ServerImpl : pimpl
    ServerImpl "1" *-- "1" ServerOptions : options
    ServerImpl --> MuxState : handler callback
    MuxState ..> ControlReply : returns
    ServerImpl ..> ControlReply : transfers or sends
    Rpc ..> ControlServer : socket protocol
    MuxState ..> EventRingBuffer : implementation owns
```

- Eight ordinary workers handle requests; pending replies transfer to a default-64 deferred registry. The separate four-interactive-job limit does not limit ordinary session waits or reserve one worker per job.
- EventRingBuffer owns its mutex and run UUID. All cursor validation and filtered page scanning occur under that mutex.
- Deferred connections transfer from ordinary workers to one bounded monitor. Cancellation callbacks run outside transport locks and must enqueue expensive cleanup.

**Source:** [include/shellstead/ipc.hpp](../../include/shellstead/ipc.hpp), [include/shellstead/protocol.hpp](../../include/shellstead/protocol.hpp), [src/ipc_server.cpp](../../src/ipc_server.cpp)

## 09. PTY abstraction and terminal state

**C4 level 4 / class diagram**

Each PtySession owns a real Ghostty terminal, render-state handle, platform PTY implementation and a bounded asynchronous input writer.

[Editable Mermaid](diagrams/09-pty-classes.mmd) · [Rendered SVG](rendered/09-pty-classes.svg)

```mermaid
classDiagram
    direction TB
    class SpawnOptions {
        +argv
        +cwd
        +environment
        +cols
        +rows
    }
    class IPtyProcess {
        <<interface>>
        +spawn(options, output, exited)*
        +write(bytes) bool*
        +resize(cols, rows)*
        +cancel_io()*
        +stop()*
    }
    class PosixPty {
        -fd_
        -pid_
        -reader_
        -stopping_
        -waiter_
        -input_cancelled_
    }
    class WindowsPty {
        -pc_
        -in_
        -out_
        -process_
        -job_
        -reader_
        -waiter_
    }
    class PtySession {
        -lifecycle_mutex_
        -vt_mutex_
        -queue_mutex_
        -queue_cv_
        -queue_
        -writer_
        -revision_
        -render_rows_
        -row_revisions_
        +spawn(options, on_exit)
        +write_input(bytes) bool
        +key_input(Json) bool
        +paste_input(text) bool
        +dump_text(all) string
        +frame(since) Json
        +resize(cols, rows)
        +stop()
    }
    class GhosttyTerminal {
        <<C API handle>>
    }
    class GhosttyRenderState {
        <<C API handle>>
    }
    IPtyProcess <|.. PosixPty
    IPtyProcess <|.. WindowsPty
    PtySession "1" *-- "1" IPtyProcess : unique_ptr from factory
    PtySession "1" *-- "1" GhosttyTerminal : vt_
    PtySession "1" *-- "1" GhosttyRenderState : render_
    PtySession ..> SpawnOptions
    IPtyProcess ..> SpawnOptions
```

- The Ghostty handles below are external C API types, not C++ classes introduced by this project.
- Both backends use independent output readers and exit observers. POSIX retains a waitable direct child to pin session identity until teardown; Windows pipes use overlapped I/O.
- The exit callback captures only shared ExitState, preventing the last Pane owner from destroying its own reader/waiter thread.
- wheel_input routes wheel gestures through the Ghostty mouse/key encoders using live terminal modes (mouse tracking, active screen, 1007/1016); exited panes keep viewport scrolling but reject app-routed wheel with pane_unavailable.

**Source:** [include/shellstead/pty_session.hpp](../../include/shellstead/pty_session.hpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_frame.cpp](../../src/pty_frame.cpp), [src/pty_input.cpp](../../src/pty_input.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp)

## 10. GUI, surface and renderer classes

**C4 level 4 / class diagram**

Qt owns item and renderer lifecycles. Bridge is a QObject exposed to QML and referenced by TerminalItem through QPointer.

[Editable Mermaid](diagrams/10-gui-classes.mmd) · [Rendered SVG](rendered/10-gui-classes.svg)

```mermaid
classDiagram
    direction TB
    class QObject
    class QQuickRhiItem
    class QQuickRhiItemRenderer
    class QAbstractNativeEventFilter
    class Bridge {
        -worker_
        -commands_
        -surfaces_
        -cache_
        -epoch_
        -ownedPanes_
        -cacheBytes_
        +command(name, args, target)
        +answer(id, choice, text, cancel)
        +toggleQuick()
        +addSurface(id)
        +removeSurface(id)
        +frameReceived(id, frame)
        +frameReset(id)
        +diagnostics()
        -deliver(stop, action)
        -beginEpoch(epoch)
        -trimCache()
        +stateChanged()
    }
    class TerminalItem {
        -bridge_
        -paneId_
        -viewOnly_
        -frame_
        -resizeTimer_
        +copy()
        +paste()
        #createRenderer()
        #inputMethodEvent(event)
    }
    class TerminalRenderer {
        -glyphs_
        -atlas_
        -rowVertices_
        -vertices_
        -texture_
        -pipeline_
        #synchronize(item)
        #initialize(commandBuffer)
        #render(commandBuffer)
    }
    class GlobalHotkey {
        -ownership_
        -ownershipTimer_
        -registered_
        +nativeEventFilter()
        +registered() bool
    }
    class PortalShortcut {
        <<QObject>>
    }
    class MainQml["Main.qml"] {
        <<QML>>
    }
    class SessionViewQml["SessionView.qml"] {
        <<QML>>
    }
    QObject <|-- Bridge
    QObject <|-- GlobalHotkey
    QObject <|-- PortalShortcut
    QAbstractNativeEventFilter <|-- GlobalHotkey
    GlobalHotkey *-- PortalShortcut : Wayland GlobalShortcuts D-Bus
    QQuickRhiItem <|-- TerminalItem
    QQuickRhiItemRenderer <|-- TerminalRenderer
    TerminalItem --> Bridge : QPointer, commands and frames
    TerminalItem ..> TerminalRenderer : createRenderer
    GlobalHotkey --> Bridge : activation callback toggles Quick
    MainQml --> Bridge : controller properties
    MainQml --> SessionViewQml : selected session / dashboard
    SessionViewQml --> TerminalItem : TerminalSurface instances
```

- TerminalRenderer is translation-unit private. Its row vertices, atlas and QRhi resources belong to the Qt render side.
- QML components are marked separately from C++ classes. Parentage is managed by QML/Qt and does not imply daemon ownership.

**Source:** [src/gui/bridge.hpp](../../src/gui/bridge.hpp), [src/gui/terminal_item.hpp](../../src/gui/terminal_item.hpp), [src/gui/hotkey.hpp](../../src/gui/hotkey.hpp), [src/gui/portal_shortcut.hpp](../../src/gui/portal_shortcut.hpp), [src/gui/terminal_renderer.cpp](../../src/gui/terminal_renderer.cpp)

## 30. Persisted layout schema

**Data model / class diagram**

Daemon layout JSON v1 and local GUI layout JSON v1 store workspace reconstruction inputs and presentation geometry separately from live terminal memory and the event ring.

[Editable Mermaid](diagrams/30-layout-schema.mmd) · [Rendered SVG](rendered/30-layout-schema.svg)

```mermaid
classDiagram
    direction TB
    class LayoutDocument {
        +version = 1
        +restoreMode
        +selectedWindow
        +windows
    }
    class SavedWindow {
        +name
        +selected
        +ui.fontSize
        +ui.theme
        +workspaces
    }
    class SavedWorkspace {
        +name
        +flagged
        +collapsed
        +tint
        +context
        +info
        +sessions
    }
    class SavedSession {
        +id
        +parent
        +name
        +cwd
        +command
        +split
        +splitVisible
        +splitCommand
        +axis
        +ratio
        +scratch
        +scratchCommand
        +flagged
        +tint
        +context
        +info
    }
    class GuiLayoutDocument {
        +version = 1
        +window.width/height/x/y
        +window.maximized/fullscreen
        +sidebarVisible
        +sidebarPreferredWidth
        +lastMultiPanelSwarmMode
        +swarms
    }
    class SavedSwarmState {
        +rootId / workspaceName / rootName
        +workspaceIndex / rootIndex
        +mode
        +leadId / leadName
        +hiddenIds / hiddenNames
        +layout weights & mainRatio
    }
    class LiveOnlyState {
        +PTY process memory
        +Ghostty grid and scrollback
        +event run and ring
        +jobs and viewer leases
        +Quick Terminal
    }
    LayoutDocument "1" *-- "1..*" SavedWindow
    SavedWindow "1" *-- "1..*" SavedWorkspace
    SavedWorkspace "1" *-- "0..*" SavedSession
    SavedSession "0..*" --> "0..1" SavedSession : saved parent ID
    GuiLayoutDocument "1" *-- "0..*" SavedSwarmState
    SavedSwarmState ..> SavedSession : matches by ID or workspace+name
    LiveOnlyState ..> LayoutDocument : deliberately not serialized
```

- Daemon layout.json (v1) stores restoreMode, selectedWindow, per-window selected session ID and ui (fontSize, theme), workspace/session flags, tint, context and info, and pane reconstruction data. Stored session IDs remap companion parents and active selection during restore, which assigns fresh runtime IDs.
- Local GUI gui-layout.json (v1, stored next to the daemon socket or token file via QSaveFile with 1 MiB read cap and strict sanitization) remembers window size/position/maximized/fullscreen state, sidebar visibility and width, last preferred multi-panel swarm mode, and per-root swarm mode, custom resized weights, lead panel and hidden panels. On live reconnect it matches by exact root/companion ID; after daemon restart it remaps by workspace/session name and positional fallback.
- Mode 1 still retains recorded startup strings in the in-memory model so a later explicit Mode 2 can execute them. Live statuses, Quick, overlays, scrollback and process memory are deliberately not serialized.
- LayoutStore serializes private temporary-file replacement and deletion, with bounded coalescing and retries. Atomic visibility does not guarantee power-loss durability: POSIX file/directory fsync and Windows explicit FlushFileBuffers are not performed. Daemon layout parsing is capped at 16 MiB and JSON depth 64.

**Source:** [src/mux.cpp](../../src/mux.cpp), [src/platform.cpp](../../src/platform.cpp), [src/layout.cpp](../../src/layout.cpp), [src/layout_store.cpp](../../src/layout_store.cpp), [src/gui/gui_layout_store.hpp](../../src/gui/gui_layout_store.hpp), [src/gui/gui_layout_store.cpp](../../src/gui/gui_layout_store.cpp), [src/gui/qml/Main.qml](../../src/gui/qml/Main.qml)
