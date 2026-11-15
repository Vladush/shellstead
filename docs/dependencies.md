# Dependency sources

The source archive contains shellstead implementation, GLSL shaders, hooks and tests. Third-party libraries
are fetched by CMake at immutable commits; their repositories retain their licenses.

| Dependency | Pin | Top-level license |
|---|---|---|
| [Ghostty](https://github.com/ghostty-org/ghostty) | `83fb95624b0439ee660c2679b43b38c8b63769cd` (v1.4.0) | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) | `9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03` (v3.11.3) | MIT |
| [CLI11](https://github.com/CLIUtils/CLI11) | `6c7b07a878ad834957b98d0f9ce1dbe0cb204fc9` (v2.4.2) | BSD-3-Clause |

Ghostty's own `build.zig.zon` pins its transitive dependencies. The optional prefetch
script uses those exact package hashes and their original archive sources. It does
not replace or patch any third-party source. Distribution of built binaries should
carry the applicable dependency notices, including those of transitive libraries.

Qt 6.8+ is an externally supplied SDK; Linux builds target either an official Qt SDK
(6.8.3+) or matching distribution Qt development packages (tested with 6.10.2). The GUI
uses Qt Core, Gui, Quick, QuickControls2, ShaderTools, DBus on Linux, and private
Gui/QRhi headers, plus Qt Test for the optional driver. Optional HTML/URL overlay
support (`shellstead-webengine`) builds as a separate startup-loaded Qt plugin module
(`src/gui/webengine_module.cpp`) that initializes `QtWebEngineQuick` directly if WebEngine
development headers are present or resolves `libQt6WebEngineQuick.so.6` via `QLibrary` and
the `QtWebEngine` QML modules at runtime, keeping Chromium outside `shellstead` itself.
Qt is not vendored. Retain the SDK/module license notices when distributing binaries.
Qt private API compatibility is limited across minor versions: rebuild and retest with
the selected SDK.
