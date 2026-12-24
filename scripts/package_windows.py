#!/usr/bin/env python3
"""Stage Windows x64 binaries, Qt runtime, portable ZIP, and Inno Setup installer."""
import argparse
import glob
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

REPO = Path(__file__).resolve().parents[1]
ISS_TEMPLATE = REPO / "packaging/windows/shellstead.iss"


def run(*args, **kwargs):
    try:
        return subprocess.run(
            [str(x) for x in args],
            check=True,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            **kwargs,
        ).stdout.strip()
    except subprocess.CalledProcessError as err:
        if err.stdout:
            sys.stderr.write(err.stdout if err.stdout.endswith("\n") else err.stdout + "\n")
        if err.stderr:
            sys.stderr.write(err.stderr if err.stderr.endswith("\n") else err.stderr + "\n")
        raise


def copy_file(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)


def copy_tree_filtered(source_dir, target_dir):
    for item in source_dir.rglob("*"):
        if item.is_file() and "__pycache__" not in item.parts:
            copy_file(item, target_dir / item.relative_to(source_dir))


def copy_qt_runtime_file(qt_prefix, bin_dir, relative):
    """Copy a runtime file that windeployqt may omit from its Qt SDK source.

    windeployqt is not exhaustive for optional QML plugins (notably
    QtPositioningQuick and QtWebEngine ControlsDelegates). Prefer the SDK copy
    over failing a release for a file that is present but not auto-deployed.
    """
    target = bin_dir / relative
    if target.is_file():
        return True
    if relative.startswith(("qml/", "resources/", "translations/")):
        candidates = [qt_prefix / relative]
    else:
        candidates = [qt_prefix / "bin" / relative, qt_prefix / relative]
    for source in candidates:
        if source.is_file():
            copy_file(source, target)
            return True
    return False


def locate_executable(build, configuration, name):
    for folder in (build / configuration, build):
        candidate = folder / name
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"Missing built binary {name} in {build}")


def locate_webengine_plugin(build, configuration):
    name = "shellstead-webengine.dll"
    candidates = (
        build / configuration / "webengine" / name,
        build / "webengine" / name,
        build / configuration / name,
        build / name,
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"Missing built WebEngine plugin {name} in {build}")


def resolve_qt_paths(qt_arg):
    qt = Path(qt_arg).resolve()
    qmake = None
    for name in ("qmake.exe", "qmake6.exe"):
        candidate = qt / "bin" / name
        if candidate.is_file():
            qmake = candidate
            break
    if not qmake:
        raise RuntimeError(f"Could not locate qmake.exe under {qt / 'bin'}")
    windeployqt = qt / "bin/windeployqt.exe"
    if not windeployqt.is_file():
        raise RuntimeError(f"Could not locate windeployqt.exe under {qt / 'bin'}")
    props = {}
    for line in run(qmake, "-query").splitlines():
        if ":" in line:
            key, value = line.split(":", 1)
            props[key.strip()] = value.strip()
    if not props.get("QT_VERSION", "").startswith("6."):
        raise RuntimeError(f"Unexpected Qt version from {qmake}: {props.get('QT_VERSION')}")
    return {
        "prefix": qt,
        "version": props["QT_VERSION"],
        "libs": Path(props["QT_INSTALL_LIBS"]).resolve(),
        "windeployqt": windeployqt,
    }


def _redist_version_key(path):
    parts = []
    for token in path.name.split("."):
        if not token.isdigit():
            return (0, ())
        parts.append(int(token))
    return (1, tuple(parts))


