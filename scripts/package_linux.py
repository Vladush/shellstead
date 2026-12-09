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
APP_ID = "io.github.vladush.Shellstead"


def run(*args, **kwargs):
    return subprocess.run([str(x) for x in args], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kwargs).stdout.strip()


def copy_file(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    target.chmod(0o644)


def copy_tree_normalized(source, target, ignore_names=()):
    target.mkdir(parents=True, exist_ok=True)
    target.chmod(0o755)
    for item in sorted(source.iterdir()):
        if item.name in ignore_names or item.is_symlink():
            continue
        dest = target / item.name
        if item.is_dir():
            copy_tree_normalized(item, dest, ignore_names)
        elif item.is_file():
            copy_file(item, dest)
            if item.stat().st_mode & 0o111:
                dest.chmod(0o755)


def elf(path):
    with path.open("rb") as stream:
        return stream.read(4) == b"\x7fELF"


def resolve_qt_paths(qt_arg):
    candidates = []
    if str(qt_arg) == "system":
        for name in ("qmake6", "qmake"):
            found = shutil.which(name)
            if found:
                candidates.append(Path(found))
        candidates.append(Path("/usr/lib/qt6/bin/qmake"))
    else:
        qt = Path(qt_arg).resolve()
        if qt == Path("/usr"):
            for name in ("qmake6",):
                found = shutil.which(name)
                if found:
                    candidates.append(Path(found))
            candidates.append(Path("/usr/lib/qt6/bin/qmake"))
        candidates.extend([
            qt / "bin/qmake6",
            qt / "lib/qt6/bin/qmake6",
            qt / "lib/qt6/bin/qmake",
            qt / "bin/qmake",
        ])
    qmake = None
    props = {}
    for candidate in candidates:
        if not candidate.is_file():
            continue
        parsed = {}
        for line in run(candidate, "-query").splitlines():
            if ":" in line:
                key, value = line.split(":", 1)
                parsed[key.strip()] = value.strip()
        if parsed.get("QT_VERSION", "").startswith("6."):
            qmake = candidate
            props = parsed
            break
    if not qmake:
        raise RuntimeError(f"Could not locate Qt 6 qmake for --qt {qt_arg}")
    return {
        "version": props["QT_VERSION"],
        "libs": Path(props["QT_INSTALL_LIBS"]).resolve(),
        "plugins": Path(props["QT_INSTALL_PLUGINS"]).resolve(),
        "qml": Path(props["QT_INSTALL_QML"]).resolve(),
        "libexecs": Path(props["QT_INSTALL_LIBEXECS"]).resolve(),
        "data": Path(props["QT_INSTALL_DATA"]).resolve(),
        "translations": Path(props["QT_INSTALL_TRANSLATIONS"]).resolve(),
    }


def normalize_stage_permissions(stage_root: Path) -> None:
    def apply_mode(entry: Path) -> None:
        if entry.is_symlink():
            return
        if entry.is_dir():
            entry.chmod(0o755)
        elif entry.is_file():
            entry.chmod(0o755 if (entry.stat().st_mode & 0o111) else 0o644)

    apply_mode(stage_root)
    for entry in stage_root.rglob("*"):
        apply_mode(entry)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--qt", required=True, help="Qt SDK prefix, /usr, or 'system'")
    p.add_argument("--notices", type=Path, required=True)
    out_group = p.add_mutually_exclusive_group(required=True)
    out_group.add_argument("--output", type=Path, help="Output .deb file path")
    out_group.add_argument("--output-dir", type=Path, help="Directory for shellstead_<version>_amd64.deb")
    p.add_argument("--revision", default=None)
    p.add_argument("--patchelf", default="patchelf")
    p.add_argument("--webengine-output", type=Path, default=None,
                   help="Optional path for shellstead-webengine_<ver>_amd64.deb")
    p.add_argument("--no-webengine", action="store_true",
                   help="Skip building the optional shellstead-webengine add-on package")
    a = p.parse_args()
    if platform.machine() != "x86_64":
        p.error("This package recipe currently targets amd64 only")
    build, notices = a.build.resolve(), a.notices.resolve()
    qt_info = resolve_qt_paths(a.qt)
    qt_version = qt_info["version"]
    qt_libs = qt_info["libs"]
    qt_plugins = qt_info["plugins"]
    qt_qml = qt_info["qml"]
    qt_libexecs = qt_info["libexecs"]
    qt_data = qt_info["data"]
    qt_translations = qt_info["translations"]
    for tool in ("dpkg-deb", "readelf", "strip", "desktop-file-validate", a.patchelf):
        if not shutil.which(tool):
            p.error(f"Missing packaging tool: {tool}")
    if not (qt_plugins / "platforms/libqxcb.so").is_file():
        p.error("Matching Qt platform plugin is required: libqxcb.so")
    has_unified_wayland = (qt_plugins / "platforms/libqwayland.so").is_file()
    has_split_wayland = (qt_plugins / "platforms/libqwayland-egl.so").is_file() and (
        qt_plugins / "platforms/libqwayland-generic.so"
    ).is_file()
    if not (has_unified_wayland or has_split_wayland):
        p.error("Matching Qt Wayland platform plugin is required")
    if not (notices / "sources.json").is_file():
        p.error("Run collect_package_notices.py before packaging")
    version = run(build / "shellstead", "--version")
    cache = (build / "CMakeCache.txt").read_text()
    cmake_rev_match = re.search(r"^SHELLSTEAD_PACKAGE_REVISION:STRING=(.*)$", cache, re.M)
    cmake_rev = cmake_rev_match[1].strip() if cmake_rev_match else ""
    revision = a.revision if a.revision is not None else (cmake_rev or "1")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) or not re.fullmatch(r"[0-9]+", revision):
        p.error("Invalid package version/revision")
    if cmake_rev and revision != cmake_rev:
        p.error(f"--revision {revision} disagrees with build SHELLSTEAD_PACKAGE_REVISION={cmake_rev}")
    a.revision = revision
    manifest = json.loads((notices / "sources.json").read_text())
    if any(x["version"] != qt_version for x in manifest if x["name"].startswith("qt")):
        p.error("Qt notices and SDK versions differ")
    qt_dir = re.search(r"^Qt6_DIR:PATH=(.+)$", cache, re.M)
    if not qt_dir or Path(qt_dir[1]).resolve() != (qt_libs / "cmake/Qt6").resolve():
        p.error("Build and package must use the same Qt SDK")
    if a.output_dir is not None:
        output = a.output_dir.resolve() / f"shellstead_{version}-{a.revision}_amd64.deb"
    else:
        output = a.output.resolve()
        name_ver = re.search(r"_([0-9]+\.[0-9]+\.[0-9]+)-([0-9]+)_amd64\.deb$", output.name)
        if name_ver and (name_ver[1] != version or name_ver[2] != revision):
            p.error(
                f"Output filename {output.name} expects {name_ver[1]}-{name_ver[2]}, "
                f"but build metadata is {version}-{revision}")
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

        # Base package includes only core QML imports; optional WebEngine lives in shellstead-webengine.
        qml_files = [REPO / "src/gui/qml/Main.qml", REPO / "src/gui/qml/SessionView.qml"]
        modules = json.loads(run(qt_libexecs / "qmlimportscanner", "-qmlFiles", *qml_files, "-importPath", qt_qml))
        roots = {Path(x["path"]).resolve() for x in modules if x.get("path")}
        for source in sorted(roots):
            source.relative_to(qt_qml)  # Reject modules outside this SDK.
            for directory, dirs, files in os.walk(source):
                folder = Path(directory)
                dirs[:] = [d for d in dirs if not (folder / d / "qmldir").exists()]
                for name in files:
                    if name.endswith((".qmltypes", ".a", ".prl", ".debug")):
                        continue
                    copy_file(folder / name, runtime / "qml" / (folder / name).relative_to(qt_qml))
        allowed_platforms = {"libqxcb.so", "libqwayland.so", "libqwayland-egl.so", "libqwayland-generic.so"}
        allowed_imageformats = {"libqgif.so", "libqico.so", "libqjpeg.so", "libqsvg.so"}
        for group in ("platforms", "xcbglintegrations", "platforminputcontexts", "iconengines",
                      "imageformats", "wayland-decoration-client", "wayland-graphics-integration-client",
                      "wayland-shell-integration"):
            group_dir = qt_plugins / group
            if not group_dir.is_dir():
                continue
            for source in group_dir.glob("*.so"):
                if group == "platforms" and source.name not in allowed_platforms:
                    continue
                if group == "imageformats" and source.name not in allowed_imageformats:
                    continue
                if group == "platforminputcontexts" and source.name == "libqtvirtualkeyboardplugin.so":
                    continue
                if group == "wayland-decoration-client" and source.name != "libbradient.so":
                    continue
                if group == "wayland-shell-integration" and source.name == "liblayer-shell.so":
                    continue
                copy_file(source, runtime / "plugins" / group / source.name)

        # Copy only libraries supplied by this exact SDK. Everything else remains
        # a distribution-managed dependency (including libc and graphics drivers).
        pending = [x for x in runtime.rglob("*") if x.is_file() and elf(x)]
        libs = runtime / "lib"
        libs.mkdir()
        seen = set()
        external = set()
        is_system_libdir = qt_libs in {Path("/usr/lib"), Path("/usr/lib/x86_64-linux-gnu"), Path("/lib"), Path("/lib/x86_64-linux-gnu")}
        while pending:
            binary = pending.pop()
            for needed in run(a.patchelf, "--print-needed", binary).splitlines():
                if needed in seen:
                    continue
                candidate = qt_libs / needed
                if needed.startswith(("libQt6", "libicu")) and candidate.is_file():
                    seen.add(needed)
                    target = libs / needed
                    copy_file(candidate.resolve(), target)
                    pending.append(target)
                elif not is_system_libdir and candidate.is_file():
                    raise RuntimeError(f"Review unexpected bundled library: {needed}")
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
        catalog = ET.Element("components", version="1.0", origin="shellstead")
        entry = copy.deepcopy(component)
        ET.SubElement(entry, "pkgname").text = "shellstead"
        ET.SubElement(entry, "icon", type="stock").text = APP_ID
        catalog.append(entry)
        catalog_file = root / "usr/share/swcatalog/xml/shellstead.xml.gz"
        catalog_file.parent.mkdir(parents=True)
        catalog_file.write_bytes(gzip.compress(ET.tostring(catalog, encoding="utf-8", xml_declaration=True), mtime=0))

        doc = root / "usr/share/doc/shellstead"
        copy_tree_normalized(notices, doc / "third-party")
        if is_system_libdir:
            copy_file(REPO / "LICENSE", doc / "LICENSE")
            (doc / "copyright").write_text(
                f"Shellstead (https://github.com/Vladush/shellstead)\n"
                f"Copyright (c) 2026 Vladimir Orlinski\n"
                f"License: MIT\n\n"
                f"Includes a private Qt {qt_version} base runtime; optional shellstead-webengine links system Qt WebEngine.\n"
                f"Notices for bundled third-party dependencies reside in third-party/.\n"
            )
            (doc / "copyright").chmod(0o644)
        else:
            copy_file(ASSETS / "copyright", doc / "copyright")
        copy_file(REPO / "docs/installation-linux.md", doc / "README.md")
        # Ship optional hook tools, but never edit agent configuration on install.
        share = root / "usr/share/shellstead"
        copy_tree_normalized(REPO / "hooks", share / "hooks", ignore_names=("__pycache__",))
        copy_tree_normalized(REPO / "skills", share / "skills", ignore_names=("__pycache__",))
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
            rpath = run(a.patchelf, "--print-rpath", binary)
            if not rpath or any(entry != "$ORIGIN" and not entry.startswith("$ORIGIN/") for entry in rpath.split(":")):
                raise RuntimeError(f"Non-relocatable runtime search path in {binary}: {rpath}")
        plugin_so = build / "webengine/shellstead-webengine.so"
        overlay_qml = build / "webengine/WebOverlay.qml"
        build_webengine_pkg = (
            not a.no_webengine and is_system_libdir and plugin_so.is_file() and overlay_qml.is_file()
        )
        if a.webengine_output and not build_webengine_pkg:
            raise RuntimeError(
                "Cannot build shellstead-webengine package without distro Qt libraries and built webengine plugin")
        webengine_output = (
            a.webengine_output.resolve()
            if a.webengine_output
            else output.parent / f"shellstead-webengine_{version}-{a.revision}_amd64.deb"
        )
        record = {"version": version + "-" + a.revision, "architecture": "amd64", "qt": qt_version,
                  "source_commit": run("git", "-C", REPO, "rev-parse", "HEAD"),
                  "source_dirty": bool(run("git", "-C", REPO, "status", "--porcelain")),
                  "depends": deps, "external_sonames": sorted(external),
                  "required_glibc": list(glibc), "required_glibcxx": list(glibcxx),
                  "private_libraries": sorted(seen),
                  "webengine_plugin_package": webengine_output.name if build_webengine_pkg else None,
                  "binary_sha256": {str(x.relative_to(runtime)): hashlib.sha256(x.read_bytes()).hexdigest()
                                    for x in binaries}}
        (doc / "build-manifest.json").write_text(json.dumps(record, indent=2) + "\n")
        control = root / "DEBIAN"
        control.mkdir()
        size = sum(x.stat().st_size for x in root.rglob("*") if x.is_file()) // 1024
        suggests = f"Suggests: shellstead-webengine (= {version}-{a.revision})\n" if build_webengine_pkg else ""
        runtime_note = (
            " Includes a private Qt base runtime; optional shellstead-webengine uses system Qt WebEngine."
            if is_system_libdir else " Includes a private Qt runtime."
        )
        (control / "control").write_text(
            f"Package: shellstead\nVersion: {version}-{a.revision}\nArchitecture: amd64\n"
            "Section: utils\nPriority: optional\n"
            "Maintainer: Vladimir Orlinski <contact.github.submerge594@slmails.com>\n"
            "Homepage: https://github.com/Vladush/shellstead\n"
            f"Installed-Size: {size}\nDepends: {deps}\nRecommends: fonts-dejavu-mono\n{suggests}"
            "Description: Native terminal with workspaces and persistent sessions\n"
            " Terminal emulator with a Qt Quick GPU interface, split panes,\n"
            " scratch terminals and a detached shell daemon. Includes desktop\n"
            f" launcher, icons and AppStream metadata.{runtime_note}\n")
        for name in ("postinst", "postrm"):
            copy_file(ASSETS / "update-caches.sh", control / name)
            (control / name).chmod(0o755)
        (control / "md5sums").write_text("".join(
            hashlib.md5(x.read_bytes()).hexdigest() + "  " + str(x.relative_to(root)) + "\n"
            for x in sorted(root.rglob("*")) if x.is_file() and not x.is_symlink() and control not in x.parents))
        normalize_stage_permissions(root)
        print(run("dpkg-deb", "--root-owner-group", "-Zxz", "--build", root, output))
        print(f"Package: {output}\nDepends: {deps}")

        if build_webengine_pkg:
            def cbor_text(value: str) -> bytes:
                raw = value.encode("utf-8")
                if len(raw) < 24:
                    return bytes([0x60 + len(raw)]) + raw
                if len(raw) < 256:
                    return bytes([0x78, len(raw)]) + raw
                raise ValueError(f"CBOR text too long: {len(raw)}")

            plugin_bytes = plugin_so.read_bytes()
            plugin_marker = b"\xbf\x02" + cbor_text("io.github.vladush.WebEnginePluginInterface/1.0")
            meta_pos = plugin_bytes.find(plugin_marker)
            if meta_pos < 0:
                raise RuntimeError(f"Missing Qt plugin metadata header in {plugin_so}")
            meta_slice = plugin_bytes[meta_pos:meta_pos + 512]
            expected_full_version = f"{version}-{a.revision}"
            expected_shellstead = cbor_text("shellsteadVersion") + cbor_text(expected_full_version)
            expected_qt = cbor_text("qtVersion") + cbor_text(qt_version)
            if expected_shellstead not in meta_slice or expected_qt not in meta_slice:
                raise RuntimeError(
                    f"Stale webengine plugin metadata in {plugin_so}: expected shellsteadVersion={expected_full_version}, qtVersion={qt_version}"
                )

            wroot = work / "webengine-root"
            wruntime = wroot / "usr/lib/shellstead/webengine"
            target_so = wruntime / "shellstead-webengine.so"
            copy_file(plugin_so, target_so)
            run(a.patchelf, "--set-rpath", "$ORIGIN/../lib", target_so)
            run("strip", "--strip-unneeded", target_so)
            copy_file(overlay_qml, wruntime / "WebOverlay.qml")

            wexternal = set()
            for needed in re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", run("readelf", "-d", target_so)):
                if needed in seen or (libs / needed).exists():
                    continue
                wexternal.add(needed)
            unmapped = {x for x in wexternal if not x.startswith("libQt6WebEngine")} - mapping.keys()
            if unmapped:
                raise RuntimeError(f"Unmapped system libraries in webengine plugin: {sorted(unmapped)}")

            qt_parts = qt_version.split(".")
            next_qt_minor = f"{qt_parts[0]}.{int(qt_parts[1]) + 1}~"
            wdeps_list = [
                f"shellstead (= {version}-{a.revision})",
                f"libqt6webenginequick6 (>= {qt_version}~)",
                f"libqt6webenginequick6 (<< {next_qt_minor})",
                f"libqt6webenginecore6-bin (>= {qt_version}~)",
                "libqt6webengine6-data",
                f"qml6-module-qtwebengine (>= {qt_version}~)",
                f"qml6-module-qtwebengine-controlsdelegates (>= {qt_version}~)",
                "qml6-module-qtwebchannel",
            ]
            wsym = run("readelf", "--version-info", target_so)
            wglibc = re.findall(r"GLIBC_([0-9.]+)", wsym)
            wmap = dict(mapping)
            if wglibc:
                max_wglibc = max(tuple(map(int, x.split("."))) for x in wglibc)
                wmap["libc.so.6"] = "libc6 (>= " + ".".join(map(str, max_wglibc)) + ")"
            for name in wexternal:
                if name in wmap and wmap[name] != "libc6":
                    wdeps_list.append(wmap[name])
            wdeps = ", ".join(sorted(set(wdeps_list)))

            wdoc = wroot / "usr/share/doc/shellstead-webengine"
            copy_file(ASSETS / "copyright-webengine", wdoc / "copyright")
            wrecord = {
                "version": f"{version}-{a.revision}",
                "architecture": "amd64",
                "qt": qt_version,
                "depends": wdeps,
                "plugin_sha256": hashlib.sha256(target_so.read_bytes()).hexdigest(),
                "qml_sha256": hashlib.sha256((wruntime / "WebOverlay.qml").read_bytes()).hexdigest(),
            }
            (wdoc / "build-manifest.json").write_text(json.dumps(wrecord, indent=2) + "\n")

            wcontrol = wroot / "DEBIAN"
            wcontrol.mkdir()
            wsize = max(1, sum(x.stat().st_size for x in wroot.rglob("*") if x.is_file()) // 1024)
            (wcontrol / "control").write_text(
                f"Package: shellstead-webengine\nVersion: {version}-{a.revision}\nArchitecture: amd64\n"
                "Section: utils\nPriority: optional\n"
                "Maintainer: Vladimir Orlinski <contact.github.submerge594@slmails.com>\n"
                "Homepage: https://github.com/Vladush/shellstead\n"
                f"Installed-Size: {wsize}\nDepends: {wdeps}\n"
                "Description: Optional HTML and URL overlay plugin for Shellstead\n"
                " Startup plugin and QML overlay view adding Qt WebEngine HTML and\n"
                " HTTP/HTTPS URL overlays to Shellstead using the distribution's Qt\n"
                " WebEngine runtime.\n")
            (wcontrol / "md5sums").write_text("".join(
                hashlib.md5(x.read_bytes()).hexdigest() + "  " + str(x.relative_to(wroot)) + "\n"
                for x in sorted(wroot.rglob("*")) if x.is_file() and not x.is_symlink() and wcontrol not in x.parents))
            normalize_stage_permissions(wroot)
            webengine_output.parent.mkdir(parents=True, exist_ok=True)
            print(run("dpkg-deb", "--root-owner-group", "-Zxz", "--build", wroot, webengine_output))
            print(f"WebEngine package: {webengine_output}\nDepends: {wdeps}")


if __name__ == "__main__":
    main()
