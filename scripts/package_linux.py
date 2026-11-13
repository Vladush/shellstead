#!/usr/bin/env python3
"""Build a relocatable, private-Qt amd64 .deb from an existing release build.

Needs dpkg-deb, readelf, patchelf, strip, desktop-file-validate, and the
matching complete Qt SDK (including qtwayland). Never installs onto the host.
"""
import argparse
import copy
import gzip
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

REPO = Path(__file__).resolve().parents[1]
ASSETS = REPO / "packaging/linux"
APP_ID = "local.shellstead.Shellstead"


def run(*args, **kwargs):
    return subprocess.run([str(x) for x in args], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kwargs).stdout.strip()


def copy_file(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    target.chmod(0o644)


def elf(path):
    with path.open("rb") as stream:
        return stream.read(4) == b"\x7fELF"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--qt", type=Path, required=True)
    p.add_argument("--notices", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--revision", default="1")
    p.add_argument("--patchelf", default="patchelf")
    a = p.parse_args()
    if platform.machine() != "x86_64":
        p.error("This package recipe currently targets amd64 only")
    build, qt, notices = a.build.resolve(), a.qt.resolve(), a.notices.resolve()
    for tool in ("dpkg-deb", "readelf", "strip", "desktop-file-validate", a.patchelf):
        if not shutil.which(tool):
            p.error(f"Missing packaging tool: {tool}")
    for name in ("libqxcb.so", "libqwayland-egl.so", "libqwayland-generic.so"):
        if not (qt / "plugins/platforms" / name).is_file():
            p.error(f"Matching Qt platform plugin is required: {name}")
    if not (notices / "sources.json").is_file():
        p.error("Run collect_package_notices.py before packaging")
    version = run(build / "shellstead", "--version")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) or not re.fullmatch(r"[0-9]+", a.revision):
        p.error("Invalid package version/revision")
    qt_version = run(qt / "bin/qmake", "-query", "QT_VERSION")
    manifest = json.loads((notices / "sources.json").read_text())
    if any(x["version"] != qt_version for x in manifest if x["name"].startswith("qt")):
        p.error("Qt notices and SDK versions differ")
    cache = (build / "CMakeCache.txt").read_text()
    qt_dir = re.search(r"^Qt6_DIR:PATH=(.+)$", cache, re.M)
    if not qt_dir or Path(qt_dir[1]).resolve() != (qt / "lib/cmake/Qt6").resolve():
        p.error("Build and package must use the same Qt SDK")
    output = a.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="shellstead-deb-") as temporary:
        work = Path(temporary)
        root = work / "root"
        runtime = root / "usr/lib/shellstead"
        for name in ("shellstead", "shellstead-muxd", "shellsteadctl"):
            target = runtime / "bin" / name
            copy_file(build / name, target)
            target.chmod(0o755)
        copy_file(ASSETS / "qt.conf", runtime / "bin/qt.conf")
        for public, program in (("shellstead", "shellstead"), ("shellsteadctl", "shellsteadctl")):
            target = root / "usr/bin" / public
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text((ASSETS / "launcher.sh.in").read_text().replace("@PROGRAM@", program))
            target.chmod(0o755)

        # Keep the built-in agent installer and its complete skill package relocatable.
        for directory in ("hooks", "skills"):
            for source in (REPO / directory).rglob("*"):
                if source.is_file() and "__pycache__" not in source.parts:
                    copy_file(source, runtime / "share/shellstead" / source.relative_to(REPO))
        copy_file(REPO / "scripts/install_hooks.py", runtime / "share/shellstead/scripts/install_hooks.py")

        # Include the actual QML import closure, preserving module-relative paths.
        modules = json.loads(run(qt / "libexec/qmlimportscanner", "-rootPath",
                                 REPO / "src/gui/qml", "-importPath", qt / "qml"))
        roots = {Path(x["path"]).resolve() for x in modules if x.get("path")}
        for source in sorted(roots):
            source.relative_to(qt / "qml")  # Reject modules outside this SDK.
            for directory, dirs, files in os.walk(source):
                folder = Path(directory)
                dirs[:] = [d for d in dirs if not (folder / d / "qmldir").exists()]
                for name in files:
                    if name.endswith((".qmltypes", ".a", ".prl", ".debug")):
                        continue
                    copy_file(folder / name, runtime / "qml" / (folder / name).relative_to(qt / "qml"))
        for group in ("platforms", "xcbglintegrations", "platforminputcontexts", "iconengines",
                      "imageformats", "wayland-decoration-client", "wayland-graphics-integration-client",
                      "wayland-shell-integration"):
            for source in (qt / "plugins" / group).glob("*.so"):
                if group == "platforms" and source.name not in ("libqxcb.so", "libqwayland-egl.so", "libqwayland-generic.so"):
                    continue
                copy_file(source, runtime / "plugins" / group / source.name)

        # WebEngine requires a helper process, data packs and locales beside its libraries.
        if "SHELLSTEAD_WEBENGINE:BOOL=ON" in (build / "CMakeCache.txt").read_text():
            copy_file(qt / "libexec/QtWebEngineProcess", runtime / "libexec/QtWebEngineProcess")
            (runtime / "libexec/QtWebEngineProcess").chmod(0o755)
            for directory in ("resources", "translations/qtwebengine_locales"):
                for source in (qt / directory).rglob("*"):
                    if source.is_file(): copy_file(source, runtime / directory / source.relative_to(qt / directory))

        # Copy only libraries supplied by this exact SDK. Everything else remains
        # a distribution-managed dependency (including libc and graphics drivers).
        pending = [x for x in runtime.rglob("*") if x.is_file() and elf(x)]
        libs = runtime / "lib"
        libs.mkdir()
        seen = set()
        external = set()
        while pending:
            binary = pending.pop()
            for needed in run(a.patchelf, "--print-needed", binary).splitlines():
                if needed in seen:
                    continue
                candidate = qt / "lib" / needed
                if candidate.is_file():
                    if not needed.startswith(("libQt6", "libicu")):
                        raise RuntimeError(f"Review unexpected bundled library: {needed}")
                    seen.add(needed)
                    target = libs / needed
                    copy_file(candidate.resolve(), target)
                    pending.append(target)
                else:
                    external.add(needed)
        binaries = [x for x in runtime.rglob("*") if x.is_file() and elf(x)]
        for binary in binaries:
            relative = os.path.relpath(libs, binary.parent)
            origin = "$ORIGIN" if relative == "." else "$ORIGIN/" + relative
            run(a.patchelf, "--set-rpath", origin, binary)
            run("strip", "--strip-unneeded", binary)
            dependencies = run("ldd", binary, env=os.environ | {"LD_LIBRARY_PATH": ""})
            if "not found" in dependencies:
                raise RuntimeError(f"Missing dependency for {binary}:\n{dependencies}")

        desktop = root / "usr/share/applications" / f"{APP_ID}.desktop"
        copy_file(ASSETS / desktop.name, desktop)
        run("desktop-file-validate", desktop)
        copy_file(ASSETS / f"{APP_ID}.svg", root / "usr/share/icons/hicolor/scalable/apps" / f"{APP_ID}.svg")
        meta = root / "usr/share/metainfo" / f"{APP_ID}.metainfo.xml"
        copy_file(ASSETS / meta.name, meta)
        component = ET.parse(meta).getroot()
        if component.find("releases/release").get("version") != version:
            raise RuntimeError("Update AppStream release metadata to match the binary")
        # Local catalog maps this application to the apt/dpkg package for Discover.
        catalog = ET.Element("components", version="1.0", origin="shellstead-local")
        entry = copy.deepcopy(component)
        ET.SubElement(entry, "pkgname").text = "shellstead"
        ET.SubElement(entry, "icon", type="stock").text = APP_ID
        catalog.append(entry)
        catalog_file = root / "usr/share/swcatalog/xml/shellstead.xml.gz"
        catalog_file.parent.mkdir(parents=True)
        catalog_file.write_bytes(gzip.compress(ET.tostring(catalog, encoding="utf-8", xml_declaration=True), mtime=0))

        doc = root / "usr/share/doc/shellstead"
        shutil.copytree(notices, doc / "third-party")
        copy_file(ASSETS / "copyright", doc / "copyright")
        copy_file(REPO / "docs/installation-linux.md", doc / "README.md")
        # Ship optional hook tools, but never edit agent configuration on install.
        share = root / "usr/share/shellstead"
        shutil.copytree(REPO / "hooks", share / "hooks", ignore=shutil.ignore_patterns("__pycache__"))
        copy_file(REPO / "scripts/install_hooks.py", share / "scripts/install_hooks.py")

        # Some build containers have no dpkg package database. Use an explicit
        # reviewed SONAME mapping, reject unknown imports, and inspect required
        # GLIBC/GLIBCXX symbols instead of silently ignoring unresolved packages.
        mapping = json.loads((ASSETS / "system-libraries.json").read_text())
        if external - mapping.keys():
            raise RuntimeError(f"Unmapped system libraries: {sorted(external - mapping.keys())}")
        symbols = "\n".join(run("readelf", "--version-info", binary) for binary in binaries)
        glibc = max(tuple(map(int, x.split("."))) for x in re.findall(r"GLIBC_([0-9.]+)", symbols))
        glibcxx = max(tuple(map(int, x.split("."))) for x in re.findall(r"GLIBCXX_([0-9.]+)", symbols))
        if glibcxx > (3, 4, 33):
            raise RuntimeError("Review libstdc++ minimum version for this newer compiler")
        mapping["libc.so.6"] = "libc6 (>= " + ".".join(map(str, glibc)) + ")"
        packages = {mapping[name] for name in external} - {"libc6"}
        deps = ", ".join(sorted(packages))
        for binary in binaries:
            if "/workspace/" in run(a.patchelf, "--print-rpath", binary):
                raise RuntimeError("Build path leaked into runtime search path")
        record = {"version": version + "-" + a.revision, "architecture": "amd64", "qt": qt_version,
                  "source_commit": run("git", "-C", REPO, "rev-parse", "HEAD"),
                  "source_dirty": bool(run("git", "-C", REPO, "status", "--porcelain")),
                  "depends": deps, "external_sonames": sorted(external),
                  "required_glibc": list(glibc), "required_glibcxx": list(glibcxx),
                  "private_libraries": sorted(seen),
                  "binary_sha256": {str(x.relative_to(runtime)): hashlib.sha256(x.read_bytes()).hexdigest()
                                    for x in binaries}}
        (doc / "build-manifest.json").write_text(json.dumps(record, indent=2) + "\n")
        control = root / "DEBIAN"
        control.mkdir()
        size = sum(x.stat().st_size for x in root.rglob("*") if x.is_file()) // 1024
        (control / "control").write_text(
            f"Package: shellstead\nVersion: {version}-{a.revision}\nArchitecture: amd64\n"
            "Section: utils\nPriority: optional\nMaintainer: shellstead local build <noreply@localhost>\n"
            f"Installed-Size: {size}\nDepends: {deps}\nRecommends: fonts-dejavu-mono\n"
            "Description: Native terminal with workspaces and persistent sessions\n"
            " Local development build with a Qt Quick GPU interface, split panes,\n"
            " scratch terminals and a detached shell daemon. Includes a private\n"
            " Qt runtime, desktop launcher, icons and AppStream metadata.\n")
        for name in ("postinst", "postrm"):
            copy_file(ASSETS / "update-caches.sh", control / name)
            (control / name).chmod(0o755)
        (control / "md5sums").write_text("".join(
            hashlib.md5(x.read_bytes()).hexdigest() + "  " + str(x.relative_to(root)) + "\n"
            for x in sorted(root.rglob("*")) if x.is_file() and not x.is_symlink() and control not in x.parents))
        print(run("dpkg-deb", "--root-owner-group", "-Zxz", "--build", root, output))
        print(f"Package: {output}\nDepends: {deps}")


if __name__ == "__main__":
    main()