def find_msvc_crt_dlls(cache_text=""):
    redist_dirs = []
    compiler_match = re.search(r"^CMAKE_CXX_COMPILER:FILEPATH=(.+)$", cache_text, re.M)
    if compiler_match:
        compiler = Path(compiler_match[1].strip()).resolve()
        for parent in compiler.parents:
            if parent.name.lower() == "vc":
                candidate = parent / "Redist/MSVC"
                if candidate.is_dir():
                    redist_dirs.append(candidate)
                break

    patterns = []
    redist_env = os.environ.get("VCToolsRedistDir", "").strip()
    if redist_env:
        patterns.append(str(Path(redist_env) / "x64/Microsoft.VC*.CRT/*.dll"))
    install_roots = []
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        try:
            path = run(vswhere, "-latest", "-prerelease", "-property", "installationPath")
            if path:
                install_roots.append(Path(path))
        except subprocess.CalledProcessError:
            pass
    for year in ("18", "2026", "2022", "2019"):
        for edition in ("Enterprise", "Professional", "Community", "BuildTools"):
            candidate = Path(rf"C:\Program Files\Microsoft Visual Studio\{year}\{edition}")
            if candidate.is_dir():
                install_roots.append(candidate)
    for root in install_roots:
        candidate = root / "VC/Redist/MSVC"
        if candidate.is_dir():
            redist_dirs.append(candidate)

    seen_roots = set()
    for redist_dir in redist_dirs:
        key = str(redist_dir.resolve()).lower()
        if key in seen_roots:
            continue
        seen_roots.add(key)
        subdirs = [d for d in redist_dir.iterdir() if d.is_dir()]
        subdirs.sort(key=_redist_version_key, reverse=True)
        for ver_dir in subdirs:
            patterns.append(str(ver_dir / "x64/Microsoft.VC*.CRT/*.dll"))

    wanted_prefixes = ("vcruntime140", "msvcp140", "concrt140")
    found = {}
    for pattern in patterns:
        for match in sorted(glob.glob(pattern)):
            dll = Path(match)
            lower = dll.name.lower()
            if lower.startswith(wanted_prefixes) and lower not in found:
                found[lower] = dll
    return sorted(found.values(), key=lambda p: p.name.lower())


def find_iscc(explicit):
    candidates = []
    if explicit:
        candidates.append(Path(explicit))
    on_path = shutil.which("ISCC") or shutil.which("iscc")
    if on_path:
        candidates.append(Path(on_path))
    candidates.extend([
        Path(r"C:\Program Files (x86)\Inno Setup 6\ISCC.exe"),
        Path(r"C:\Program Files\Inno Setup 6\ISCC.exe"),
    ])
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise RuntimeError("Could not locate Inno Setup compiler (ISCC.exe)")


def env_without_qt(qt_prefix):
    env = os.environ.copy()
    resolved_qt = qt_prefix.resolve()
    kept = []
    for entry in env.get("PATH", "").split(os.pathsep):
        if not entry:
            continue
        try:
            path = Path(entry).resolve()
            if path == resolved_qt or path.is_relative_to(resolved_qt):
                continue
        except OSError:
            pass
        kept.append(entry)
    env["PATH"] = os.pathsep.join(kept)
    for var in ("QT_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH"):
        env.pop(var, None)
    return env


