# Validation record — Milestones 1–4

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
| Actual GUI launcher | PASS: agterm auto-started its detached daemon and reopened against the same live shell |
| GUI restart/live shell | PASS: separate GUI processes retained session ID, shell PID, shell-local variable and output emitted while no GUI was running |
| Agent hooks | PASS: preservation/idempotence/backups, malformed-config preflight, real emitter→CLI→daemon and Node event fixtures; real agent applications not run |
| Windows x86-64 core | PASS: ten current translation units cross-compiled with Zig C++; agtermctl.exe and agterm-muxd.exe linked with real Windows Ghostty static library |
| Native Windows / MSVC / Direct3D / hotkey runtime | NOT RUN: no Windows machine; cross-linking does not validate ConPTY runtime, native SDK or Qt Windows integration |
| Native macOS / Metal / Carbon runtime | NOT RUN: no macOS machine |
| AF_UNIX runtime | NOT RUN: runner prohibits AF_UNIX stream socket creation (EPERM); authenticated TCP-only tests selected explicitly |
| Global hotkey interaction, IME, physical HiDPI | NOT RUN; implementations/Qt integration require native desktop validation |
| Original Swift CLI/server differential suite | NOT RUN; 13 independent wire fixtures cover a subset, not full parity |
| Three-platform CI workflow | PROVIDED, not executed remotely |
| 120 FPS / latency / hardware GPU performance | NOT MEASURED; capture timer targets 120 Hz, presentation in this run was 60 Hz software Vulkan |

The GUI driver uses real QML components and `QTest` input events, not fake terminal
screens. It checks that an unrelated agent-status update does not erase an unfinished
prompt. Dashboard rendering is read-only and fits existing grids. A separate launcher
smoke script exercises the actual `agterm` executable's detached daemon launch and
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

## Reproduce

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAGTERM_BUILD_GUI=ON \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
python tests/gui_smoke.py --daemon build/agterm-muxd --cli build/agtermctl \
  --driver build/gui-driver --output build/gui-results
python tests/launcher_smoke.py --app build/agterm --cli build/agtermctl \
  --output build/gui-results
```

Use a real graphical session, or Linux Xvfb with an available OpenGL/Vulkan software
driver. The Qt offscreen/software scenegraph does not test QQuickRhiItem rendering.
If AF_UNIX is prohibited, add `-DAGTERM_TEST_TCP_ONLY=ON` and the explicit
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

LeakSanitizer is disabled only because this runner cannot support its process
inspection; this is not a leak-check pass. ThreadSanitizer was not run. Windows
native stress testing, macOS runtime checks, actual-agent testing, deployment,
performance measurements and full upstream conformance remain release gates.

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
| `.deb` creation/extraction | PASS: dpkg format, root-owned archive members, private runtime and public launchers; package version 0.4.1-1, amd64 |
| Desktop entry | PASS: desktop-file-validate; `agterm-x` command, System category, scalable icon |
| AppStream metadata and catalog | No errors; one expected warning for the absent public homepage, and informational hints for the private `local.*` ID and absent developer metadata. No fictitious homepage/organization is supplied. Strict AppStream validation is therefore not claimed. |
| Ubuntu dependency availability | PASS: all 35 required packages plus the recommended font package exist in Ubuntu 26.04 main/universe; libc/libstdc++ minimum versions satisfied in the archive indexes |
| Runtime linkage | PASS: all packaged ELF dependencies resolve; Qt/ICU loaded exclusively from the extracted package, relative RPATH and `qt.conf` |
| Actual extracted GUI | PASS: QRhi Vulkan/SwiftShader on authenticated TCP Xvfb; screenshot visually inspected |
| Window identity/icon | PASS: X11 WM_CLASS has `agterm-x`, matching StartupWMClass; `_NET_WM_ICON` is present |
| Child shell environment | PASS: private Qt paths are not injected into LD_LIBRARY_PATH, QT_PLUGIN_PATH or QML_IMPORT_PATH |
| State default and live reconnect | PASS: launcher uses XDG_STATE_HOME/agterm-x; GUI restart preserves session ID, shell PID and shell-local variable |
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
dpkg-deb --extract agterm-x_0.4.1-1_amd64.deb /tmp/agterm-x-package
python3 tests/package_smoke.py --root /tmp/agterm-x-package --output build/package-results
```

Add `--tcp-only` only for a runner that prohibits AF_UNIX. The installed application
uses its normal local socket by default. The test cleans up only its own temporary
daemon and state. It does not install packages, modify user agent configuration,
or assert that a package-manager transaction occurred.

## Shellstead 0.5.0 rebrand — 2026-11-08

The release is renamed from AgTerm-X. Original 0.4.1 evidence above is historical;
this entry describes the current source and binaries. The original four Git commits
remain intact. The previous uncommitted rename was unavailable, so the work resumed
from the saved `1bd7e04` bundle and was implemented in the current workspace.

| Check | Result / boundary |
|---|---|
| Release build | PASS: GCC 14.2, Qt 6.8.3, Zig 0.17.1; all four renamed executables and GUI driver |
| Core CTest | PASS: 6/6, including new environment-precedence test, both wire extension prefixes, dual child environment, legacy hook migration and legacy emitter environment |
| Original 0.4.1 regressions | PASS: unchanged CLI-wire, headless integration, mux integration and hook suites against the renamed binaries through legacy executable aliases |
| Real GUI controls and reconnect | PASS: QRhi Vulkan/SwiftShader on authenticated TCP Xvfb; splits, scratch, Quick, prompts, picker, dashboard, and separate GUI restart preserving shell/session state |
| Actual GUI launcher | PASS: detached daemon auto-launch and reattach retain shell PID and variable; fixed a token-filename mismatch found during rename validation |
| Extracted `.deb` | PASS: private Qt/ICU linkage, new state default, new window class and icon, clean child Qt environment, live reconnect, public legacy command aliases and `--version` = 0.5.0 |
| CMake installation | PASS: new binaries and six legacy executable aliases; installed aliases copy the installed binaries after RPATH processing |
| Desktop/package identity | PASS: desktop-file-validate; package `shellstead` 0.5.0-1 with Conflicts/Replaces for `agterm-x`; new AppStream ID and release metadata |
| Architecture | PASS: 32 Mermaid diagrams re-rendered; seven generated documents; source/hash/link checks; offline atlas loads all 32 images without JavaScript errors and fits desktop/mobile viewports |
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
