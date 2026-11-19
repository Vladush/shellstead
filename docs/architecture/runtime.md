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
    workers["8 control workers | parse, dispatch and transfer deferred replies"]
    tick["Main thread | tick every 20 ms"]
    model["Model mutex | tree, jobs, leases and layout"]
    future["Deferred monitor | max 64, fair nonblocking replies"]
    layout["LayoutStore mutex | coalesced immutable operations"]
    disk["One layout worker | writes, clears and bounded-backoff retries"]
    retirement["Retirement workers | four, live and outstanding admission bounded"]
    files["Two file workers | max eight queued, active or unread results"]
    operations["Four pane operation workers | max 64 tasks, ordered pane claims"]
    creations["Two creation workers | max 16 process creation tasks"]
    probes["Two file operation workers | max eight config/image tasks"]
    pending["Pending child commands | max 64, deferred replies polled by tick"]
    subgraph pane["Per PtySession"]
        reader["PTY output reader"]
        vt["VT mutex | Ghostty state and revisioned rows"]
        input["Input queue | queue mutex, max 4 MiB"]
        writer["Input writer thread | bounded platform writes"]
        exit["Atomic ExitState | separate process waiter"]
    end
    acceptor --> queue --> workers
    workers --> model
    model -->|"Reserve capacity and copy launches"| creations
    creations -->|"Stage outside lock, revalidate and commit under lock"| model
    creations -->|"Clean rollback then complete reservation fence"| retirement
    model -->|"Reserve target and image slot, return deferred reply"| probes
    probes -->|"Read or probe off-lock, validate target before commit"| model
    model -->|"Explicit target still being created"| pending
    pending -->|"Replay at commit before later updates"| model
    tick --> model
    model -->|"Enqueue snapshot / clear; no disk wait"| layout --> disk
    model -->|"Copied path, generation and cancellation ticket"| files
    files -->|"Tick consumes results and validates reservation"| model
    model -->|"Copied metadata, arguments and pane leases"| operations
    operations -->|"frame / text / resize / encoding / theme"| vt
    operations -->|"write_input"| input --> writer
    model -->|"Deferred reply, release model lock"| future
    reader -->|"VT feed"| vt
    vt -->|"Terminal reply callback enqueues only"| input
    reader -.->|"Output independent of exit"| exit
    model -->|"Detached-owner futures fence close"| retirement
    operations -->|"Last lease release may enqueue cleanup"| retirement
    retirement -->|"Cancel input before join, stop and reap"| pane
    exit -->|"Observed by tick"| model
```

- A worker transfers deferred connections to the completion monitor and resumes ordinary requests. The input writer releases its queue mutex before platform writes.
- The output callback only locks the VT mutex; the exit callback updates atomic ExitState. Neither needs the model mutex.
- All runtime process creation, live-pane VT/platform work, persistence, file reads/probes and final cleanup run outside the model mutex. Pure targeting, schema/model validation and metadata copies remain under it. See validation.md for test coverage and remaining native/hardware gates.
- PaneOperations admits at most 64 queued/active tasks on four workers, preserving request order on every pane key. Strong operation leases extend detached-owner close futures through actual final cleanup.
- Snapshot metadata and membership are copied at admission. Frame capture happens later with independent viewer cursors, outside the model lock; this is not a simultaneous snapshot of all PTY output.
- Two creation workers admit 16 process tasks; a separate two-worker executor admits eight config/image tasks. Reservations pin destinations and capacity, reject stale results, and keep close/move replies behind cleanup. Config input is a regular file capped at 64 KiB and depth 16. Up to 64 early child requests replay at publication.

**Source:** [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/mux.cpp](../../src/mux.cpp), [src/pty_session.cpp](../../src/pty_session.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/pty_windows.cpp](../../src/pty_windows.cpp), [src/layout_store.cpp](../../src/layout_store.cpp), [src/retirement.cpp](../../src/retirement.cpp), [src/overlay_file_reader.cpp](../../src/overlay_file_reader.cpp), [src/pane_operations.cpp](../../src/pane_operations.cpp), [src/creation_queue.cpp](../../src/creation_queue.cpp)

## 22. GUI thread and render thread boundaries

**Concurrency view**

The GUI thread handles QML and input; Bridge's worker performs socket I/O; Qt's render thread owns QRhi resources.

[Editable Mermaid](diagrams/22-gui-concurrency.mmd) · [Rendered SVG](rendered/22-gui-concurrency.svg)

```mermaid
flowchart TD
    subgraph ui["Qt GUI thread"]
        qml["QML controls and input events"]
        item["TerminalItem | merged frame cache"]
        apply["Bridge::apply | epoch and subscription checks"]
        cache["Referenced owned panes | 32 entries / 16 MiB encoded"]
    end
    subgraph network["Bridge worker thread"]
        commands["Command queue | max 256, mutex"]
        rpc["Cancellable RPC | version, attach, command and snapshot"]
        delivery["One pending GUI invocation | wait for consumption"]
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
    rpc --> delivery -->|"Queued invocation"| apply
    apply -->|"Ack, then capture again"| delivery
    apply --> cache --> item
    apply --> item
    apply --> qml
    item -->|"request update"| sync
    sync --> gpu
