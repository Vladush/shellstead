# shellstead architecture atlas

Reviewed 2026-11-16 against prototype 0.5.0.
All four C4 levels are included, with system landscape, dynamic and deployment supporting views.
Class diagrams form C4 level 4; C4 is notation-independent, so the structural views use labelled Mermaid flowcharts.

[Open the offline rendered atlas](atlas.html) · [Remaining work](../remaining-work.md) · [Architecture decisions](../decisions.md) · [Validation evidence](../validation.md)

The diagrams describe implemented code. Conditional Windows/WSL connectivity and unexecuted validation gates are labelled explicitly. A container means an executable or data store, not a Docker container.

## Browse by concern

- [C4 landscape, context, containers and components](c4.md)
- [Code-level class diagrams and persisted data](code.md)
- [Platform deployment](deployment.md)
- [Runtime flows and lifecycles](flows.md)
- [Concurrency, trust, build and verification](runtime.md)

## Diagram catalog

| # | View | Level or purpose |
|---|---|---|
| 01 | [System landscape](rendered/01-system-landscape.svg) | C4 supporting view |
| 02 | [System context](rendered/02-system-context.svg) | C4 level 1 |
| 03 | [Containers and data ownership](rendered/03-containers.svg) | C4 level 2 |
| 04 | [Daemon components](rendered/04-daemon-components.svg) | C4 level 3 |
| 05 | [GUI components](rendered/05-gui-components.svg) | C4 level 3 |
| 06 | [CLI and hook components](rendered/06-control-components.svg) | C4 level 3 |
| 07 | [Domain model and ownership](rendered/07-model-classes.svg) | C4 level 4 / class diagram |
| 08 | [Control transport and event classes](rendered/08-control-classes.svg) | C4 level 4 / class diagram |
| 09 | [PTY abstraction and terminal state](rendered/09-pty-classes.svg) | C4 level 4 / class diagram |
| 10 | [GUI, surface and renderer classes](rendered/10-gui-classes.svg) | C4 level 4 / class diagram |
| 11 | [Linux deployment](rendered/11-linux-deployment.svg) | C4 deployment |
| 12 | [Windows and optional WSL bridge](rendered/12-windows-deployment.svg) | C4 deployment |
| 13 | [macOS deployment](rendered/13-macos-deployment.svg) | C4 deployment |
| 14 | [Startup and restore selection](rendered/14-startup-and-restore.svg) | C4 dynamic / startup flow |
| 15 | [Keyboard and output round trip](rendered/15-keyboard-roundtrip.svg) | C4 dynamic / sequence |
| 16 | [Damage capture and GPU rendering](rendered/16-damage-and-render.svg) | C4 dynamic / sequence |
| 17 | [Blocking prompt and cancellation](rendered/17-blocking-dialog.svg) | C4 dynamic / sequence |
| 18 | [Overlay lifetime and underlying pane](rendered/18-overlay-lifecycle.svg) | State diagram |
| 19 | [Independent event cursors](rendered/19-event-polling.svg) | C4 dynamic / sequence |
| 20 | [Live daemon reconnect](rendered/20-live-reconnect.svg) | C4 dynamic / sequence |
| 21 | [Daemon concurrency and locks](rendered/21-daemon-concurrency.svg) | Concurrency view |
| 22 | [GUI thread and render thread boundaries](rendered/22-gui-concurrency.svg) | Concurrency view |
| 23 | [Agent lifecycle to sidebar status](rendered/23-agent-hook-flow.svg) | C4 dynamic / sequence |
| 24 | [OpenCode status precedence](rendered/24-agent-status-reducer.svg) | State derivation flow |
| 25 | [PTY lifetime](rendered/25-pty-lifecycle.svg) | State diagram |
| 26 | [Session surfaces and view-only dashboard](rendered/26-surface-selection.svg) | UI and ownership flow |
| 27 | [Local control trust boundary](rendered/27-trust-boundaries.svg) | Security and data-flow view |
| 28 | [Build targets and dependencies](rendered/28-build-graph.svg) | Build architecture |
| 29 | [Validation coverage and pending gates](rendered/29-validation-topology.svg) | Verification architecture |
| 30 | [Persisted layout schema](rendered/30-layout-schema.svg) | Data model / class diagram |
| 31 | [Explicit daemon shutdown](rendered/31-daemon-shutdown.svg) | C4 dynamic / sequence |
| 32 | [Endpoint resolution and framing](rendered/32-endpoint-resolution.svg) | Control flow |

## Ownership invariants

- The daemon owns every PTY and Ghostty terminal. A GUI exit cannot destroy a session.
- A companion is a session with a parent ID; primary, split, scratch, Quick and overlay are distinct PTY surfaces.
- Snapshot damage and event cursors are per reader. Reads do not consume another reader's state.
- Overlay jobs own separate processes. Closing an overlay reveals the continuing underlying terminal.
- Viewer leases control UI availability; they are not per-pane authorization boundaries.
- Live restore requires a living daemon. Disk layout restore starts new processes.

## Rebuild and review

Edit diagrams/*.mmd and diagrams/catalog.json; regenerate SVGs and documents using
[the documentation toolchain](../../tools/diagrams/README.md). --check verifies hashes,
source references, generated content and local Markdown links. Rendered SVGs and this HTML atlas
require no Mermaid installation or network connection to view.

## Reference

[The official C4 diagram taxonomy](https://c4model.com/diagrams) defines the four static
levels and landscape/dynamic/deployment supporting views. All architecture content here
was derived from this repository; C4 examples were not copied.
