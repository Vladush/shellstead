# Reproduce native release checks

Windows and macOS hosts have not yet been executed locally; the procedures below
describe reproducible native release verification rather than recorded Windows or
macOS passes. Run from the repository root checkout. The CI workflow defines
Windows/MSVC, macOS/Apple Clang, and Linux toolchains; remote CI execution is not
implied.

Install the repo's pinned build/test dependencies on the target OS: CMake 3.28+
(CI pins its exact version), a C++23 compiler, the pinned Ghostty-compatible Zig,
Python 3.11+, Node for hook fixtures, Qt 6.8+ with matching private Gui headers,
Quick/QuickControls/ShaderTools/Test modules, and `tests/requirements.txt`.
Use the versions and dependency hashes in `CMakeLists.txt`,
`.github/workflows/ci.yml` and `scripts/prefetch_ghostty.py`.

## Windows: actual MSVC and ConPTY

Run in an x64 Visual Studio developer PowerShell, in this checkout. Set the Qt
path to the installed matching MSVC SDK. These commands do not install software
or upload the collected evidence.

```powershell
python -m pip install -r tests/requirements.txt
cmake -S . -B build-native -A x64 -DSHELLSTEAD_BUILD_GUI=ON -DBUILD_TESTING=ON -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/msvc2022_64
cmake --build build-native --config Release --parallel 2
python scripts/validate_native.py --build-dir build-native --expect-platform Windows --configuration Release --gui --output build-native/native-evidence
```

The runner resolves multi-configuration `.exe` paths, runs CTest with a JUnit log,
then real persistence/UTF-8/wait and GUI/launcher fixtures over AF_UNIX and
authenticated TCP. A failed transport is retained as a failure; it is not silently
replaced by TCP. Windows build-agent sessions without a usable desktop must omit
`--gui` and record that GUI execution remains pending. Linux `/proc` resource tests
skip explicitly; portable backend/retirement tests still run.

Also exercise ConPTY output while resizing and closing the window, clipboard and
IME, Win32 shortcut registration/collision/focus, and repeated GUI launches. Record
Direct3D adapter/driver, display scaling, OS version, surviving fixture children and
process handle counts. Do not infer these checks from compilation or GUI screenshots.

## macOS: actual POSIX PTY and Metal

Run from a logged-in macOS desktop with Apple Clang and a matching Qt SDK:

```sh
python3 -m pip install -r tests/requirements.txt
cmake -S . -B build-native -DCMAKE_BUILD_TYPE=Release -DSHELLSTEAD_BUILD_GUI=ON -DBUILD_TESTING=ON -DCMAKE_PREFIX_PATH="$HOME/Qt/6.8.3/macos"
cmake --build build-native --parallel 2
QSG_RHI_BACKEND=metal python3 scripts/validate_native.py --build-dir build-native --expect-platform Darwin --gui --output build-native/native-evidence
```

Exercise foreground groups that outlive their shell, close during output and input,
Carbon shortcut focus/collision, keyboard modifiers, IME and multi-monitor scaling.
The Linux pidfd and `/proc` checks do not validate macOS's process-identity fallback.
Record Apple Silicon/Intel, macOS version and actual Metal adapter/backend.

## Evidence and interpretation

`native-validation.json` records host identity, compiler/build settings, production
source and daemon hashes, each command/exit status, and explicit CTest skips.
Per-check logs, JUnit output and isolated fixture screenshots remain beside it.
The runner rejects an OS mismatch before executing tests, so cross-compiling from
Linux cannot create a native pass receipt. It uses synthetic terminal content and
does not touch an existing user daemon or session.

For Linux validation of the runner itself, use `--expect-platform Linux` and an
existing build. `--gui` opens short-lived test windows; under Xvfb it validates
software rendering only. Native Wayland and XWayland can be selected explicitly
with `QT_QPA_PLATFORM=wayland` or `xcb`. GPU swap callbacks are not evidence of
physical scan-out latency or a sustained 120 Hz rendering budget.
