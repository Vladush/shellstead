# Concurrency, trust, build and verification

[Atlas index](README.md) · [Offline rendered atlas](atlas.html)

Generated from the reviewed diagram sources and catalog. Solid relationships describe current code;
dashed relationships are qualified reference, conditional or planned links, as labelled.

## 21. Daemon concurrency and locks

**Concurrency view**

The daemon uses a bounded socket worker pool plus per-pane I/O threads. Model mutation and frame selection are serialized by a single mutex.

[Editable Mermaid](diagrams/21-daemon-concurrency.mmd) · [Rendered SVG](rendered/21-daemon-concurrency.svg)

```mermaid
flowchart TD
    acceptor["Accept thread | poll listeners"]
    queue["Pending connections | max 64, server mutex"]
    workers["8 control workers | parse, dispatch or wait"]
    tick["Main thread | tick every 20 ms"]
    model["Model mutex | tree, jobs, leases and layout"]
    future["Job future | worker polls socket every 50 ms"]
    subgraph pane["Per PtySession"]
        reader["PTY output reader"]
        vt["VT mutex | Ghostty state and revisioned rows"]
        input["Input queue | queue mutex, max 4 MiB"]
        writer["Input writer thread | bounded platform writes"]
        exit["Atomic ExitState | reader or Windows waiter"]
    end
    acceptor --> queue --> workers
    workers --> model
    tick --> model
    model -->|"frame / text / resize / encoding"| vt
    model -->|"write_input"| input --> writer
    model -->|"Deferred reply, release model lock"| future
    reader -->|"VT feed"| vt
    vt -->|"Terminal reply callback enqueues only"| input
    reader -->|"POSIX reap"| exit
    exit -->|"Observed by tick"| model
```

- A worker releases the model mutex before waiting on ControlReply.completion. The input writer releases the queue mutex before platform writes.
- The output callback only locks the VT mutex; the exit callback updates atomic ExitState. Neither needs the model mutex.
- Model operations currently include spawn, stop and layout I/O while holding the model mutex. This is a measurable responsiveness risk, not a lock-free snapshot architecture.

**Source:** [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/mux.cpp](../../src/mux.cpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp)

## 22. GUI thread and render thread boundaries

**Concurrency view**

The GUI thread handles QML and input; Bridge's worker performs socket I/O; Qt's render thread owns QRhi resources.

[Editable Mermaid](diagrams/22-gui-concurrency.mmd) · [Rendered SVG](rendered/22-gui-concurrency.svg)

```mermaid
flowchart TD
    subgraph ui["Qt GUI thread"]
        qml["QML controls and input events"]
        item["TerminalItem | merged frame cache"]
        apply["Bridge::apply | properties and queued signals"]
    end
    subgraph network["Bridge worker thread"]
        commands["Command queue | max 256, mutex"]
        rpc["Synchronous RPC | attach, command and snapshot"]
        capture["Capture target | 8333 microseconds"]
    end
    subgraph render["Qt rendering boundary"]
        sync["synchronize | Qt protects GUI item state"]
        gpu["TerminalRenderer | atlas, row buffers and QRhi"]
    end
    daemon["Daemon control endpoint"]
    qml --> commands
    item -->|"Key / paste / resize"| commands
    commands --> rpc
    capture --> rpc
    rpc <-->|"NDJSON"| daemon
    rpc -->|"Queued invocation"| apply
    apply --> item
    apply --> qml
    item -->|"request update"| sync
    sync --> gpu
```

- There is no daemon-to-GUI callback socket. The GUI polls commands/snapshots and posts results through queued Qt invocations.
- The command queue is capped at 256 and each snapshot requests at most 32 surface frames. The GUI cache is per pane; long-running cache retirement needs profiling.
- Qt may choose a different render-loop implementation on a platform; the code follows QQuickRhiItem's synchronization contract rather than assuming concurrent access is safe.

**Source:** [src/gui/bridge.cpp](../../src/gui/bridge.cpp), [src/gui/terminal_item.cpp](../../src/gui/terminal_item.cpp), [src/gui/terminal_renderer.cpp](../../src/gui/terminal_renderer.cpp)

## 26. Session surfaces and view-only dashboard

**UI and ownership flow**

Presentation chooses among existing pane owners. Scratch and overlays cover surfaces without replacing their underlying PTYs.

[Editable Mermaid](diagrams/26-surface-selection.mmd) · [Rendered SVG](rendered/26-surface-selection.svg)

```mermaid
flowchart TD
    selection["Selected root session or companion"]
    scratch{"Scratch visible?"}
    split{"Split visible?"}
    scratchView["Scratch surface | primary and split keep running"]
    primary["Primary surface"]
    pair["Primary and split | selected axis and ratio"]
    overlay["Overlay layer | own PTY per scope"]
    normal["Interactive session view"]
    dashboard["Dashboard | first 9 root sessions, scaled read-only views"]
    quick["Quick window | one retained daemon-wide PTY"]
    selection --> scratch
    scratch -->|"Yes"| scratchView --> overlay
    scratch -->|"No"| split
    split -->|"No"| primary --> overlay
    split -->|"Yes"| pair --> overlay
    overlay --> normal
    normal -.->|"Alternate presentation, no input or PTY resize"| dashboard
    quick -.->|"Independent floating window"| normal
```

- The stored axis vertical produces side-by-side panes; horizontal produces top-and-bottom panes in SessionView.qml.
- Only one split exists per session. A companion is another session linked by parent ID, not an additional pane of the parent.
- Quick is one daemon-wide PTY displayed for the selected owning logical window. Multiple viewers attached to the same logical window are not independent isolated sessions.