def smoke_test_stage(bin_dir, expected_version, qt_prefix):
    env = env_without_qt(qt_prefix)
    shellstead_exe = bin_dir / "shellstead.exe"
    ctl_exe = bin_dir / "shellsteadctl.exe"
    muxd_exe = bin_dir / "shellstead-muxd.exe"

    got_ver = run(shellstead_exe, "--version", env=env)
    if got_ver != expected_version:
        raise RuntimeError(f"Staged shellstead.exe --version returned {got_ver!r}, expected {expected_version!r}")

    with tempfile.TemporaryDirectory(prefix="shellstead-win-smoke-") as temp_dir:
        temp = Path(temp_dir)
        agent_home = temp / "agent-home"
        agent_home.mkdir()
        run(ctl_exe, "agent", "install", "--agent", "claude", "--root", agent_home, "--python", sys.executable, "--dry-run", env=env)

        smoke = temp / "smoke"
        smoke.mkdir()
        sock = smoke / "s.sock"
        ready = smoke / "s.ready.json"
        token = smoke / "s.token"
        proc = subprocess.Popen(
            [
                str(muxd_exe),
                "--tcp-only",
                "--tcp-port",
                "0",
                "--socket",
                str(sock),
                "--ready-file",
                str(ready),
                "--token-file",
                str(token),
            ],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            deadline = time.monotonic() + 10.0
            while not ready.is_file():
                if proc.poll() is not None:
                    out = proc.stdout.read() if proc.stdout else ""
                    raise RuntimeError(f"Staged shellstead-muxd.exe exited early ({proc.returncode}): {out}")
                if time.monotonic() >= deadline:
                    raise RuntimeError("Timed out waiting for staged shellstead-muxd.exe readiness file")
                time.sleep(0.05)
            endpoint = json.loads(ready.read_text(encoding="utf8"))["socket"]
            reply = json.loads(run(ctl_exe, "version", "--socket", endpoint, "--token-file", token, "--json", env=env))
            if not reply.get("ok"):
                raise RuntimeError(f"Staged version RPC failed: {reply}")
            run(ctl_exe, "daemon", "stop", "--socket", endpoint, "--token-file", token, env=env)
            proc.wait(timeout=10)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=10)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--qt", type=Path, required=True, help="Qt SDK prefix directory (e.g. Qt/6.8.3/msvc2022_64)")
    p.add_argument("--notices", type=Path, required=True)
    p.add_argument("--output-dir", type=Path, required=True)
    p.add_argument("--configuration", default="Release")
    p.add_argument("--revision", default=None)
    p.add_argument("--iscc", default=None, help="Optional explicit path to Inno Setup ISCC.exe")
    p.add_argument("--no-installer", action="store_true", help="Skip building the Inno Setup .exe installer")
    a = p.parse_args()

    if platform.system() != "Windows" or platform.machine().lower() not in {"amd64", "x86_64"}:
        p.error("package_windows.py must run on Windows x64")

    build = a.build.resolve()
    notices = a.notices.resolve()
    output_dir = a.output_dir.resolve()
    qt_info = resolve_qt_paths(a.qt)
    qt_version = qt_info["version"]

    if not (notices / "sources.json").is_file():
        p.error("Run collect_package_notices.py --platform windows before packaging")
    manifest = json.loads((notices / "sources.json").read_text(encoding="utf8"))
    if any(x["version"] != qt_version for x in manifest if x["name"].startswith("qt")):
        p.error("Qt notices and SDK versions differ")

    cache = (build / "CMakeCache.txt").read_text(encoding="utf8")
    qt_dir_match = re.search(r"^Qt6_DIR:PATH=(.+)$", cache, re.M)
    if not qt_dir_match or Path(qt_dir_match[1].strip()).resolve() != (qt_info["libs"] / "cmake/Qt6").resolve():
        p.error("Build and package must use the same Qt SDK")

    shellstead_bin = locate_executable(build, a.configuration, "shellstead.exe")
    muxd_bin = locate_executable(build, a.configuration, "shellstead-muxd.exe")
    ctl_bin = locate_executable(build, a.configuration, "shellsteadctl.exe")
    headless_bin = locate_executable(build, a.configuration, "shellstead-headless.exe")
    webengine_enabled = re.search(r"^SHELLSTEAD_WEBENGINE:BOOL=ON$", cache, re.M) is not None
    webengine_plugin = locate_webengine_plugin(build, a.configuration) if webengine_enabled else None

    version = run(shellstead_bin, "--version")
    cmake_rev_match = re.search(r"^SHELLSTEAD_PACKAGE_REVISION:STRING=(.*)$", cache, re.M)
    cmake_rev = cmake_rev_match[1].strip() if cmake_rev_match else ""
    revision = a.revision if a.revision is not None else (cmake_rev or "1")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) or not re.fullmatch(r"[0-9]+", revision):
        p.error("Invalid package version/revision")
    if cmake_rev and revision != cmake_rev:
        p.error(f"--revision {revision} disagrees with build SHELLSTEAD_PACKAGE_REVISION={cmake_rev}")

    full_version = f"{version}-{revision}"
    stage_name = f"shellstead-{full_version}-windows-x64"
    output_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="shellstead-win-") as temp_dir:
        work = Path(temp_dir)
        stage = work / stage_name
        bin_dir = stage / "bin"
        bin_dir.mkdir(parents=True)

        for src in (shellstead_bin, muxd_bin, ctl_bin, headless_bin):
            copy_file(src, bin_dir / src.name)

        qml_scan = work / "qml-scan"
        qml_scan.mkdir()
        copy_file(REPO / "src/gui/qml/Main.qml", qml_scan / "Main.qml")
        copy_file(REPO / "src/gui/qml/SessionView.qml", qml_scan / "SessionView.qml")
        if webengine_plugin is not None:
            copy_file(REPO / "src/gui/qml/WebOverlay.qml", qml_scan / "WebOverlay.qml")

        if webengine_plugin is not None:
            webengine_dir = bin_dir / "webengine"
            copy_file(webengine_plugin, webengine_dir / webengine_plugin.name)
            copy_file(REPO / "src/gui/qml/WebOverlay.qml", webengine_dir / "WebOverlay.qml")

        deploy_env = os.environ.copy()
        deploy_env["PATH"] = str(qt_info["prefix"] / "bin") + os.pathsep + deploy_env.get("PATH", "")
        run(
            qt_info["windeployqt"],
            "--release",
            "--force",
            "--no-compiler-runtime",
            "--no-opengl-sw",
            "--no-system-d3d-compiler",
            "-svg",
            "--qmldir",
            qml_scan,
            bin_dir / "shellstead.exe",
            env=deploy_env,
        )

        required_rel = [
            "Qt6Core.dll",
            "Qt6Gui.dll",
            "Qt6Quick.dll",
            "Qt6Widgets.dll",
            "Qt6Svg.dll",
            "platforms/qwindows.dll",
            "imageformats/qsvg.dll",
            "iconengines/qsvgicon.dll",
        ]
        if webengine_plugin is not None:
            required_rel += [
                "webengine/shellstead-webengine.dll",
                "webengine/WebOverlay.qml",
                "QtWebEngineProcess.exe",
                "Qt6WebEngineCore.dll",
                "Qt6WebEngineQuick.dll",
                "Qt6WebChannel.dll",
                "Qt6WebChannelQuick.dll",
                "Qt6Positioning.dll",
                "Qt6PositioningQuick.dll",
                "qml/QtWebEngine/qmldir",
                "qml/QtWebEngine/qtwebenginequickplugin.dll",
                "qml/QtWebEngine/ControlsDelegates/qmldir",
                "resources/qtwebengine_resources.pak",
                "resources/qtwebengine_resources_100p.pak",
                "resources/qtwebengine_resources_200p.pak",
                "resources/icudtl.dat",
                "resources/v8_context_snapshot.bin",
                "translations/qtwebengine_locales/en-US.pak",
            ]
        # windeployqt does not always recurse into optional QML plugin
        # directories or deploy quick-module DLLs even when the SDK contains
        # them. Fill those gaps from the same Qt prefix before verifying.
        for relative in required_rel:
            copy_qt_runtime_file(qt_info["prefix"], bin_dir, relative)
        if webengine_plugin is not None:
            for relative_dir in ("qml/QtWebEngine", "qml/QtPositioning", "qml/QtWebChannel"):
                source = qt_info["prefix"] / relative_dir
                if source.is_dir():
                    copy_tree_filtered(source, bin_dir / relative_dir)

        missing_qt = [rel for rel in required_rel if not (bin_dir / rel).is_file()]
        if missing_qt:
            raise RuntimeError(f"Qt SDK and windeployqt lack required runtime files: {missing_qt}")

        crt_dlls = find_msvc_crt_dlls(cache)
        if not crt_dlls:
            raise RuntimeError("Could not locate MSVC x64 CRT redistributable DLLs")
        for dll in crt_dlls:
            copy_file(dll, bin_dir / dll.name)

        share = stage / "share/shellstead"
        copy_tree_filtered(REPO / "hooks", share / "hooks")
        copy_tree_filtered(REPO / "skills", share / "skills")
        copy_file(REPO / "scripts/install_hooks.py", share / "scripts/install_hooks.py")

        doc = stage / "doc"
        if webengine_plugin is not None:
            missing_webengine_notices = [
                mod for mod in ("qtwebengine", "qtwebchannel", "qtpositioning")
                if not (notices / mod).is_dir()
            ]
            if missing_webengine_notices:
                raise RuntimeError(
                    "Missing bundled WebEngine notices; run collect_package_notices.py --with-webengine: "
                    + ", ".join(missing_webengine_notices)
                )
        copy_file(REPO / "LICENSE", doc / "LICENSE")
        copy_file(REPO / "README.md", doc / "README.md")
        copy_tree_filtered(notices, doc / "third-party")

        binaries = sorted(x for x in bin_dir.rglob("*") if x.is_file() and x.suffix.lower() in {".exe", ".dll"})
        record = {
            "version": full_version,
            "architecture": "x86_64",
            "qt": qt_version,
            "source_commit": run("git", "-C", REPO, "rev-parse", "HEAD"),
            "source_dirty": bool(run("git", "-C", REPO, "status", "--porcelain")),
            "crt_dll_sources": {dll.name: str(dll) for dll in crt_dlls},
            "bundled_dlls": [str(x.relative_to(bin_dir)).replace("\\", "/") for x in binaries if x.suffix.lower() == ".dll"],
            "binary_sha256": {
                str(x.relative_to(stage)).replace("\\", "/"): hashlib.sha256(x.read_bytes()).hexdigest()
                for x in binaries
            },
        }
        (doc / "build-manifest.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf8")

        smoke_test_stage(bin_dir, version, qt_info["prefix"])

        zip_path = output_dir / f"{stage_name}-portable.zip"
        with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
            for item in sorted(stage.rglob("*")):
                if item.is_file():
                    zf.write(item, arcname=str(item.relative_to(work)).replace("\\", "/"))
        print(f"Portable archive: {zip_path}")

        if not a.no_installer:
            iscc = find_iscc(a.iscc)
            setup_base = f"{stage_name}-setup"
            run(
                iscc,
                f"/DMyAppVersion={version}",
                f"/DMyAppFullVersion={full_version}",
                f"/DMyNumericVersion={version}.{revision}",
                f"/DMyStageDir={stage}",
                f"/DMyLicenseFile={REPO / 'LICENSE'}",
                f"/O{output_dir}",
                f"/F{setup_base}",
                ISS_TEMPLATE,
            )
            setup_exe = output_dir / f"{setup_base}.exe"
            if not setup_exe.is_file():
                raise RuntimeError(f"Expected Inno Setup output missing: {setup_exe}")
            with setup_exe.open("rb") as stream:
                if stream.read(2) != b"MZ":
                    raise RuntimeError(f"Invalid PE signature in {setup_exe}")

            install_dir = work / "installed"
            run(
                setup_exe,
                "/VERYSILENT",
                "/SUPPRESSMSGBOXES",
                "/NORESTART",
                "/CURRENTUSER",
                "/TASKS=",
                f"/DIR={install_dir}",
                env=env_without_qt(qt_info["prefix"]),
            )
            installed_ver = run(install_dir / "bin/shellstead.exe", "--version", env=env_without_qt(qt_info["prefix"]))
            if installed_ver != version:
                raise RuntimeError(f"Installed shellstead.exe --version returned {installed_ver!r}, expected {version!r}")
            print(f"Installer: {setup_exe}")


if __name__ == "__main__":
    main()
