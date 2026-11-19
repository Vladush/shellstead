# Platform deployment

[Atlas index](README.md) · [Offline rendered atlas](atlas.html)

Generated from the reviewed diagram sources and catalog. Solid relationships describe current code;
dashed relationships are qualified reference, conditional or planned links, as labelled.

## 11. Linux deployment

**C4 deployment**

Linux runs separate GUI, daemon and CLI processes under one user. Debian/Ubuntu and source builds are primary targets; other distributions can use the same build.

[Editable Mermaid](diagrams/11-linux-deployment.mmd) · [Rendered SVG](rendered/11-linux-deployment.svg)

```mermaid
flowchart TD
    subgraph linux["Linux workstation | User account"]
        subgraph ui["Desktop session"]
            gui["shellstead | Qt Quick / QRhi process"]
            display["X11 or Wayland compositor | Vulkan / OpenGL & GlobalShortcuts portal"]
        end
        mux["shellstead-muxd | Detached process"]
        ctl["shellsteadctl | Short-lived process"]
        children["Shells and applications | forkpty children"]
        state[("User-owned state directory | Socket, layout, lock, readiness, token")]
        gui -->|"Qt windows and GPU commands"| display
        gui -->|"AF_UNIX, optional explicit loopback TCP"| mux
        ctl -->|"AF_UNIX, optional explicit loopback TCP"| mux
        mux -->|"PTY master"| children
        mux -->|"Private files"| state
        gui -->|"Launch or reconnect"| mux
    end
```

- The Linux packages split the Chromium-free base terminal from the optional shellstead-webengine add-on. Distribution-Qt mode uses system libraries (tested with Qt 6.10.2); external-SDK mode bundles a matching private base Qt runtime. Actual package-manager install/upgrade/remove validation remains open. Source builds require Qt 6.8+ and matching private headers.
- Wayland and XWayland sessions register Ctrl+` through PortalShortcut (org.freedesktop.host.portal.Registry plus org.freedesktop.portal.GlobalShortcuts) and apply XDG_ACTIVATION_TOKEN when activating the Quick Terminal; standalone X11 uses XGrabKey with QLockFile arbitrations across GUI instances. Standalone non-XWayland X11 validation remains open.
- Recorded Linux tests cover native AF_UNIX, authenticated TCP, isolated dbus-run-session portal protocol tests and physical KDE Wayland/XWayland GPU presentation. Live portal permission dialogs and standalone non-XWayland X11 remain open; validation.md separates dated results from current release gates.

**Source:** [CMakeLists.txt](../../CMakeLists.txt), [src/gui/hotkey.cpp](../../src/gui/hotkey.cpp), [src/gui/portal_shortcut.cpp](../../src/gui/portal_shortcut.cpp), [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/platform.cpp](../../src/platform.cpp), [docs/validation.md](../../docs/validation.md)

## 12. Windows and optional WSL bridge

**C4 deployment**

The Windows design uses native AF_UNIX for Windows clients and an optional authenticated IPv4 loopback listener. ConPTY is owned by the daemon.

[Editable Mermaid](diagrams/12-windows-deployment.mmd) · [Rendered SVG](rendered/12-windows-deployment.svg)

```mermaid
flowchart TD
    subgraph win["Windows 11 host | User account"]
        gui["shellstead.exe | Qt Quick, selectable Direct3D backend"]
        ctl["shellsteadctl.exe | Native AF_UNIX client"]
        mux["shellstead-muxd.exe | AF_UNIX and optional 127.0.0.1 listener"]
        conpty["ConPTY and Job Object | Native process ownership"]
        child["cmd.exe / user-selected shell / applications"]
        files[("Private state files | Default under LOCALAPPDATA")]
        gui -->|"AF_UNIX or authenticated local TCP"| mux
        ctl -->|"NDJSON over AF_UNIX"| mux
        mux -->|"Overlapped host pipe I/O"| conpty
        conpty -->|"Pseudo console"| child
        mux -->|"Token, layout, readiness and lock"| files
    end
    subgraph guest["Optional WSL2 guest"]
        wsl["Linux shellsteadctl | TCP token client"]
    end
    wsl -.->|"Conditional localhost reachability, token-authenticated NDJSON"| mux
    wsl -.->|"Read permitted token path through mounted Windows filesystem"| files
```

- Windows core executables have been cross-linked; native Windows/MSVC/Qt/ConPTY runtime validation has not been performed.
- The dashed WSL path is conditional on local networking configuration. A token file alone does not make Win32 loopback reachable from default WSL NAT or Docker networking.
- No listener binds 0.0.0.0. No named-pipe control protocol is implemented here; named pipes are used internally for ConPTY I/O.

**Source:** [src/pty_windows.cpp](../../src/pty_windows.cpp), [src/ipc_server.cpp](../../src/ipc_server.cpp), [src/gui/hotkey.cpp](../../src/gui/hotkey.cpp), [README.md](../../README.md)

## 13. macOS deployment

**C4 deployment**

The macOS topology mirrors Linux process separation, using forkpty, Qt's native windowing and a selectable Metal renderer.

[Editable Mermaid](diagrams/13-macos-deployment.mmd) · [Rendered SVG](rendered/13-macos-deployment.svg)

```mermaid
flowchart TD
    subgraph mac["macOS workstation | User account"]
        gui["shellstead | Qt Quick process"]
        native["Native desktop | Qt platform integration, Metal, Carbon hotkey"]
        mux["shellstead-muxd | Detached process"]
        ctl["shellsteadctl | Short-lived CLI"]
        child["Login-independent interactive shell | forkpty child"]
        files[("User state directory | Socket, layout, lock and readiness")]
        gui -->|"Window, rendering and hotkey APIs"| native
        gui -->|"AF_UNIX NDJSON"| mux
        ctl -->|"AF_UNIX NDJSON"| mux
        mux -->|"PTY input/output and resize"| child
        mux -->|"Atomic layout replacement"| files
        gui -->|"Probe and detached launch"| mux
    end
```

- Carbon hotkey code is present; native macOS build, Metal rendering, IME and hotkey execution remain unverified.
- The current CMake install rule copies executables. A signed/notarized app bundle with deployed Qt frameworks is still release work.

**Source:** [src/pty_posix.cpp](../../src/pty_posix.cpp), [src/gui/main.cpp](../../src/gui/main.cpp), [src/gui/hotkey.cpp](../../src/gui/hotkey.cpp), [CMakeLists.txt](../../CMakeLists.txt), [docs/validation.md](../../docs/validation.md)