**Source:** [src/mux.cpp](../../src/mux.cpp), [src/gui/qml/SessionView.qml](../../src/gui/qml/SessionView.qml), [src/gui/qml/Main.qml](../../src/gui/qml/Main.qml), [src/gui/bridge.cpp](../../src/gui/bridge.cpp)

## 27. Local control trust boundary

**Security and data-flow view**

Control belongs to the OS user. Private endpoint files protect the Unix transport; an explicit token protects the optional loopback transport.

[Editable Mermaid](diagrams/27-trust-boundaries.mmd) · [Rendered SVG](rendered/27-trust-boundaries.svg)

```mermaid
flowchart TD
    subgraph account["OS user account | Trust boundary"]
        gui["GUI client"]
        cli["CLI / local agent"]
        unix["AF_UNIX endpoint | ownership lock, private socket permissions"]
        token[("Token file | private access, per launch")]
        tcp["Optional 127.0.0.1 listener | token check"]
        server["ControlServer | frame caps and read deadline"]
        mux["MuxState | terminal control authority"]
        shells["Owned PTYs and terminal contents"]
        gui --> unix
        cli --> unix
        cli -->|"Reads token"| token
        cli -->|"NDJSON plus token"| tcp
        unix --> server
        tcp --> server
        server --> mux
        mux --> shells
    end
    external["Other user / guest environment"]
    external -.->|"No general remote listener, TCP requires reachability and token"| tcp
```

- The token is 32 random bytes encoded as hex and recreated on daemon launch. TCP is plaintext loopback, not TLS or a remote-access service.
- Read access to the token grants broad terminal control. Hook environment IDs and GUI viewer leases route requests; they are not per-pane authorization boundaries.
- All clients under the same user remain in the same trust domain. Hardening, sustained hostile-frame testing and native ACL checks are open validation work.

**Source:** [src/platform.cpp](../../src/platform.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/windows_util.hpp](../../src/windows_util.hpp), [hooks/emit.py](../../hooks/emit.py), [docs/compatibility.md](../../docs/compatibility.md)

## 28. Build targets and dependencies

**Build architecture**

CMake builds two core libraries, the mux library and four executables. Only the GUI and GUI test driver link Qt.

[Editable Mermaid](diagrams/28-build-graph.mmd) · [Rendered SVG](rendered/28-build-graph.svg)

```mermaid
flowchart TD
    json["nlohmann/json | pinned headers"]
    cli11["CLI11 | pinned headers"]
    ghostty["ghostty-vt-static | pinned Zig build"]
    control["shellstead_control | platform and IPC"]
    pty["shellstead_pty | VT, frames, input and platform PTY"]
    mux["shellstead_mux | domain model and jobs"]
    ctl["shellsteadctl"]
    headless["shellstead-headless | original M1 host"]
    daemon["shellstead-muxd"]
    qt["Qt 6.8+ | Quick, GuiPrivate, ShaderTools"]
    gui["shellstead | optional GUI"]
    json --> control
    json --> pty
    ghostty --> pty
    control --> mux
    pty --> mux
    control --> ctl
    cli11 --> ctl
    control --> headless
    pty --> headless
    mux --> daemon
    cli11 --> daemon
    cli11 --> headless
    control --> gui
    qt --> gui
    cli11 --> gui
```

- Ghostty, nlohmann/json and CLI11 are fetched at immutable commit pins; the archive does not vendor their source or the Qt SDK.
- The project uses nlohmann/json and CLI11, not the handoff's glaze starter. Real Ghostty headers replace the invented starter C ABI.
- The optional documentation toolchain is separate from the terminal build.

**Source:** [CMakeLists.txt](../../CMakeLists.txt), [docs/dependencies.md](../../docs/dependencies.md)

## 29. Validation coverage and pending gates

**Verification architecture**

Tests combine isolated fixtures with real daemon, CLI, PTY and GUI execution. Planned native-platform gates are drawn separately.

[Editable Mermaid](diagrams/29-validation-topology.mmd) · [Rendered SVG](rendered/29-validation-topology.svg)

```mermaid
flowchart TD
    fixtures["Unit and wire fixtures | event ring and CLI request schemas"]
    integration["Python integration | real CLI and daemon"]
    guiTest["Qt GUI driver and launcher smoke"]
    hooks["Isolated hook installer / Node event fixtures"]
    real["Actual PTYs and Ghostty state"]
    gpu["Xvfb / SwiftShader QRhi | Linux"]
    core["Recorded core suites | release 5/5, ASan + UBSan 5/5"]
    native["Pending | native Windows and macOS"]
    parity["Pending | upstream differential and real agents"]
    perf["Pending | hardware performance, accessibility and soak"]
    fixtures --> core
    integration --> real --> core
    hooks --> integration
    guiTest --> integration
    guiTest --> gpu
    core -.->|"Next validation gate"| native
    native -.-> parity
    native -.-> perf
```

- The recorded Linux release and ASan/UBSan suites passed 5/5. GUI controls, daemon launch and live reconnect were exercised separately under Xvfb/SwiftShader.
- Windows cross-linking verifies translation and linking only. Native Windows/macOS runtime, real agent applications, AF_UNIX in this runner and full upstream differential parity were not exercised.
- The GitHub Actions matrix exists but has not been run remotely. See validation.md for the precise evidence and limitations.

**Source:** [tests/event_ring.cpp](../../tests/event_ring.cpp), [tests/cli_wire.py](../../tests/cli_wire.py), [tests/integration.py](../../tests/integration.py), [tests/mux_integration.py](../../tests/mux_integration.py), [tests/hooks_test.py](../../tests/hooks_test.py), [tests/gui_smoke.py](../../tests/gui_smoke.py), [tests/launcher_smoke.py](../../tests/launcher_smoke.py), [.github/workflows/ci.yml](../../.github/workflows/ci.yml)
