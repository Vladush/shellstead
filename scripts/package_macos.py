#!/usr/bin/env python3
"""Stage a self-contained macOS Shellstead.app bundle, .zip archive, and .dmg disk image."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import time

REPO = Path(__file__).resolve().parents[1]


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


def copy_file(source, target, executable=False):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    target.chmod(0o755 if executable else 0o644)


def copy_tree_filtered(source_dir, target_dir):
    for item in source_dir.rglob("*"):
        if item.is_file() and "__pycache__" not in item.parts:
            copy_file(item, target_dir / item.relative_to(source_dir), bool(item.stat().st_mode & 0o111))


def locate_executable(build, configuration, name):
    for folder in (build / configuration, build):
        candidate = folder / name
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"Missing built binary {name} in {build}")


def resolve_qt_paths(qt_arg):
    qt = Path(qt_arg).resolve()
    qmake = None
    for name in ("qmake6", "qmake"):
        candidate = qt / "bin" / name
        if candidate.is_file():
            qmake = candidate
            break
    if not qmake:
        raise RuntimeError(f"Could not locate qmake under {qt / 'bin'}")
    macdeployqt = qt / "bin/macdeployqt"
    if not macdeployqt.is_file():
        raise RuntimeError(f"Could not locate macdeployqt under {qt / 'bin'}")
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
        "macdeployqt": macdeployqt,
    }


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
    for var in (
        "DYLD_FRAMEWORK_PATH",
        "DYLD_LIBRARY_PATH",
        "DYLD_FALLBACK_FRAMEWORK_PATH",
        "DYLD_FALLBACK_LIBRARY_PATH",
        "QT_PLUGIN_PATH",
        "QML_IMPORT_PATH",
        "QML2_IMPORT_PATH",
    ):
        env.pop(var, None)
    return env


def smoke_test_bundle(app_bundle, expected_version, qt_prefix):
    env = env_without_qt(qt_prefix)
    macos_dir = app_bundle / "Contents/MacOS"
    shellstead_bin = macos_dir / "shellstead"
    ctl_bin = macos_dir / "shellsteadctl"
    muxd_bin = macos_dir / "shellstead-muxd"

    got_ver = run(shellstead_bin, "--version", env=env)
    if got_ver != expected_version:
        raise RuntimeError(f"Bundled shellstead --version returned {got_ver!r}, expected {expected_version!r}")

    cmds = json.loads(run(ctl_bin, "commands", "--json", env=env))
    if "commands" not in cmds or not cmds["commands"]:
        raise RuntimeError("Bundled shellsteadctl commands --json returned empty command registry")

    with tempfile.TemporaryDirectory(prefix="ss-mac-pkg-", dir="/tmp") as temp_dir:
        temp = Path(temp_dir)
        agent_home = temp / "agent-home"
        agent_home.mkdir()
        run(ctl_bin, "agent", "install", "--agent", "claude", "--root", agent_home, "--python", sys.executable, "--dry-run", env=env)

        smoke = temp / "smoke"
        smoke.mkdir(mode=0o700)
        sock = smoke / "s.sock"
        proc = subprocess.Popen(
            [str(muxd_bin), "--socket", str(sock)],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            deadline = time.monotonic() + 10.0
            while not sock.exists():
                if proc.poll() is not None:
                    out = proc.stdout.read() if proc.stdout else ""
                    raise RuntimeError(f"Bundled shellstead-muxd exited early ({proc.returncode}): {out}")
                if time.monotonic() >= deadline:
                    raise RuntimeError("Timed out waiting for bundled shellstead-muxd AF_UNIX socket")
                time.sleep(0.05)
            reply = json.loads(run(ctl_bin, "tree", "--socket", str(sock), "--json", env=env))
            if not reply.get("ok"):
                raise RuntimeError(f"Bundled tree RPC failed: {reply}")
            run(ctl_bin, "daemon", "stop", "--socket", str(sock), env=env)
            proc.wait(timeout=10)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=10)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--qt", type=Path, required=True, help="Qt SDK prefix directory (e.g. Qt/6.8.3/macos)")
    p.add_argument("--notices", type=Path, required=True)
    p.add_argument("--output-dir", type=Path, required=True)
    p.add_argument("--configuration", default="Release")
    p.add_argument("--revision", default=None)
    p.add_argument("--no-dmg", action="store_true", help="Skip creating the .dmg disk image")
    a = p.parse_args()

    if platform.system() != "Darwin":
        p.error("package_macos.py must run on macOS")

    machine = platform.machine().lower()
    arch = "arm64" if machine in {"arm64", "aarch64"} else "x86_64"

    build = a.build.resolve()
    notices = a.notices.resolve()
    output_dir = a.output_dir.resolve()
    qt_info = resolve_qt_paths(a.qt)
    qt_version = qt_info["version"]

    if not (notices / "sources.json").is_file():
        p.error("Run collect_package_notices.py --platform macos before packaging")
    manifest = json.loads((notices / "sources.json").read_text(encoding="utf8"))
    if any(x["version"] != qt_version for x in manifest if x["name"].startswith("qt")):
        p.error("Qt notices and SDK versions differ")

    cache = (build / "CMakeCache.txt").read_text(encoding="utf8")
    qt_dir_match = re.search(r"^Qt6_DIR:PATH=(.+)$", cache, re.M)
    if not qt_dir_match or Path(qt_dir_match[1].strip()).resolve() != (qt_info["libs"] / "cmake/Qt6").resolve():
        p.error("Build and package must use the same Qt SDK")

    shellstead_bin = locate_executable(build, a.configuration, "shellstead")
    muxd_bin = locate_executable(build, a.configuration, "shellstead-muxd")
    ctl_bin = locate_executable(build, a.configuration, "shellsteadctl")
    headless_bin = locate_executable(build, a.configuration, "shellstead-headless")

    version = run(shellstead_bin, "--version")
    cmake_rev_match = re.search(r"^SHELLSTEAD_PACKAGE_REVISION:STRING=(.*)$", cache, re.M)
    cmake_rev = cmake_rev_match[1].strip() if cmake_rev_match else ""
    revision = a.revision if a.revision is not None else (cmake_rev or "1")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) or not re.fullmatch(r"[0-9]+", revision):
        p.error("Invalid package version/revision")
    if cmake_rev and revision != cmake_rev:
        p.error(f"--revision {revision} disagrees with build SHELLSTEAD_PACKAGE_REVISION={cmake_rev}")

    full_version = f"{version}-{revision}"
    stage_name = f"shellstead-{full_version}-macos-{arch}"
    output_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="shellstead-mac-") as temp_dir:
        work = Path(temp_dir)
        app_bundle = work / "Shellstead.app"
        contents = app_bundle / "Contents"
        macos_dir = contents / "MacOS"
        resources = contents / "Resources"
        macos_dir.mkdir(parents=True)
        resources.mkdir(parents=True)

        info_plist = {
            "CFBundleDevelopmentRegion": "en",
            "CFBundleDisplayName": "Shellstead",
            "CFBundleExecutable": "shellstead",
            "CFBundleIdentifier": "io.github.vladush.Shellstead",
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": "Shellstead",
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": version,
            "CFBundleVersion": f"{version}.{revision}",
            "LSMinimumSystemVersion": "13.0",
            "NSHighResolutionCapable": True,
        }
        (contents / "Info.plist").write_bytes(plistlib.dumps(info_plist))

        for src in (shellstead_bin, muxd_bin, ctl_bin, headless_bin):
            copy_file(src, macos_dir / src.name, executable=True)

        share = resources / "share/shellstead"
        copy_tree_filtered(REPO / "hooks", share / "hooks")
        copy_tree_filtered(REPO / "skills", share / "skills")
        copy_file(REPO / "scripts/install_hooks.py", share / "scripts/install_hooks.py")

        licenses_dir = resources / "licenses"
        copy_file(REPO / "LICENSE", licenses_dir / "LICENSE")
        copy_tree_filtered(notices, licenses_dir / "notices")

        qml_scan = work / "qml-scan"
        qml_scan.mkdir()
        copy_file(REPO / "src/gui/qml/Main.qml", qml_scan / "Main.qml")
        copy_file(REPO / "src/gui/qml/SessionView.qml", qml_scan / "SessionView.qml")

        deploy_env = os.environ.copy()
        deploy_env["PATH"] = str(qt_info["prefix"] / "bin") + os.pathsep + deploy_env.get("PATH", "")
        run(
            qt_info["macdeployqt"],
            app_bundle,
            f"-qmldir={qml_scan}",
            "-always-overwrite",
            "-no-strip",
            env=deploy_env,
        )

        if not (contents / "Frameworks/QtCore.framework").is_dir():
            raise RuntimeError("macdeployqt did not deploy QtCore.framework into Shellstead.app")

        manifest_data = {
            "version": full_version,
            "architecture": arch,
            "qt": qt_version,
            "source_commit": run("git", "-C", REPO, "rev-parse", "HEAD"),
            "source_dirty": bool(run("git", "-C", REPO, "status", "--porcelain")),
            "binary_sha256": {
                str(p.relative_to(app_bundle)): hashlib.sha256(p.read_bytes()).hexdigest()
                for p in sorted(macos_dir.iterdir())
                if p.is_file()
            },
        }
        (licenses_dir / "build-manifest.json").write_text(json.dumps(manifest_data, indent=2) + "\n", encoding="utf8")

        run("codesign", "--force", "--deep", "--sign", "-", app_bundle)
        smoke_test_bundle(app_bundle, version, qt_info["prefix"])

        zip_path = output_dir / f"{stage_name}.zip"
        if zip_path.exists():
            zip_path.unlink()
        run("ditto", "-c", "-k", "--sequesterRsrc", "--keepParent", app_bundle, zip_path)
        print(f"macOS archive: {zip_path}")

        if not a.no_dmg:
            dmg_root = work / "dmg-root"
            dmg_root.mkdir()
            shutil.copytree(app_bundle, dmg_root / "Shellstead.app", symlinks=True)
            (dmg_root / "Applications").symlink_to("/Applications")
            dmg_path = output_dir / f"{stage_name}.dmg"
            if dmg_path.exists():
                dmg_path.unlink()
            run(
                "hdiutil",
                "create",
                "-volname",
                "Shellstead",
                "-srcfolder",
                dmg_root,
                "-ov",
                "-format",
                "UDZO",
                dmg_path,
            )
            print(f"macOS disk image: {dmg_path}")


if __name__ == "__main__":
    main()
