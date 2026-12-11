# Contributing to Shellstead

Thank you for your interest in contributing to Shellstead!

## Development Prerequisites

- CMake 3.28+, C++23 compiler, Git, Zig 0.17.x (`0.17.1` tested), Python 3.11+
- Optional GUI: Qt 6.8+ (`Core`, `Gui`, `Widgets`, `Quick`, `QuickControls2`, `ShaderTools`, and private `Gui` headers; `DBus` on Linux)
- Python test packages (for protocol conformance & MCP tests): `pip install -r tests/requirements.txt`

## Building & Testing

Headless build and tests:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

GUI build with Core Guidelines checks (`clang-tidy`):

```sh
cmake -S . -B build-gui -DCMAKE_BUILD_TYPE=Debug -DSHELLSTEAD_BUILD_GUI=ON \
  -DSHELLSTEAD_CLANG_TIDY=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build-gui --parallel 4
ctest --test-dir build-gui --output-on-failure
```

Linux GUI smoke test (headless Xvfb):

```sh
QT_QPA_PLATFORM=xcb QSG_RHI_BACKEND=opengl LIBGL_ALWAYS_SOFTWARE=1 \
  XDG_SESSION_TYPE=x11 dbus-run-session -- xvfb-run -a -s "-screen 0 1280x800x24" \
  python3 tests/gui_smoke.py --daemon build-gui/shellstead-muxd \
  --cli build-gui/shellsteadctl --driver build-gui/gui-driver --output /tmp/shellstead-smoke
```

## Protocol & Documentation Generators

Whenever you update `protocol/commands.json` or files in `docs/architecture/`:

```sh
python3 scripts/generate_schema.py --check
python3 scripts/build_architecture_docs.py --check
python3 tests/clean_branding_test.py
```

If modifying Mermaid diagrams under `docs/architecture/diagrams/`, re-render SVGs via `tools/diagrams` before running `build_architecture_docs.py`.

## Code Style & Expectations

- Follow C++23 and Qt 6 best practices; changes must compile cleanly under `.clang-tidy` (`WarningsAsErrors: '*'`).
- Avoid unchecked `operator[]` indexing on containers in C++ code; prefer `.at()`, `.value()`, `.emplace()`, or `std::span::subspan()`.
- Keep pull requests focused and include regression tests for bug fixes.

## Offline & Air-Gapped Export

To package the clean source tree and a verified Git bundle for transfer to an offline machine:

```sh
python3 scripts/export_repository.py /path/to/shellstead-repository.zip
```

On the destination machine, unpack the archive into a temporary directory and run `bash install.sh` (or `bash install.sh /custom/destination`; default `$HOME/Projects/shellstead`, implemented in [import_bundle.sh](scripts/import_bundle.sh)). The exporter requires a clean working tree and checks generated documentation before creating the bundle.

For offline builds without network access, pass `-DFETCHCONTENT_SOURCE_DIR_GHOSTTY=...`, `-DFETCHCONTENT_SOURCE_DIR_JSON=...`, and `-DFETCHCONTENT_SOURCE_DIR_CLI11=...` to CMake, alongside `python3 scripts/prefetch_ghostty.py --zig /path/to/zig`.