```

- There is no daemon-to-GUI callback socket. The GUI polls commands/snapshots and posts results through queued Qt invocations.
- The command queue is capped at 256 and each snapshot requests at most 32 surface frames, rotating fairly through larger subscription sets. Only one GUI invocation is pending across snapshots, command results and errors.
- Qt may choose a different render-loop implementation on a platform; the code follows QQuickRhiItem's synchronization contract rather than assuming concurrent access is safe.
- Bridge retains frames only for subscribed panes still present in authoritative metadata. Unsubscribe, close and attach epochs retire caches; eviction resets the frame cursor. Retention is capped at 32 entries and 16 MiB of compact encoded frame data, not total Qt heap or GPU memory. Oversized frames are delivered but not retained.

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

    files[("Explicitly requested local overlay files")]
    web["Optional WebEngine view | HTTP / HTTPS content"]
    mux -->|"Authenticated file path, bounded text read"| files
    gui -->|"Optional HTML / URL presentation"| web
    web -.->|"No JS-to-daemon bridge; local file access denied"| files
    network["Web network origins"] --> web
```

- The token is 32 random bytes encoded as hex and recreated on daemon launch. TCP is plaintext loopback, not TLS or a remote-access service.
- Read access to the token grants broad terminal control. Hook environment IDs and GUI viewer leases route requests; they are not per-pane authorization boundaries.
- All clients under the same user remain in the same trust domain. Hardening, sustained hostile-frame testing and native ACL checks are open validation work.
- Optional WebEngine overlays (loaded at startup via the optional shellstead-webengine plugin) have no JavaScript bridge to daemon control. Local file access, file dialogs, clipboard access and new-window requests are denied. Native image/text overlay paths are read only when supplied by an authenticated local control request.

**Source:** [src/platform.cpp](../../src/platform.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/windows_util.hpp](../../src/windows_util.hpp), [hooks/emit.py](../../hooks/emit.py), [README.md](../../README.md), [src/gui/qml/WebOverlay.qml](../../src/gui/qml/WebOverlay.qml), [src/gui/webengine_module.cpp](../../src/gui/webengine_module.cpp), [src/mux.cpp](../../src/mux.cpp)

## 28. Build targets and dependencies

**Build architecture**

CMake builds two core libraries, the mux library, four executables, and an optional standalone WebEngine startup plugin. Only the GUI and GUI test driver link Qt; Chromium/WebEngine is never linked into the base GUI binary.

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
    qt["Qt 6.8+ | Quick, Widgets, DBus (Linux), GuiPrivate, ShaderTools"]
    gui["shellstead | optional GUI"]
    registry["protocol/commands.json"] --> generator["Python build-time generator"]
    generator --> schema["Compiled registry and strict validation"]
    schema --> mux
    schema --> ctl
    webengine["shellstead-webengine | optional startup plugin"] -.->|"Loaded at startup if installed; distro Qt WebEngine at runtime"| gui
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

- Ghostty, nlohmann/json and CLI11 are fetched at immutable commit pins; the repository does not vendor their source or the Qt SDK.
- The project uses nlohmann/json and CLI11, not the handoff's glaze starter. Real Ghostty headers replace the invented starter C ABI.
- Optional HTML/URL overlay support builds as a separate startup-loaded Qt plugin module (shellstead-webengine.so + WebOverlay.qml) packaged into shellstead-webengine on Linux, keeping the base shellstead binary and package Chromium-free.
- The optional documentation toolchain is separate from the terminal build.

**Source:** [CMakeLists.txt](../../CMakeLists.txt), [docs/dependencies.md](../../docs/dependencies.md), [protocol/commands.json](../../protocol/commands.json), [scripts/generate_schema.py](../../scripts/generate_schema.py), [src/mcp_server.cpp](../../src/mcp_server.cpp), [src/cli_registry.cpp](../../src/cli_registry.cpp), [src/gui/webengine_plugin.hpp](../../src/gui/webengine_plugin.hpp), [src/gui/webengine_plugin.cpp](../../src/gui/webengine_plugin.cpp), [src/gui/webengine_module.cpp](../../src/gui/webengine_module.cpp)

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
    gpu["Xvfb SwiftShader & KDE Wayland/XWayland 120 Hz | Linux"]
    core["Linux suites | headless 30/30, GUI 33/33"]
    sanitizer["Sanitizers | ASan+UBSan/LSan 33/33; TSan 32/32 (portal-shortcut excl.)"]
    stress["Mixed stress | 50 and 1,000 rounds, FD/thread/child recovery"]
    validation["Concurrent schema validation | predicates and bounded regex cache"]
    stages["Manual frame benchmark | VT feed, capture, JSON encode/decode"]
    reliability["Reliability regressions | restore, storage, UTF-8 and serialization"]
    creation["Creation regressions | rollback, close/move, saturation and startup requests"]
    snapshot["Snapshot cursors | legacy compatibility and independent viewers"]
    cache["Qt bridge | stalled delivery, epochs, 500-pane churn, cache limits"]
    native["Pending | native Windows and macOS"]
    parity["Pending | native platforms and real agents"]
    perf["120 Hz single-pane budget met; 16-pane ~37-38 swaps/s; extended soak pending"]
    fixtures --> core
    integration --> real --> core
    validation --> fixtures
    stress --> integration
    core --> sanitizer
    real --> stages
    stages -.-> perf
    reliability --> integration
    creation --> real
    snapshot --> real
    cache --> guiTest
    hooks --> integration
    guiTest --> integration
    guiTest --> gpu
    core -.->|"Next validation gate"| native
    native -.-> parity
    native -.-> perf
