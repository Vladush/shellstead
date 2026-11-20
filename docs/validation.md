# Validation record

This is a dated evidence log. Earlier entries describe their own revisions and
environments; they are not current claims that later implemented features or
measurements are absent. Consult [remaining work](remaining-work.md) for current
open defects and release gates.

## Source review and regression checks — 2026-11-16

Reviewed 0.5.0 at `a06ad8c` on Linux with the local GCC 15 / Qt 6.10.2 builds.
Production code was unchanged by this review and the following documentation pass.

| Check | Result and boundary |
|---|---|
| Release build | `cmake --build build-release --parallel 2`: up to date |
| Release CTest | `ctest --test-dir build-release --output-on-failure --parallel 2`: **33/33 passed** in `21.17 s` with temporary socket access. The initial restricted run failed socket-dependent fixtures; the isolated rerun passed. |
| Fresh static analysis | All **29 Linux production translation units** passed the repository's `.clang-tidy` configuration using `build-gui` compilation commands. This covers the configured checks, not all C++ Core Guidelines or platform branches. |
| Rendered Qt GUI regression | `tests/gui_smoke.py` exercise and reconnect passed against Release daemon/CLI/driver under Xvfb, `QT_QPA_PLATFORM=xcb`, `QSG_RHI_BACKEND=opengl`, `LIBGL_ALWAYS_SOFTWARE=1`, and `--webengine off`. |
| Additional failure-path probes | Temporary real Linux daemons/PTYs and a Qt driver reproduced PTY backpressure failure, an accepted name that prevents layout restore, unbounded RPC connection setup, off-screen picker selection and minimum-width toolbar overflow. See [D01–D05](remaining-work.md#confirmed-open-defects--2026-11-16). These are open defects, not passing regression tests or fixes. |
| Documentation baseline | Architecture generator check passed for 32 diagrams and 7 generated documents, including source/render hashes and local links. Semantic contradictions still required manual source review. |
| Documentation reconciliation | Updated maintained overviews, release gaps and atlas source notes; regenerated and visually checked startup/restore and persisted-layout diagrams. Architecture freshness/hash/link checks, the 93-command schema check, source branding and `git diff --check` passed. |

This review did **not** rerun sanitizers, native Windows/macOS, hardware GPU
benchmarks, packaging install/upgrade or WebEngine runtime checks. Results for
those areas below remain evidence from their recorded dates and environments.
The temporary defect probes are not committed regression tests.

## Control implementation — 2026-11-09

Linux GCC 15.2 / Qt 6.8.3 builds passed with WebEngine enabled and with the GUI
and WebEngine disabled. Verification reused the existing pinned Ghostty VT static
archive; this run did not rebuild that third-party dependency.

| Check | Evidence / boundary |
|---|---|
| Core CTest suite | 10/10: event ring, environment branding, generated references, source branding, 93-command conformance, official MCP SDK, CLI wire, headless integration, mux integration and hooks |
| Native AF_UNIX and authenticated TCP | Both exercised by the unrestricted local integration runner; TCP-only mode was also exercised |
| MCP interoperability | Official Python SDK 2.3.0 in legacy 2025-11-25 and modern 2026-07-28 modes; discovery/cache fields, per-request metadata, schemas, malformed requests, notifications, concurrent requests and cancellation |
| Native UI | Qt/QTest under Xvfb with software OpenGL: keyboard, splits/scratch/Quick, dialogs, font size, terminal theme colors, HUD, text/Markdown/image overlays, inline HTML and a URL served by a local HTTP fixture |
| Live GUI ownership | Reconnect preserves shell identity/state and output; launcher and native logical-window closure exercised |
| Agent provisioning | All four requested destinations, MCP configuration where supported, generated skill resources, idempotence, malformed-config preflight and edited-skill preservation in temporary home directories |
| Architecture and skill | All 32 diagrams rendered; generated docs, hashes, local links and skill frontmatter validated |
| Contention observation | Version telemetry exposes dispatch count, cumulative/max model-lock wait and maximum dispatch hold time. One virtual-machine run measured 0.28 ms median / 0.82 ms max concurrent read latency, 0.072 ms max mutex wait and 212 ms max dispatch hold. These are observations, not performance budgets or hardware/GPU evidence. |

Native Windows/macOS execution, physical Wayland/X11 focus/hotkey behavior, native
desktop notification delivery and actual agent application versions remain unverified.
The CI workflow installs the official SDK test dependencies, but this run did not
execute remote CI. These results do not close terminal interaction, accessibility,
soak, sanitizer or hardware performance release gates.

Reproduce core checks with `python -m pip install -r tests/requirements.txt`, configure
CMake using that Python interpreter, build, then run `ctest --test-dir build --output-on-failure`.
Enable optional HTML/URL support with `SHELLSTEAD_BUILD_GUI=ON` and
`SHELLSTEAD_WEBENGINE=ON` plus matching Qt WebEngine Quick components. GUI validation
uses `tests/gui_smoke.py` and `tests/launcher_smoke.py` under a display or Xvfb.

## Earlier milestone baseline — 2026-11-07

Executed 2026-11-07. This is a source prototype, not a production release.
Compilation, emulated graphics execution, and native platform validation are
reported separately. The table describes the tests actually run in this workspace.

| Check | Result / boundary |
|---|---|
| Linux C++23 build | PASS: GCC 14.2, CMake 4.4.4, Ninja 1.13.2, Zig 0.17.1; pinned real Ghostty VT |
| Native Qt build | PASS: Qt 6.8.3, private QRhi headers, baked shaders; X11 hotkey implementation compiled |
| Core CTest suite | PASS: 5/5 — event ring, independent CLI wire fixtures, original headless integration, mux integration, hooks |
| ASan + UBSan | PASS: 5/5 core tests, detect_leaks=0; C++ instrumented, Ghostty Zig library not instrumented |
| Actual GUI controls | PASS: Qt keyboard events, splits, scratch, floating Quick Terminal, fuzzy picker click, prompt input/click, Escape, dashboard |
| QRhi rendering | PASS: Vulkan through SwiftShader under Xvfb; terminal and nine-session screenshots visually inspected |
| Actual GUI launcher | PASS: shellstead auto-started its detached daemon and reopened against the same live shell |
| GUI restart/live shell | PASS: separate GUI processes retained session ID, shell PID, shell-local variable and output emitted while no GUI was running |
| Agent hooks | PASS: preservation/idempotence/backups, malformed-config preflight, real emitter→CLI→daemon and Node event fixtures; real agent applications not run |
| Windows x86-64 core | PASS: ten current translation units cross-compiled with Zig C++; shellsteadctl.exe and shellstead-muxd.exe linked with real Windows Ghostty static library |
| Native Windows / MSVC / Direct3D / hotkey runtime | NOT RUN: no Windows machine; cross-linking does not validate ConPTY runtime, native SDK or Qt Windows integration |
| Native macOS / Metal / Carbon runtime | NOT RUN: no macOS machine |
| AF_UNIX runtime | NOT RUN: runner prohibits AF_UNIX stream socket creation (EPERM); authenticated TCP-only tests selected explicitly |
| Global hotkey interaction, IME, physical HiDPI | NOT RUN; implementations/Qt integration require native desktop validation |
| Initial protocol coverage | 13 independent wire fixtures covered a subset; superseded by the registry-driven conformance suite above |
| Three-platform CI workflow | PROVIDED, not executed remotely |
| 120 FPS / latency / hardware GPU performance | NOT MEASURED; capture timer targets 120 Hz, presentation in this run was 60 Hz software Vulkan |

The GUI driver uses real QML components and `QTest` input events, not fake terminal
screens. It checks that an unrelated agent-status update does not erase an unfinished
prompt. Dashboard rendering is read-only and fits existing grids. A separate launcher
smoke script exercises the actual `shellstead` executable's detached daemon launch and
reattach path. See the test files for the assertions rather than treating screenshots
alone as proof of working terminal state.

## Core coverage

* Real shell input/read-back with standalone output matches, UTF-8 paths, ANSI text,
  scrollback, resize under output, process exit and bounded server teardown.
* Authenticated/unauthenticated TCP, fragmented/malformed frames, second-server
  ownership refusal, independent cursor readers, filters, pagination and ring expiry.
* Independent primary/split/scratch/quick buffers and stable retained surface IDs.
* Separate companion status, workspace creation, overlay exit-code forwarding,
  preservation of the underlying shell, pending socket disconnect cancellation,
  UI lease checks, prompt cancellation after the last viewer leaves, and parent-close
  cleanup of companion overlays.
* Ghostty damaged rows, full first snapshot for an independent viewer, true-color
  cells and wide Unicode, application cursor encoding, bracketed paste framing.
* Mode 1 layout reconstruction and Mode 2 replay of recorded startup commands;
  Mode 3 keeps live process/VT owners through client detachment.
* Installer config preservation, restrictive permissions, unchanged second install,
  timestamped backups, rejection before any write for malformed config, and status
  adapter event ordering. Test homes are temporary; user agent configs are untouched.

## Layout, storage, and failure recovery — 2026-11-10

The Linux headless suite adds seven tests for whole-layout validation,
serialized save/clear/retry behavior, rollback after an actual child spawn,
real-daemon storage failures, bounded UTF-8 overlay files, forced response
serialization failures, and followed-file recovery. The new daemon fixtures pass
through AF_UNIX and explicitly authenticated TCP. This does not add
Windows/macOS, GUI or sanitizer runtime evidence.

## PTY lifecycle and deferred IPC — 2026-11-11

Five additional regression targets cover deterministic input cancellation and
process identity, ordered retirement and bounded admission, real close/replacement
paths, deferred socket saturation/slow readers/races, and actual mixed daemon
waits with overload cleanup. Both real-daemon fixtures pass through AF_UNIX and
authenticated TCP. Linux identity assertions deliberately skip other platforms
instead of claiming native coverage.

## Asynchronous overlay files — 2026-11-11

`overlay-async` exercises bounded reader admission and completion ownership,
initial-open failure/rollback, cancellation, gated initial/follow reads, independent
control and wait expiry, unrelated process completion, stale results after
close/replacement/session removal, and shutdown outside the model lock. It also
queries a process overlay result immediately after close without an intervening
tick, covering a race found by the existing mux integration suite. The existing
file-follow fixture exercises the real daemon on AF_UNIX and authenticated TCP.
The final Linux headless suite passed **23/23 in 11.18 s**; `overlay-async` passed
in 0.61 s. All 32 diagrams and seven generated documents passed rendering/hash/link
checks, and the 93-command generated registry/reference check passed. Older
validation results above are historical; remaining platform and hardware gates are
tracked in [remaining-work.md](remaining-work.md).

## Pane operation ownership — 2026-11-11

`pane-operations` tests bounded ordered claims, multi-pane FIFO, cancellation,
exception recovery, shutdown and exactly one final cleanup after a detached lease.
`mux-pane-operations` gates capture/resize and exercises session, batch, workspace,
window/Quick, split, scratch and overlay closure, including an already-finishing
job closed through its parent. It checks responsive control and unrelated pane work,
queue saturation, theme/Quick admission rollback, independent viewer cursors,
admission-revision snapshot metadata and shutdown outside the model lock.
The final suite passed **25/25 in 11.51 s**; both explicit TCP wait/lifecycle
fixtures also passed. A small 50-sample post-change probe measured median version /
snapshot latency of **0.274 / 0.505 ms** on AF_UNIX and **0.401 / 0.675 ms** on TCP.

## Reproduce

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSHELLSTEAD_BUILD_GUI=ON \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
python tests/gui_smoke.py --daemon build/shellstead-muxd --cli build/shellsteadctl \
  --driver build/gui-driver --output build/gui-results
python tests/launcher_smoke.py --app build/shellstead --cli build/shellsteadctl \
  --output build/gui-results
```

Use a real graphical session, or Linux Xvfb with an available OpenGL/Vulkan software
driver. The Qt offscreen/software scenegraph does not test QQuickRhiItem rendering.
If AF_UNIX is prohibited, add `-DSHELLSTEAD_TEST_TCP_ONLY=ON` and the explicit
`--tcp-only` switches to the GUI scripts. The local runner used an authenticated Xvfb
TCP display because Unix-domain X sockets were also prohibited.

Sanitizers:

```sh
cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Release \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS_RELEASE=-O1 -g' \
  '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined'
cmake --build build-sanitize --parallel 2
ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build-sanitize --output-on-failure
```

At this earlier baseline, LeakSanitizer was disabled because the runner could not
support its process inspection; that execution was not a leak-check pass, and
ThreadSanitizer was not run. Later entries record protocol conformance, packaging,
sanitizer and performance evidence. Current native-platform and product gates are
tracked in [remaining work](remaining-work.md).

## Architecture and repository pass — 2026-11-07

This pass added documentation, diagram tooling, a portable Git handoff and a CI
documentation check. Terminal implementation, hook code and regression sources
were compared byte-for-byte with the imported validated baseline and are unchanged.
The native runtime suites above were therefore not rerun for this documentation pass.

| Documentation check | Result |
|---|---|
| Mermaid syntax and SVG rendering | PASS: all 32 diagrams rendered with Mermaid CLI 11.12.0 and local Chrome Headless Shell |
| Diagram visual inspection | PASS: all 32 rendered views inspected; no clipped diagram content found |
| Offline HTML atlas | PASS: 32/32 embedded images loaded, no JavaScript errors; search filter exercised |
| Desktop/mobile layout | PASS: inspected desktop and 390-pixel mobile layouts; mobile document width stayed within the viewport |
| Generated-file verification | PASS: source/config and SVG hashes, catalog membership, source references, chapter/HTML freshness and relative Markdown links |
| Source preservation | PASS: src, include, tests and hooks match the validated baseline |
| Portable repository import | PASS: ZIP CRC and bundle SHA-256, Git object integrity, exact source comparison, clean imported tree and no remote |
| Existing destination protection | PASS: installer refused the existing repository and left its commit unchanged |

The optional documentation renderer uses only local, trusted sources. The runtime
prohibits AF_UNIX sockets used by the regular browser profile, so the verification
used Chrome Headless Shell. This is separate from the earlier terminal GPU tests.
Screenshots used for inspection are not part of the repository or handoff archive.

## Linux desktop package — 2026-11-08

Version 0.4.1 adds application identity/icon/version metadata and packaging. It does
not change PTY, protocol, terminal rendering or session ownership. The native app
and all targets were rebuilt with the same GCC 14.2 / Qt 6.8.3 / Zig 0.17.1 toolchain.

| Package check | Result / boundary |
|---|---|
| Release build and core CTest | PASS: complete build, 5/5 tests in 3.23 seconds |
| `.deb` creation/extraction | PASS: dpkg format, root-owned archive members, private runtime and public launchers; package version 0.5.0-1, amd64 |
| Desktop entry | PASS: desktop-file-validate; `shellstead` command, System category, scalable icon |
| AppStream metadata and catalog | No errors; one expected warning for the absent public homepage, and informational hints for the private `local.*` ID and absent developer metadata. No fictitious homepage/organization is supplied. Strict AppStream validation is therefore not claimed. |
| Ubuntu dependency availability | PASS: all 35 required packages plus the recommended font package exist in Ubuntu 26.04 main/universe; libc/libstdc++ minimum versions satisfied in the archive indexes |
| Runtime linkage | PASS: all packaged ELF dependencies resolve; Qt/ICU loaded exclusively from the extracted package, relative RPATH and `qt.conf` |
| Actual extracted GUI | PASS: QRhi Vulkan/SwiftShader on authenticated TCP Xvfb; screenshot visually inspected |
| Window identity/icon | PASS: X11 WM_CLASS has `shellstead`, matching StartupWMClass; `_NET_WM_ICON` is present |
| Child shell environment | PASS: private Qt paths are not injected into LD_LIBRARY_PATH, QT_PLUGIN_PATH or QML_IMPORT_PATH |
| State default and live reconnect | PASS: launcher uses XDG_STATE_HOME/shellstead; GUI restart preserves session ID, shell PID and shell-local variable |
| Wayland deployment | Matching Wayland plugins and their libraries are included and link-resolved; no compositor/runtime test performed |
| Native Kubuntu/Discover install, upgrade, remove | NOT RUN: user's Kubuntu desktop is not connected; available environment is Debian/Xfce |
| Native AF_UNIX / physical GPU | NOT RUN: same runner transport restriction as above |

The package recipe explicitly maps every external ELF SONAME to an Ubuntu/Debian
package, fails on unknown imports, and derives the libc minimum from required
symbol versions. This runner lacks a useful dpkg ownership database; silently
ignoring all missing dpkg-shlibdeps metadata would produce an invalid dependency
list and is not used. The built package requires libc >= 2.38 and libstdc++6 >= 14.
Qt 6.8.3 is bundled because QRhi's private ABI must match the compile-time SDK;
Kubuntu 26.04's Qt 6.10.2 is not replaced or used by this binary.

Run the package regression on an actual desktop after extraction:

```sh
dpkg-deb --extract shellstead_0.5.0-1_amd64.deb /tmp/shellstead-package
python3 tests/package_smoke.py --root /tmp/shellstead-package --output build/package-results
```

Add `--tcp-only` only for a runner that prohibits AF_UNIX. The installed application
uses its normal local socket by default. The test cleans up only its own temporary
daemon and state. It does not install packages, modify user agent configuration,
or assert that a package-manager transaction occurred.

## Shellstead 0.5.0 — 2026-11-08

Current source and binaries validation record:

| Check | Result / boundary |
|---|---|
| Release build | PASS: GCC 14.2, Qt 6.8.3, Zig 0.17.1; all executables and GUI driver |
| Core CTest | PASS: 6/6, including environment-precedence test, wire extensions, child environment, and status hooks |
| Core regressions | PASS: CLI-wire, headless integration, mux integration and hook suites against the binaries |
| Real GUI controls and reconnect | PASS: QRhi Vulkan/SwiftShader on authenticated TCP Xvfb; splits, scratch, Quick, prompts, picker, dashboard, and separate GUI restart preserving shell/session state |
| Actual GUI launcher | PASS: detached daemon auto-launch and reattach retain shell PID and variable |
| Extracted `.deb` | PASS: private Qt/ICU linkage, state default, window class and icon, clean child Qt environment, live reconnect, and `--version` = 0.5.0 |
| CMake installation | PASS: binaries install cleanly with correct RPATH |
| Desktop/package identity | PASS: desktop-file-validate; package `shellstead` 0.5.0-1; AppStream ID and release metadata |
| Architecture | PASS: 32 Mermaid diagrams re-rendered; source/hash/link checks; offline atlas loads all 32 images without JavaScript errors and fits desktop/mobile viewports |
| Git delivery | Exporter verifies a clean main branch and bundle integrity; see DELIVERY.json for the exact commit and checksum |

QtWayland runtime files and third-party notices were recovered from the saved,
validated 0.4.1 package because those exact dependency versions are unchanged.
The application was rebuilt from the renamed source. The final package records its
source commit and clean/dirty status in `/usr/share/doc/shellstead/build-manifest.json`.

This pass did not run native Kubuntu/Discover install, upgrade or removal, native
AF_UNIX, Wayland compositor execution, physical-GPU measurements, Windows/macOS
runtime tests, or sanitizers. Legacy suites and core tests used authenticated TCP
explicitly because the runner restricts AF_UNIX. No user machine was installed,
no real agent settings were modified, and no remote repository was published.


## Runtime creation reservations — 2026-11-11

The headless Linux suite passes **26/26 in 25.26 s** after adding `mux-creation`.
That deterministic fixture gates runtime spawning while exercising unrelated
metadata/tick/terminal traffic, close/move at all destination levels, queued and
active cancellation, 16-task saturation, the pending eight-window cap, stale theme
generations and shutdown. It injects failure after two real PTYs started during a
recent-group reopen, verifies full cleanup and retained source, then retries.

A staged shell writes its actual session ID to a fixture file. Requests against
that ID test startup status/message admission, replay order, chained terminal/wait
responses, cancellation before and after replay, and failed-creation settlement.
These checks use real PTYs and the production model; no fault command is added to
the wire protocol. `before_spawn` can now run concurrently on two creation workers.
Earlier regression suites remain green; this slice covers Linux headless
execution only.


## Runtime scratch replacement and GUI smoke — 2026-11-12

A gated test reproduced disappearance of the old scratch during replacement.
The corrected implementation keeps it published through staging, handles rejection
and rollback, cancels stale hide/move candidates, and fences parent close through
old-scratch retirement. New file-worker tests cover queue saturation, stale UI
results, oversized/deep/FIFO input, image slot close/retry and shutdown. Full
headless CTest passed **26/26 in 26.88 s**.

The Qt GUI build succeeded. `gui_smoke.py` passed exercise and reconnect under
`xvfb-run -a`, `LIBGL_ALWAYS_SOFTWARE=1`, `QSG_RHI_BACKEND=opengl`, and authenticated
TCP, including input, pane controls, modal dialogs, dashboard and live shell/session
preservation. This is real Qt input/rendering with software graphics, not physical
GPU or Wayland evidence. WebEngine was OFF. Native Windows/macOS, sanitizers and
prolonged resource stress are covered in later sections and [remaining-work.md](remaining-work.md).


## Snapshot cursor and GUI cache validation — 2026-11-12

Dialog coverage verified `noSelect`, absolute socket paths, and exact-dialog
synchronization. The expanded real Bridge fixture passed old/new capability
negotiation, reconnect reset, shared references, delayed subscription
replacement, authoritative removal, a stalled GUI, 500 pane changes, 64 active
subscriptions, entry limits and an oversized frame. Retention is limited to
32 Bridge entries / 16 MiB of compact encoded frame data; this is not total Qt heap
or GPU usage. Transient responses and TerminalItem frame copies are separate.

The real Qt/PTY smoke passed exercise and reconnect with software OpenGL under
Xvfb, including a new check that independent terminal row updates survive a GUI
stall. Final headless CTest passed **27/27 in 30.41 s** and GUI-build CTest passed
**28/28 in 43.17 s**; the suites ran concurrently. Launcher auto-launch/reattach
also passed. Generated schema, architecture hash/link checks and `git diff --check`
passed.

Reproduce the protocol comparison with:

```sh
python3 tests/snapshot_benchmark.py --daemon build/shellstead-muxd --cli build/shellsteadctl --output build/snapshot-benchmark.json
```

The benchmark compares the same binary with legacy/full and negotiated cursors,
explicitly using both AF_UNIX and authenticated TCP. Each mode has five warmups and 80 measured polls. Request order
alternates; version latency is sampled immediately after each snapshot. Serialized
result bytes exclude the outer response envelope. Terminal contents and credentials
are not saved.

| Transport / workload | Metadata bytes, legacy → cursor | Snapshot p95 ms, legacy → cursor | Control p95 ms, legacy → cursor |
|---|---:|---:|---:|
| AF_UNIX / idle, 1 pane | 97,760 → 6,960 | 0.751 → 0.366 | 0.416 → 0.406 |
| AF_UNIX / sustained output, 1 pane | 97,760 → 6,960 | 34.546 → 34.156 | 0.945 → 1.130 |
| AF_UNIX / idle, 16 panes | 833,840 → 7,040 | 3.638 → 1.277 | 0.321 → 0.298 |
| TCP / idle, 1 pane | 97,760 → 6,960 | 0.611 → 0.343 | 0.363 → 0.367 |
| TCP / sustained output, 1 pane | 97,760 → 6,960 | 32.776 → 33.038 | 1.332 → 1.617 |
| TCP / idle, 16 panes | 833,840 → 7,040 | 4.054 → 1.751 | 0.431 → 0.482 |

This run reduced unchanged metadata bytes by **92.9% for one pane** and **99.2%
for sixteen panes**. Control medians stayed below 0.94 ms and every control sample
was below 1.91 ms. Tail differences are small absolute values from a single run,
not statistical evidence of equal latency. Sustained-output snapshot p95 remains
about 33–34 ms: frame work still dominates, so the 120 Hz target is not established.
These are short protocol observations, not a GPU/FPS benchmark or resource soak.


## Stress, sanitizers and operational limit validation — 2026-11-12

This validation run exercised bounded mixed workloads, resource recovery and
thread/descriptor accounting. Headless C++ sanitizer runs had no reported findings
across the covered transports; this does not establish correctness of uninstrumented
dependencies.

### Regex race resolution and protocol validation

Concurrent cold-start request validation previously exposed a ThreadSanitizer data race
in GCC `libstdc++`'s internal `ctype<char>::narrow` facet table when compiling `std::regex`
instances dynamically across IPC worker threads.

The race was resolved in `protocol_schema.hpp` and `mux.cpp` by introducing deterministic
pattern matchers for high-frequency schema constraints (`^[^\\r\\n\\t]+$`,
`^(#[0-9a-fA-F]{6})?$`, `^[0-9]+$`) and a 16-entry FIFO cache with mutex-protected compilation
for dynamic schemas. A dedicated multi-threaded fixture (`tests/protocol_validation_test.cpp`,
8 threads, 1,600 name/color validation iterations plus dynamic-pattern checks) verified zero TSan warnings.

### Full sanitizer verification

Headless builds were compiled with AddressSanitizer + UndefinedBehaviorSanitizer
(`build-asan`, `-fsanitize=address,undefined`) and ThreadSanitizer (`build-tsan`,
`-fsanitize=thread`). Headless C++ targets are instrumented; the separately Zig-built Ghostty VT archives
and Qt/GUI targets are not. These were GCC 15.2.0 builds using `-O1 -g1` and
`-fno-omit-frame-pointer`; no sanitizer suppressions were added.

- **ThreadSanitizer:** `env TSAN_OPTIONS=halt_on_error=1 ctest --test-dir build-tsan --output-on-failure`
  passed **30/30 tests (100%)** in 39.56 s with no reported data races in the instrumented code.
- **AddressSanitizer + UBSan:** `env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ctest --test-dir build-asan --output-on-failure`
  passed **30/30 tests (100%)** in 45.03 s with no reported ASan/UBSan/LSan findings in those executions.

### Standard test suites

- **Headless suite (`build`):** **30/30 tests passed (100%)** in 35.14 s.
- **GUI suite (`build-gui`):** **31/31 tests passed (100%)** in 49.93 s (including `gui-bridge` and `mux-snapshot`).

### Mixed-workload stress and resource accounting

The repeatable stress fixture (`tests/stress_integration.py`) runs 50 consecutive rounds
with 4 concurrent workers exercising the full daemon surface: workspace and session
lifecycles, splits, scratch panes, process overlays, followed file overlays, blocking
waits, frame/metadata polling, and clean shutdown under live load.

Quiescent file descriptors, thread counts, and child process counts were measured via `/proc`
after each round against an initial post-warmup baseline:

| Metric | AF_UNIX | Loopback TCP |
|---|---:|---:|
| Total rounds / workers | 50 rounds / 4 workers | 50 rounds / 4 workers |
| Baseline FDs → Quiescent FDs (all 50 rounds) | 8 → 8 (0 leaked) | 7 → 7 (0 leaked) |
| Baseline threads → Quiescent threads (all 50 rounds) | 32 → 32 (0 leaked) | 32 → 32 (0 leaked) |
| Baseline child processes → Quiescent children | 2 → 2 (0 leaked) | 2 → 2 (0 leaked) |
| Control RPC median / p95 | 0.60 ms / 1.20 ms | 0.73 ms / 1.35 ms |
| Snapshot median / p95 | 0.55 ms / 2.87 ms | 0.63 ms / 2.91 ms |
| Clean shutdown latency (with live jobs) | 264.7 ms | 264.4 ms |

### Real GUI and launcher smoke

- `tests/gui_smoke.py`: executed with `xvfb-run -a` and software OpenGL against `build-gui/gui-driver`. Passed on both AF_UNIX and loopback TCP modes: Qt input events, pane splits, modal prompt/pick dialogs, dashboard, survival of terminal row updates during simulated GUI stalls, and live session reconnection.
- `tests/launcher_smoke.py`: executed under Xvfb on both AF_UNIX and loopback TCP: detached daemon auto-launch, headless/GUI reattach, shell environment variable and PID preservation across GUI exit, and logical window resize/closure.

### Explicit outstanding platform and hardware release gates

1. **Native Windows 11 ConPTY / MSVC / Direct3D:** Cross-compilation passes; native runtime execution, console handle lifecycle, and global shortcuts require a Windows host.
2. **Native macOS forkpty / Metal / Carbon:** Native runtime, Carbon hotkeys, and Metal rendering require macOS hardware.
3. **Physical GPU and Wayland Desktop:** All Linux GUI checks used Xvfb with software OpenGL; physical GPU presentation at 120 Hz, Wayland global shortcut portal, and multi-monitor scaling remain release gates.


### Reproducible bounded stress checks

The expanded validator test passes normal, ASan+UBSan/LSan and TSan
configurations, including simultaneous fallback compilation/cache eviction and
byte-for-byte predicate compatibility (verified across 30 TSan repetitions).

Reproduce the bounded stress checks (default CTest uses three rounds plus warmup):

```sh
python3 tests/stress_integration.py --daemon build/shellstead-muxd --rounds 50 --output build/stress-unix.json
python3 tests/stress_integration.py --daemon build/shellstead-muxd --tcp-only --rounds 50 --output build/stress-tcp.json
```

Both fixtures use four workers, an extra warmup round, ten mixed deferred waits,
followed UTF-8 files, concurrent persistence capture/clear and actual process retirement.
Exact quiescent counts and identities must return to baseline; RSS is telemetry,
not a leak assertion. Linux `/proc` is required; other platforms explicitly skip
this resource fixture with code 77. These short bounded runs do not replace a
multi-hour production workload. Dynamic timing samples are observations, not SLAs.

Configure fresh headless sanitizer directories using existing fetched dependencies:

```sh
cmake -S . -B build-asan -G Ninja -DSHELLSTEAD_BUILD_GUI=OFF -DBUILD_TESTING=ON \
  -DFETCHCONTENT_SOURCE_DIR_JSON="$PWD/build/_deps/json-src" \
  -DFETCHCONTENT_SOURCE_DIR_CLI11="$PWD/build/_deps/cli11-src" \
  -DFETCHCONTENT_SOURCE_DIR_GHOSTTY="$PWD/build/_deps/ghostty-src" \
  '-DCMAKE_CXX_FLAGS=-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined'
cmake --build build-asan --parallel 1
env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ctest --test-dir build-asan --output-on-failure
```

For the separate `build-tsan` directory, substitute `thread` for
`address,undefined` in both flags, then run with `TSAN_OPTIONS=halt_on_error=1`.
Keep the existing default build type when sharing the Ghostty checkout: its Zig
wrapper installs into the source tree's `zig-out`. Separate dependency checkouts
are needed when concurrently building different Ghostty optimization configurations.
Run local socket/PTY checks and LeakSanitizer in a permitted environment; ptrace
restrictions can prevent LSan from running. A startup/runtime restriction is not a pass.

### Frame-stage measurements and performance boundary

```sh
cmake --build build --target frame-benchmark --parallel 1
build/frame-benchmark > build/frame-stages.json
```

The stage benchmark fixture uses synthetic output
through the real `PtySession`/Ghostty callback, five warmups and 100 measurements
per scenario. It separates VT feed, frame capture, JSON encode and nlohmann decode.
It includes no OS PTY, IPC, operation-queue waiting, GUI or GPU costs. Both normal
build caches have empty build type/C++ flags; these are unoptimized C++/Debug VT
observations. `perf record` was denied by the host monitoring policy, so there is
no sampling/call-stack profile. No system settings were changed.

| Size / scenario | Changed rows | Capture median ms | Encode median ms | Nlohmann decode median ms |
|---|---:|---:|---:|---:|
| 80×24 / idle | 0 | 0.012 | 0.009 | 0.027 |
| 80×24 / one row | 1 | 0.285 | 0.084 | 0.471 |
| 80×24 / four lines scrolling | 24 | 4.389 | 1.282 | 7.576 |
| 80×24 / full cached frame | 24 | 0.737 | 1.267 | 7.547 |
| 160×48 / four lines scrolling | 48 | 11.083 | 3.292 | 19.672 |
| 160×48 / full cached frame | 48 | 1.818 | 3.310 | 19.765 |

Scrolling invalidates the viewport in this fixture; full cached frames still copy
and serialize every row. These observations identify capture/copy/encoding as useful
measurement targets, but do not attribute the entire 33–34 ms RPC tail or measure
Qt decoding. Release optimization required an optimized-build baseline, real
sustained output, queue latency and physical presentation measurements before
choosing further changes.

## Release benchmarks, hardware Wayland/XWayland, GUI sanitizers and 1,000-round soaks — 2026-11-12

### FD_CLOEXEC and multithreaded spawn fix

An earlier parallel 1,000-round TCP soak timed out at round 809 inside `session.split`
followed by a `>8 s` `SIGTERM` shutdown hang. Two concurrent `CreationQueue` workers
calling `PosixPty::spawn` could overlap between `pipe(errors)` / `forkpty()` and
`fcntl(..., FD_CLOEXEC)` / parent `fcntl(fd_, F_SETFD, FD_CLOEXEC)`, leaking
`errors[1]` into a sibling child shell and deadlocking `read(errors[0])` during
`creation_queue.shutdown()`.

Fixed in `src/pty_posix.cpp` (`pipe2(..., O_CLOEXEC)` on Linux, `spawn_fork_mutex`
around PTY setup and `FD_CLOEXEC`, and child `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)`
on Linux before `execve`) and `src/ipc_server.cpp` (`SOCK_CLOEXEC` sockets and Linux
`accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)`), with regression test
`concurrent_spawns_do_not_leak_fds` in `tests/pty_lifecycle_test.cpp`.

### Optimized (`Release`) frame-stage and snapshot benchmarks

Configured `build-release` with `-DCMAKE_BUILD_TYPE=Release` (`-O3 -DNDEBUG` C++ and
`-Doptimize=ReleaseFast` Ghostty VT; CMake targets `Qt6::GuiPrivate` via
`SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR` fallback only for split SDKs):

- **`build-release/frame-benchmark`**:

| Size / scenario | Changed rows | Capture median ms | Encode median ms | Nlohmann decode median ms |
|---|---:|---:|---:|---:|
| 80×24 / idle | 0 | 0.00059 | 0.00046 | 0.00126 |
| 80×24 / one row | 1 | 0.0208 | 0.00420 | 0.0202 |
| 80×24 / scrolling | 24 | 0.488 | 0.0884 | 0.412 |
| 80×24 / full cached frame | 24 | 0.0933 | 0.0627 | 0.292 |
| 160×48 / idle | 0 | 0.00042 | 0.00034 | 0.00089 |
| 160×48 / one row | 1 | 0.0305 | 0.00564 | 0.0264 |
| 160×48 / scrolling | 48 | 1.478 | 0.257 | 1.169 |
| 160×48 / full cached frame | 48 | 0.369 | 0.252 | 1.161 |

- **`tests/snapshot_benchmark.py` on `build-release`** (100 polls/mode):
  - `80×24` (`--interval-ms 8`): `unix` `idle` metadata `122,200 → 8,700` bytes, snapshot p95 `0.662 → 0.746 ms`, `sustained-output` total payload `4,547,355 → 87,938` bytes and snapshot p95 `3.743 → 0.578 ms`, `many-pane-idle` (16 panes) `1.455 → 0.820 ms` (metadata `1,042,300 → 8,800` bytes). Loopback TCP `idle` `0.718 → 0.650 ms`, `sustained-output` `4,549,466 → 95,218` bytes (`3.331 → 0.709 ms`), `many-pane-idle` `1.488 → 0.874 ms`.
  - `160×48` (`--interval-ms 8` with `snapshot-frame-runs` enabled on `cursor` mode): `idle` snapshot p95 `0.549 → 0.421 ms` (`unix`) / `0.695 → 0.574 ms` (`tcp`), `many-pane-idle` `1.446 → 0.765 ms` (`unix`) / `1.703 → 0.977 ms` (`tcp`), and `sustained-output` total serialized bytes dropped `14,288,682 → 100,700` (`unix`, −99.3%) / `14,292,874 → 97,431` (`tcp`, −99.3%) with snapshot p95 dropping from `26.999 → 0.753 ms` (`unix`) and `27.920 → 0.917 ms` (`tcp`) while `model_lock.dispatchHoldMaxMs` stayed `0.215 ms` (`unix`) / `0.305 ms` (`tcp`). (Baseline without `snapshot-frame-runs` reached `~150 KB/poll` and `28.285 / 28.310 ms` p95.)

### Physical GPU Wayland / XWayland validation and portable harness

Ran on KDE Wayland (`WAYLAND_DISPLAY=wayland-0`, `DISPLAY=:0`, `120.00 Hz` panel,
1280×820 logical window, DPR ~1.55) against `build-release`:

- **`scripts/validate_native.py`** (`QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl --gui`):
  passed `ctest` **31/31** plus both `AF_UNIX` and `TCP` `persistence`, `overlay`, `wait`,
  `gui`, and `launcher` smokes (exit `0`). See [native-validation.md](native-validation.md);
  `.github/workflows/ci.yml` adds Windows/macOS/Linux native matrix jobs (unexecuted remotely).
- **`tests/gui_smoke.py`** under XWayland (`QT_QPA_PLATFORM=xcb QSG_RHI_BACKEND=opengl`): all 4 GUI checks passed (exit `0`).
- **`tests/gui_performance.py`** (`127×41` terminal grid, 10 Enter samples + 6 s scroll):
  - Native Wayland: `enter_to_gui_merge` median `20.99 ms` / p95 `21.43 ms`, `enter_to_next_swap` median `21.70 ms` / p95 `21.92 ms`, `scroll_swaps_per_second` `23.33` (`140` swaps over `6.00 s`, Qt swap callback timing rather than photon latency).
  - XWayland (`xcb`): `enter_to_gui_merge` median `11.48 ms` / p95 `12.53 ms`, `enter_to_next_swap` median `14.24 ms` / p95 `15.49 ms`, `scroll_swaps_per_second` `25.16` (`151` swaps over `6.00 s`).

### GUI-enabled sanitizer suites

- **ASan + UBSan + LSan (`build-asan`, GUI ON):** `ctest` passed **31/31** in `59.53 s`; live Wayland/OpenGL `tests/gui_smoke.py` with `ASAN_OPTIONS=detect_leaks=1` passed all 4 checks (exit `0`). (`QT_QPA_PLATFORM=offscreen` cannot run `QQuickRhiItem` OpenGL checks: `software scenegraph cannot test QRhi surface`.)
- **TSan (`build-tsan`, GUI ON):** `ctest` passed **31/31** in `56.03 s` (including `gui-bridge` and `pty-lifecycle`). Rendered `tests/gui_smoke.py` still fails (`exit 66`) on an internal race inside uninstrumented external `libQt6Core.so.6` (`QQmlThread` vs main thread `QObject::moveToThread`), left unsuppressed.

### Rebuilt standard suites and 1,000-round sequential Release soaks

- **`build` CTest:** **30/30 passed** in `36.47 s`.
- **`build-gui` CTest:** **31/31 passed** in `50.62 s`.
- **`tests/stress_integration.py` (1,000 rounds, 4 workers, sequential `build-release`):**
  - Loopback TCP: **1,000/1,000 passed** in `691.24 s`; exact quiescent recovery `7` FDs / `32` threads / `2` children from round 1 through 1000; clean shutdown `213.98 ms`; `60,311` control samples (`0.374 ms` median / `0.916 ms` p95), `60,311` snapshot samples (`0.291 ms` median / `0.949 ms` p95).
  - `AF_UNIX`: **1,000/1,000 passed** in `689.34 s`; exact quiescent recovery `8` FDs / `32` threads / `2` children from round 1 through 1000; clean shutdown `263.98 ms`; `61,248` control samples (`0.256 ms` median / `0.691 ms` p95), `61,248` snapshot samples (`0.219 ms` median / `0.865 ms` p95).

Native Windows 11, native macOS, remote CI execution, and standalone non-XWayland X11 remain unexecuted on this host.

## Frame runs, GlyphAtlas LRU and C++ Core Guidelines — 2026-11-13

Implemented and verified compact `"frameFormat": "runs"` (`snapshot-frame-runs` capability), direct GUI JSON conversion, bounded `GlyphAtlas` LRU eviction with partial QRhi tile uploads, and `.clang-tidy` Core Guidelines enforcement across C++ targets and Linux CI:

- **Frame-stage comparison (`build-release/frame-benchmark`):**

| Format | Size / scenario | Mean wire bytes | Capture median ms | Encode median ms | Nlohmann decode median ms |
|---|---|---:|---:|---:|---:|
| `cells` | 80×24 / idle | 139.0 | 0.0006 | 0.0005 | 0.0012 |
| `cells` | 80×24 / one row | 1,836.3 | 0.0226 | 0.0045 | 0.0215 |
| `cells` | 80×24 / scrolling | 40,824.3 | 0.5475 | 0.0998 | 0.4404 |
| `cells` | 80×24 / full cached frame | 40,823.0 | 0.1492 | 0.0952 | 0.4380 |
| `cells` | 160×48 / idle | 140.0 | 0.0006 | 0.0005 | 0.0012 |
| `cells` | 160×48 / one row | 3,518.6 | 0.0451 | 0.0086 | 0.0402 |
| `cells` | 160×48 / scrolling | 162,161.5 | 2.4111 | 0.5079 | 1.7526 |
| `cells` | 160×48 / full cached frame | 162,160.0 | 0.6692 | 0.4479 | 1.8640 |
| `runs` | 80×24 / idle | 195.0 | 0.0008 | 0.0007 | 0.0017 |
| `runs` | 80×24 / one row | 296.3 | 0.0049 | 0.0010 | 0.0026 |
| `runs` | 80×24 / scrolling | 2,572.3 | 0.0699 | 0.0075 | 0.0213 |
| `runs` | 80×24 / full cached frame | 2,571.0 | 0.0085 | 0.0074 | 0.0223 |
| `runs` | 160×48 / idle | 196.0 | 0.0008 | 0.0007 | 0.0017 |
| `runs` | 160×48 / one row | 378.6 | 0.0075 | 0.0012 | 0.0031 |
| `runs` | 160×48 / scrolling | 8,805.5 | 0.2591 | 0.0234 | 0.0584 |
| `runs` | 160×48 / full cached frame | 8,804.0 | 0.0175 | 0.0230 | 0.0588 |

- **`mux-snapshot` parity & payload check:** `160×48` frame payload dropped from `200,862` (`cells`) to `1,517` (`runs`) bytes (`-99.2%`) with exact cell-by-cell decode equivalence across ASCII spans, styled spaces, blank rows, UTF-8, and wide characters.
- **`clang-tidy` (`47/47` C++ source and test files):** `clang-tidy --config-file=.clang-tidy -p build-gui --quiet` passed with zero warnings/errors; `-DSHELLSTEAD_CLANG_TIDY=ON` wired into `.github/workflows/ci.yml` on Linux.
- **Test and GUI smoke coverage (`build-release`, `build-asan`, `build-tsan`, `build-gui`):**
  - `build` CTest: **30/30** (`SHELLSTEAD_BUILD_GUI=OFF`).
  - `build-gui`, `build-release`, `build-asan`, `build-tsan` CTest (with `SHELLSTEAD_BUILD_GUI=ON`): **32/32** each, including `glyph-atlas`, `gui-bridge`, and `mux-snapshot`.
  - `xvfb-run` `tests/gui_smoke.py` and `tests/launcher_smoke.py` on both `AF_UNIX` and `--tcp-only` for `build-release` and `build-asan` (`ASAN_OPTIONS=detect_leaks=1`): **8/8 passed** (exit `0`).
- **Remaining open gates:** native Windows 11 and macOS runs, standalone non-XWayland X11 GUI validation, remote GitHub Actions execution, real agent integration (`R06`), and formal 60/120 Hz hardware performance budgets (`R07`).

## Wayland GlobalShortcuts portal, single-owner lock, and 120 Hz GPU measurements — 2026-11-13

- **Portal shortcut and single-owner arbitration ([`tests/portal_shortcut_test.cpp`](../tests/portal_shortcut_test.cpp)):**
  - Verified against an isolated session D-Bus fixture (`FakePortal` at `org.freedesktop.portal.Desktop` / `/org/freedesktop/portal/desktop`) across registration before method reply, idempotent `start()`, signal filtering (`Session` path, shortcut ID, key-release de-duplication, `activation_token`), `ShortcutsChanged` unbind/rebind, `CreateSession`/`BindShortcuts`/registry denials, empty binding / invalid session handle / hold timeouts cancelling requests and closing sessions, compatibility with `UnknownMethod` registry errors and alternate request paths, portal restart re-registration with stale-session signal rejection, `Session::Closed`, and single-owner `QLockFile` takeover both in-process and cross-process (`QProcess` `--hold-hotkey` child holding the lock until signalled to exit).
- **`clang-tidy` Core Guidelines checks:**
  - Passed with zero warnings/errors (`exit 0`, `--config-file=.clang-tidy -p build-gui --quiet`) across modified GUI C++ compilation units: [`src/gui/hotkey.cpp`](../src/gui/hotkey.cpp), [`src/gui/portal_shortcut.cpp`](../src/gui/portal_shortcut.cpp), [`src/gui/main.cpp`](../src/gui/main.cpp), [`src/gui/terminal_renderer.cpp`](../src/gui/terminal_renderer.cpp) (both executable targets), [`tests/portal_shortcut_test.cpp`](../tests/portal_shortcut_test.cpp), and [`tests/gui_driver.cpp`](../tests/gui_driver.cpp).
- **CTest verification (after final C++ edits):**
  - `build` (headless): **30/30 passed** (`36.64 s`).
  - `build-release` (`-O3 -DNDEBUG`, Ghostty `ReleaseFast`, GUI ON): **33/33 passed** (`43.39 s`, including `portal-shortcut`).
  - `build-gui` (GUI ON): **33/33 passed** (`53.20 s`, including `portal-shortcut`).
  - `build-asan` (`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`, GUI ON): **33/33 passed** (`63.52 s`, including `portal-shortcut`).
  - `build-tsan` (`TSAN_OPTIONS=halt_on_error=1`, GUI ON): **32/32 passed** excluding `portal-shortcut` (`55.72 s`). Running `portal-shortcut` alone under TSan fails (`exit 8`) on an internal cross-thread data race inside uninstrumented external `libQt6Core.so.6` (`QMetaCallEvent::~QMetaCallEvent()`) / `libQt6DBus.so.6` (`QDBusConnection` thread `T1`), left unsuppressed.
- **Physical KDE Wayland & XWayland Release GPU measurements ([`tests/gui_performance.py`](../tests/gui_performance.py), [`tests/gui_driver.cpp`](../tests/gui_driver.cpp), `120.00 Hz` panel, `1280×820`, `AF_UNIX`):**
  - Earlier DPMS/screen-lock runs throttled Wayland (`perf swap timed out`) and XWayland (`0.9995 swaps/s`); re-running on the unlocked, active `120.00 Hz` desktop produced:

| Workload / backend | Resolution / panes | Scroll swaps (/s) | Swap interval median / p95 / max (ms) | Enter-to-merge median / p95 / max (ms) | Enter-to-swap median / p95 / max (ms) | Control RPC median / p95 (ms) | Cache / pending | RSS / HWM (MiB) | GlyphAtlas slots / evictions / fallbacks |
|---|---|---:|---|---|---|---|---|---|---|
| Single-pane Wayland (`120.00 Hz`, `dpr=1.55`) | `127×41`, `1` pane | `704` (`117.32/s` over `6.001 s`) | `8.388 / 8.897 / 17.358` | `8.646 / 9.318 / 9.734` | `14.303 / 15.432 / 16.321` | `—` | `1` (`1,686 B`) / `0` | `203.77 / 204.01` | `47 / 0 / 0` |
| Single-pane XWayland (`xcb`, `119.96 Hz`, `dpr=1.54`) | `127×41`, `1` pane | `714` (`118.99/s` over `6.000 s`) | `8.379 / 8.921 / 16.660` | `8.911 / 9.911 / 10.113` | `10.155 / 10.957 / 11.162` | `—` | `1` (`1,686 B`) / `0` | `205.57 / 205.82` | `47 / 0 / 0` |
| 16-pane Dashboard Wayland (`dpr=1.55`) | `127×41` panes, `16` panes (`~66 lines/s` each) | `222` (`37.00/s` over `6.000 s`) | `27.231 / 28.467 / 34.655` | `—` | `—` | `1.160 / 1.644` (`65` samples) | `16` (`58,735 B`) / `1` | `473.86 / 473.86` | `704` (`44` max) `/ 0 / 0` |
| 16-pane Dashboard XWayland (`xcb`, `dpr=1.54`) | `100×30` panes, `16` panes (`~66 lines/s` each) | `228` (`38.00/s` over `6.001 s`) | `27.079 / 28.272 / 36.678` | `—` | `—` | `1.146 / 1.575` (`65` samples) | `16` (`57,470 B`) / `1` | `478.11 / 478.11` | `704` (`44` max) `/ 0 / 0` |

  - Budget assessment: single-pane rendering meets a `120 Hz` interactive budget on both Wayland and XWayland (`0` atlas evictions/fallback hits, `<= 9 ms` p95 swap interval). Simultaneous continuous scrolling across `16` active Dashboard panes saturates around `37–38 swaps/s` (`~27 ms` median interval) while keeping `control_tree_rpc` at `~1.15–1.16 ms` median (`<= 1.64 ms` p95); `60 Hz` `16`-pane batching, idle GPU/CPU utilization, and multi-hour soaks remain open.
- **Wayland and Xvfb smoke checks (with `dbus-run-session --`):**
  - **Release Wayland (`QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl`):** **4/4 passed** (`tests/gui_smoke.py` and `tests/launcher_smoke.py` on both `AF_UNIX` and `--tcp-only`).
  - **ASan+UBSan Wayland `gui_smoke.py` (`ASAN_OPTIONS=detect_leaks=1`):** **2/2 passed** (`AF_UNIX` and `--tcp-only`).
  - **ASan+UBSan Wayland `launcher_smoke.py`:** fails with `ASAN_OPTIONS=detect_leaks=1` on rapid `viewer` exit after opening/closing the second window because `libQt6WaylandClient.so.6`'s event thread leaks `192` bytes across `2` allocations inside `libwayland-client.so.0` (`wl_display_read_events`), left unsuppressed; passes **2/2** (`AF_UNIX` and `--tcp-only`) with `ASAN_OPTIONS=detect_leaks=0`.
  - **Xvfb (`QT_QPA_PLATFORM=xcb QSG_RHI_BACKEND=opengl LIBGL_ALWAYS_SOFTWARE=1 XDG_SESSION_TYPE=x11 dbus-run-session -- xvfb-run -a`):** **1/1 passed** on `build-release` `gui_smoke.py` (`AF_UNIX`) after the final `"cacheEncodedBytes"` telemetry key update in `tests/gui_driver.cpp`; **8/8 passed** across `build-release` and `build-asan` (`detect_leaks=1`, `gui_smoke.py` and `launcher_smoke.py`, `AF_UNIX` and `--tcp-only`) prior to that telemetry-key rename (`launcher_smoke.py` does not use `gui-driver`).
- **Remaining open gates:** interactive desktop compositor Wayland `GlobalShortcuts` permission prompts, Win32/Carbon/standalone non-XWayland X11 hotkey/focus/HiDPI validation, `16`-pane `60 Hz` scenegraph batching, extended multi-hour GPU/PTY soaks, native Windows/macOS execution, remote CI runs, and real agent testing (`R06`).

## Schema-driven window routing, tray exit controls, and sanitizer checks — 2026-11-13

- **Window command routing, tray menu, and error clearing ([`tests/gui_bridge_test.cpp`](../tests/gui_bridge_test.cpp), [`tests/gui_driver.cpp`](../tests/gui_driver.cpp)):**
  - Verified schema-derived `windowScopedCommands()` in `Bridge` sends `window.new` and `shellstead.shutdown` without injecting `"window"`, clears transient command errors on subsequent success, and wires all tray actions (`Show Window`, `Toggle Quick Terminal`, `Quit Window (Keep Sessions)`, `Stop Daemon & Exit`).
  - Verified clicking `Window +` (`newWindowButton`), `Quit` (`quitButton`), and closing the main window with the Quick window open in `gui-driver` on KDE Wayland.
- **`clang-tidy` Core Guidelines checks:**
  - Passed cleanly (`exit 0`, `--config-file=.clang-tidy -p build-gui --quiet`) on modified GUI units: [`src/gui/bridge.cpp`](../src/gui/bridge.cpp), [`src/gui/main.cpp`](../src/gui/main.cpp), [`tests/gui_bridge_test.cpp`](../tests/gui_bridge_test.cpp), [`tests/gui_driver.cpp`](../tests/gui_driver.cpp).
- **CTest verification (after final C++ edits):**
  - `build` (headless): **30/30 passed** (`28/28` in `31.54 s` plus `conformance` and `mcp-test` `2/2` in `3.09 s`).
  - `build-gui` (GUI ON): **33/33 passed** (`31/31` in `50.05 s` plus `conformance`/`mcp-test` `2/2` in `3.01 s`).
  - `build-release` (`-O3 -DNDEBUG`, Ghostty `ReleaseFast`, GUI ON): **33/33 passed** (`31/31` in `39.16 s` plus `conformance`/`mcp-test` `2/2` in `2.90 s`).
  - `build-asan` (`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`, GUI ON): **33/33 passed** (`31/31` in `56.43 s` plus `conformance`/`mcp-test` `2/2` in `3.92 s`).
  - `build-tsan` (`TSAN_OPTIONS=halt_on_error=1`, GUI ON): **32/32 passed** excluding `portal-shortcut` (`30/30` in `49.82 s` plus `conformance`/`mcp-test` `2/2` in `3.25 s`). (`Bridge::loop` converts command names, JSON responses, and error strings only inside `deliver()` lambdas on the GUI thread, eliminating cross-thread Qt CoW refcount races in `gui-bridge`.) Note: `conformance` and `mcp-test` require Python user site-packages (`jsonschema`, `mcp`).
- **Wayland smoke and live KDE SNI checks (`QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl`):**
  - **Release Wayland:** **4/4 passed** (`tests/gui_smoke.py` and `tests/launcher_smoke.py` on both `AF_UNIX` and `--tcp-only`).
  - **Live KDE `StatusNotifierWatcher` / DBusMenu check:** verified `Show Window`, `Toggle Quick Terminal`, `Quit Window (Keep Sessions)`, and `Stop Daemon & Exit` via `com.canonical.dbusmenu.GetLayout` against `build-release/shellstead`, and confirmed triggering `Stop Daemon & Exit` exited the GUI cleanly (`0`) and stopped `shellstead-muxd`.
  - **ASan+UBSan Wayland `tests/gui_smoke.py` (`ASAN_OPTIONS=detect_leaks=1`):** **2/2 passed** (`AF_UNIX` and `--tcp-only`, zero leaks) with `XDG_CURRENT_DESKTOP=generic QT_QPA_PLATFORMTHEME=generic`. Under KDE Plasma (`KDEPlasmaPlatformTheme6.so`), `QSystemTrayIcon::setContextMenu(QMenu*)` leaks `8,772` bytes across `74` allocations inside `/usr/lib/x86_64-linux-gnu/qt6/plugins/platformthemes/KDEPlasmaPlatformTheme6.so` (`KDEPlatformMenu`/`QAction` wrappers and `initializeWidgetFontHash`), independently reproduced with a standalone Qt `QSystemTrayIcon` + `QMenu` reproducer.
  - **ASan+UBSan Wayland `tests/launcher_smoke.py`:** **2/2 passed** (`AF_UNIX` and `--tcp-only`) with `ASAN_OPTIONS=detect_leaks=0` (same external `libwayland-client` and `KDEPlasmaPlatformTheme6.so` caveats).
- **Remaining open gates:** interactive desktop compositor Wayland `GlobalShortcuts` permission prompts, Win32/Carbon/standalone non-XWayland X11 hotkey/focus/HiDPI validation, `16`-pane `60 Hz` scenegraph batching, extended multi-hour GPU/PTY soaks, native Windows/macOS execution, remote CI runs, and real agent testing (`R06`).

## Uninstalled desktop-entry stderr filtering — 2026-11-14

- **Host-portal warning suppression and secondary-window check ([`src/gui/main.cpp`](../src/gui/main.cpp), [`tests/launcher_smoke.py`](../tests/launcher_smoke.py)):**
  - Verified on live KDE Wayland (`build-release/shellstead` with an isolated `XDG_RUNTIME_DIR` runtime directory symlinked to `wayland-0` against the real session D-Bus) that launching the primary window emits only a single `Note: desktop entry 'local.shellstead.Shellstead.desktop' is not installed; global hotkey is inactive, Ctrl+\` works while the app is focused.` line, suppressing `qt.qpa.services` (`App info not found for 'local.shellstead.Shellstead'`), while a second `--window` process emits zero stderr lines.
  - Updated [`tests/launcher_smoke.py`](../tests/launcher_smoke.py) to capture `--window` viewer stderr and assert both primary and secondary windows omit `App info not found` and `Could not register app ID`.
- **`clang-tidy` Core Guidelines check:**
  - Passed with zero warnings/errors (`exit 0`, `--config-file=.clang-tidy -p build-gui --quiet`) on [`src/gui/main.cpp`](../src/gui/main.cpp).
- **CTest verification (after final C++ edit):**
  - `build` (headless): **30/30 passed** (`28/28` in `31.75 s` plus `conformance` and `mcp-test` `2/2` in `2.91 s`).
  - `build-gui` (GUI ON): **33/33 passed** (`31/31` in `48.25 s` plus `conformance`/`mcp-test` `2/2` in `3.01 s`).
  - `build-release` (`-O3 -DNDEBUG`, Ghostty `ReleaseFast`, GUI ON): **33/33 passed** (`43.42 s`, single full run).
  - `build-asan` (`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`, GUI ON): **33/33 passed** (`31/31` in `55.61 s` plus `conformance`/`mcp-test` `2/2` in `3.56 s`).
  - `build-tsan` (`TSAN_OPTIONS=halt_on_error=1`, GUI ON): **32/32 passed** excluding `portal-shortcut` (`30/30` in `49.21 s` plus `conformance`/`mcp-test` `2/2` in `3.26 s`).
- **Wayland smoke checks (`QT_QPA_PLATFORM=wayland QSG_RHI_BACKEND=opengl`):**
  - **Release Wayland:** **4/4 passed** (`tests/gui_smoke.py` and `tests/launcher_smoke.py` on both `AF_UNIX` and `--tcp-only`).
  - **ASan+UBSan Wayland `tests/launcher_smoke.py` (`AF_UNIX`, `XDG_CURRENT_DESKTOP=generic QT_QPA_PLATFORMTHEME=generic`, `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1`):** **1/1 passed**.
- **Remaining open gates:** interactive desktop compositor Wayland `GlobalShortcuts` permission prompts, Win32/Carbon/standalone non-XWayland X11 hotkey/focus/HiDPI validation, `16`-pane `60 Hz` scenegraph batching, extended multi-hour GPU/PTY soaks, native Windows/macOS execution, remote CI runs, and real agent testing (`R06`).

## Optional startup-loaded WebEngine plugin and split Debian packages — 2026-11-15

- **Startup plugin architecture & dynamic capability gating ([`src/gui/webengine_plugin.cpp`](../src/gui/webengine_plugin.cpp), [`src/gui/webengine_module.cpp`](../src/gui/webengine_module.cpp), [`src/mux.cpp`](../src/mux.cpp), [`protocol/commands.json`](../protocol/commands.json)):**
  - Verified with `readelf -d` that [`build-release/shellstead`](../CMakeLists.txt) has zero link-time WebEngine/Chromium `DT_NEEDED` dependencies, while `webengine/shellstead-webengine.so` depends only on `libQt6Core.so.6`, `libstdc++.so.6`, `libgcc_s.so.1`, and `libc.so.6` and loads `QtWebEngineQuick` + `QtWebEngine` QML modules at startup when installed and enabled.
  - Verified in [`tests/conformance_test.py`](../tests/conformance_test.py) that `shellstead.attach` with `webengine: true` dynamically advertises `html-overlay` (reverted on detach), allows valid `html` and `http://`/`https://` URLs, and rejects non-HTTP(S) schemes such as `file://`.
- **Build & CTest verification (after final C++ and doc-check edits):**
  - `build` (headless, `SHELLSTEAD_BUILD_GUI=OFF`): **30/30 passed** in `8.67 s`.
  - `build-release` (`-O3 -DNDEBUG`, `SHELLSTEAD_BUILD_GUI=ON`, `SHELLSTEAD_WEBENGINE=ON`): **33/33 passed** in `12.25 s`.
  - `build-gui` (`SHELLSTEAD_CLANG_TIDY=ON`, `SHELLSTEAD_BUILD_GUI=ON`, `SHELLSTEAD_WEBENGINE=ON`): built cleanly with zero Core Guidelines warnings and passed **33/33** in `13.32 s`.
  - Protocol generator (`scripts/generate_schema.py --check`, 93 commands), offline architecture atlas (`scripts/build_architecture_docs.py --check`, 32 SVGs / 7 generated markdown docs), and branding checks (`tests/clean_branding_test.py`) all passed (`exit 0`).
- **Xvfb GUI smoke checks (`dbus-run-session -- xvfb-run -a -s "-screen 0 1280x800x24"`):**
  - **`tests/gui_smoke.py --webengine off` (`build-release`):** **PASS** (all 4 stages; confirmed `html-overlay` absent/rejected when `SHELLSTEAD_WEBENGINE_PLUGIN=0`).
  - **`tests/gui_smoke.py --webengine on` (`build-release`):** **PASS** (all 4 stages; confirmed `html-overlay` active, inline HTML `<title>Shellstead HTML</title>` and local HTTP `<title>Shellstead URL</title>` overlays rendered cleanly and closed).
  - **Environment note on `tests/launcher_smoke.py`:** when invoked inside the IDE agent's Chromium systemd cgroup scope (`app-org.chromium.Chromium-*.scope`), Qt's internal `qt.qpa.services` logged `Failed to register with host portal ... Connection already associated with an application ID` against `dbus-run-session`, tripping `launcher_smoke.py`'s stderr check even though `PortalShortcut` `CreateSession`/`BindShortcuts` completed on D-Bus; no `App info not found` occurred.
- **Split `.deb` packaging & extracted smoke tests (`0.5.0-10`, distro Qt `6.10.2` mode):**
  - Built [`shellstead_0.5.0-10_amd64.deb`](../scripts/package_linux.py) (`Suggests: shellstead-webengine (= 0.5.0-10)`, Chromium-free) and [`shellstead-webengine_0.5.0-10_amd64.deb`](../packaging/linux/copyright-webengine) (`Depends: ..., shellstead (= 0.5.0-10)`, distro `libqt6webenginequick6` / `qml6-module-qtwebengine` / `qml6-module-qtwebengine-controlsdelegates` / `qml6-module-qtwebchannel`).
  - **`tests/package_smoke.py` (base `.deb` only):** **PASS** (`"qt_loaded_only_from_package": true`, `"webengine_plugin_loaded": false`, `html-overlay` absent and HTML overlay rejected, clean child-shell env, live GUI reconnect).
  - **`tests/package_smoke.py --webengine` (base + `shellstead-webengine` extracted together):** **PASS** (`"qt_loaded_only_from_package": true`, `"webengine_plugin_loaded": true`, `shellstead-webengine.so` and distro `libQt6WebEngineQuick.so.6.10.2` mapped, `html-overlay` advertised, HTML overlay opened/closed, clean child-shell env, live GUI reconnect).

### About dialog WebEngine status and CLI overrides — 2026-11-15

- **About dialog & CLI precedence unit tests ([`tests/gui_bridge_test.cpp`](../tests/gui_bridge_test.cpp)):**
  - Verified `format_webengine_summary()` across loaded exact match (`Loaded · Qt WebEngine 6.10.2 (Chromium 130.0.6723.192)`), allowed same-minor Qt patch mismatch (`host Qt` annotation), external plugin version mismatch (`plugin v...` annotation), disabled state, missing plugin, and failure diagnostics, plus `CLI > env > default` override precedence (`--no-webengine` / `--webengine off` overriding `SHELLSTEAD_WEBENGINE_PLUGIN=1`, `--webengine auto|on` overriding `SHELLSTEAD_WEBENGINE_PLUGIN=0`, and explicit path selection).
- **Bundled-prefix WebEngine isolation & layout stabilization (`src/gui/webengine_plugin.cpp`, `src/gui/qml/Main.qml`, `src/gui/qml/SessionView.qml`, `tests/gui_driver.cpp`, `tests/package_smoke.py`):**
  - Restricted bundled/extracted `/lib/shellstead/bin` and `/lib64/shellstead/bin` binaries in [`src/gui/webengine_plugin.cpp`](../src/gui/webengine_plugin.cpp) to resolve their adjacent `../webengine` directory rather than falling back to host `/usr/lib/shellstead/webengine`, preventing extracted base-package tests from loading a host-installed `shellstead-webengine` plugin.
  - Replaced Qt 6.10 `RowLayout` / `SplitView` split containers in [`Main.qml`](../src/gui/qml/Main.qml) and [`SessionView.qml`](../src/gui/qml/SessionView.qml) with anchor- and ratio-bound `Item` containers so hiding the sidebar immediately reclaims full width across single and split terminal panes.
  - Updated [`tests/gui_driver.cpp`](../tests/gui_driver.cpp) to wait for `quickWindow` dismissal and reactivate the main window before testing window-scoped `Ctrl+Shift+B` shortcuts, and tightened [`tests/package_smoke.py`](../tests/package_smoke.py) to verify `libQt6WebEngine*` and `shellstead-webengine.so` mapping directly under `/proc/<pid>/maps` (both without the plugin and under `--no-webengine`).
- **CTest & Xvfb smoke verification (after final C++ edits):**
  - `build` (headless): **30/30 passed** in `32.17 s`.
  - `build-release`: **33/33 passed** in `40.05 s`; `build-gui` (`SHELLSTEAD_CLANG_TIDY=ON`): **33/33 passed** in `50.03 s`.
  - `tests/gui_smoke.py` under XCB Xvfb (`QT_QPA_PLATFORM=xcb QSG_RHI_BACKEND=opengl LIBGL_ALWAYS_SOFTWARE=1 XDG_SESSION_TYPE=x11 dbus-run-session -- xvfb-run -a -s "-screen 0 1280x800x24"` against `build-release`): **4/4 back-to-back passes** (`2/2` on `--webengine off`, `2/2` on `--webengine on`, all 4 stages each; verifying `aboutWebEngineLabel` reflects disabled vs loaded Qt WebEngine / Chromium version).
  - Live `build-release/shellstead` (`QT_QPA_PLATFORM=offscreen`) `/proc/<pid>/maps` smoke check confirmed `shellstead-webengine.so` and `libQt6WebEngineCore` load for default, `--webengine auto` (over `SHELLSTEAD_WEBENGINE_PLUGIN=0`), and explicit `--webengine <path>`, while remaining unmapped for `--no-webengine`, `--webengine off` (over `=1`), and an invalid `--webengine` path (`exit 0`).
- **Remaining open gates:** interactive desktop `apt`/Discover install, upgrade, and removal (`0.5.0-10`), ASan/TSan builds on the plugin code path, compositor-interactive Wayland `GlobalShortcuts` prompts, Win32/Carbon/standalone X11 validation, `16`-pane `60 Hz` batching, extended soaks, native Windows/macOS execution, remote CI, and real agent testing (`R06`).

## Full GUI and workspace layout persistence — 2026-11-19

- **Daemon layout & local GUI layout persistence ([`src/layout.cpp`](../src/layout.cpp), [`src/mux.cpp`](../src/mux.cpp), [`src/gui/gui_layout_store.cpp`](../src/gui/gui_layout_store.cpp), [`src/gui/bridge.cpp`](../src/gui/bridge.cpp), [`src/gui/main.cpp`](../src/gui/main.cpp), [`src/gui/qml/Main.qml`](../src/gui/qml/Main.qml)):**
  - Verified in [`tests/layout_test.cpp`](../tests/layout_test.cpp) that v1 daemon layout validation accepts and rejects optional `selectedWindow`, per-window `selected` session IDs, and per-window `ui` (`fontSize` in `6..72`, `theme` in `dark|light`) while preserving backward compatibility with minimal v1 layouts.
  - Verified in [`tests/mux_restore_test.cpp`](../tests/mux_restore_test.cpp) that `session.select`, `font.inc`, and `theme.set` trigger automatic persistence on tick and restore non-last selected workspace/session plus `ui.fontSize` / `ui.theme` across a full daemon restart.
  - Verified in [`tests/gui_bridge_test.cpp`](../tests/gui_bridge_test.cpp) that [`gui_layout_store.cpp`](../src/gui/gui_layout_store.cpp) resolves `<socket>.gui-layout.json` / `<token_dir>/shellstead.gui-layout.json`, round-trips window geometry, sidebar state, preferred multi-panel swarm mode, and nested `rowColWeights` matrices via `QSaveFile`, clamps out-of-range values, prunes default-only entries, and ignores corrupt or unsupported-version files.
- **CTest & static analysis verification (after final C++ edits):**
  - `build` (headless, `SHELLSTEAD_BUILD_GUI=OFF`): **30/30 passed** in `8.17 s`.
  - `build-gui` (`SHELLSTEAD_CLANG_TIDY=ON`, `SHELLSTEAD_BUILD_GUI=ON`, `SHELLSTEAD_WEBENGINE=ON`): built cleanly with zero `clang-tidy` warnings and passed **33/33** in `13.60 s`.
  - `build-release` (`-O3 -DNDEBUG`, Ghostty `ReleaseFast`, `SHELLSTEAD_BUILD_GUI=ON`, `SHELLSTEAD_WEBENGINE=ON`): **33/33 passed** in `12.23 s`.
  - `clangd 23.1.0 --check` against `build-gui`: **0 AST diagnostics** on [`src/layout.cpp`](../src/layout.cpp), [`src/gui/gui_layout_store.cpp`](../src/gui/gui_layout_store.cpp), [`src/gui/main.cpp`](../src/gui/main.cpp), and [`tests/gui_bridge_test.cpp`](../tests/gui_bridge_test.cpp), with zero new diagnostics on touched lines in [`src/mux.cpp`](../src/mux.cpp) and [`tests/gui_driver.cpp`](../tests/gui_driver.cpp).
  - Protocol schema (`scripts/generate_schema.py --check`, `93` commands), offline architecture atlas (`scripts/build_architecture_docs.py --check`, `32` rendered diagrams / `7` generated docs), branding (`tests/clean_branding_test.py`), and `git diff --check` all passed (`exit 0`).
- **Xvfb GUI smoke verification (`build-release`, `QT_QPA_PLATFORM=xcb QSG_RHI_BACKEND=opengl LIBGL_ALWAYS_SOFTWARE=1 XDG_SESSION_TYPE=x11 dbus-run-session -- xvfb-run -a -s "-screen 0 1280x800x24"`):**
  - **`tests/gui_smoke.py --webengine off`:** **PASS** (`exercise`, `reconnect`, `persist-setup`, `persist-reconnect`, and `persist-restart`).
  - **`tests/gui_smoke.py --webengine on`:** **PASS** (`exercise`, `reconnect`, `persist-setup`, `persist-reconnect`, and `persist-restart`).
  - Both runs verified that window size (`1040×700`), hidden sidebar + widened `sidebarPreferredWidth`, `light` theme, `fontSize = 15`, active workspace/companion session (`ops` / `watcher` under root `ops-root`), swarm `grid` mode + `lastMultiPanelSwarmMode`, promoted lead tile (`watcher`), hidden companion (`metrics`), and custom resized grid `colWeights` persist across both live GUI reconnect and full daemon restart with regenerated session UUIDs.
- **Remaining open gates:** unchanged (Wayland live-compositor positioning behavior, ASan/TSan on layout persistence path, native Windows/macOS execution, `0.5.0-10` desktop `apt`/Discover install/upgrade/remove, `16`-pane `60 Hz` batching, extended soaks, remote CI, and real agent testing `R06`).