```

- Recorded Linux CTest results are 30/30 headless and 33/33 GUI-build tests on standard, Release and ASan+UBSan/LSan builds; TSan passed 32/32 excluding portal-shortcut, which reports a race in external Qt/D-Bus code. Project C++ is instrumented; separately built Zig/Ghostty and Qt libraries are not. The 2026-11-16 review reran Release CTest, 29 production clang-tidy units and Xvfb GUI smoke with WebEngine off, not sanitizers or hardware benchmarks.
- Windows cross-linking is earlier evidence only. Native Windows/macOS runtimes, standalone non-XWayland X11 and real coding-agent applications have not been exercised; native AF_UNIX and authenticated TCP were exercised locally.
- The GitHub Actions matrix exists in .github/workflows/ci.yml and runs clang-tidy Core Guidelines checks on Linux; remote CI has not run across platforms. See validation.md for exact test evidence and limits.
- Reliability tests cover layout validation, writer races/recovery, late spawn rollback, bounded UTF-8 file reads, forced serialization failures, blocked input cancellation, independent shell/foreground exit, retirement ordering and mixed blocking waits.
- Creation and snapshot suites cover staged spawn/rollback, close/move/shutdown races, snapshot metadata cursors, compact run-length frames, Ghostty/QVariant parity, GlyphAtlas LRU eviction, concurrent schema validation and PortalShortcut/QLockFile arbitration.
- Mixed resource stress tests (50-round and 1,000-round sequential Release runs) verify exact quiescent FD/thread/child recovery on Linux. Release KDE Wayland/XWayland GPU measurements establish a 120 Hz single-pane swap budget (117.3/119.0 swaps/s), while 16 simultaneously scrolling Dashboard panes sustain 37.0/38.0 swaps/s with ~1.16 ms median control RPC; extended soaks remain open.
- Passing fixtures do not cover every failure path. The 2026-11-16 review reproduced PTY backpressure failure, persisted-string validation drift, unbounded RPC connect, hidden picker selection and toolbar overflow; these remain open in remaining-work.md.

**Source:** [tests/event_ring.cpp](../../tests/event_ring.cpp), [tests/cli_wire.py](../../tests/cli_wire.py), [tests/integration.py](../../tests/integration.py), [tests/mux_integration.py](../../tests/mux_integration.py), [tests/hooks_test.py](../../tests/hooks_test.py), [tests/gui_smoke.py](../../tests/gui_smoke.py), [tests/launcher_smoke.py](../../tests/launcher_smoke.py), [.github/workflows/ci.yml](../../.github/workflows/ci.yml), [tests/conformance_test.py](../../tests/conformance_test.py), [tests/mcp_test.py](../../tests/mcp_test.py), [tests/layout_test.cpp](../../tests/layout_test.cpp), [tests/layout_store_test.cpp](../../tests/layout_store_test.cpp), [tests/mux_restore_test.cpp](../../tests/mux_restore_test.cpp), [tests/persistence_integration.py](../../tests/persistence_integration.py), [tests/overlay_text_test.cpp](../../tests/overlay_text_test.cpp), [tests/ipc_serialization_test.cpp](../../tests/ipc_serialization_test.cpp), [tests/overlay_integration.py](../../tests/overlay_integration.py), [tests/pty_lifecycle_test.cpp](../../tests/pty_lifecycle_test.cpp), [tests/retirement_test.cpp](../../tests/retirement_test.cpp), [tests/lifecycle_integration.py](../../tests/lifecycle_integration.py), [tests/ipc_deferred_test.cpp](../../tests/ipc_deferred_test.cpp), [tests/wait_integration.py](../../tests/wait_integration.py), [tests/mux_creation_test.cpp](../../tests/mux_creation_test.cpp), [tests/mux_snapshot_test.cpp](../../tests/mux_snapshot_test.cpp), [tests/gui_bridge_test.cpp](../../tests/gui_bridge_test.cpp), [tests/glyph_atlas_test.cpp](../../tests/glyph_atlas_test.cpp), [tests/protocol_validation_test.cpp](../../tests/protocol_validation_test.cpp), [tests/stress_integration.py](../../tests/stress_integration.py), [tests/frame_benchmark.cpp](../../tests/frame_benchmark.cpp)
