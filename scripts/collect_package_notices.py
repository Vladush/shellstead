#!/usr/bin/env python3
"""Collect unmodified dependency notices from the exact source versions used.

Qt source archives are downloaded from Qt's official GitHub mirror. This is a
packaging prerequisite, not an installation-time network operation.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import shutil
import tarfile
import urllib.error
import urllib.request


def license_name(name):
    upper = PurePosixPath(name).name.upper()
    return any(word in upper for word in ("LICENSE", "LICENCE", "COPYING", "COPYRIGHT", "NOTICE"))


def download(url):
    with urllib.request.urlopen(url, timeout=120) as response:
        return response.read()


def fetch_icu_license(version):
    tags = [f"release-{version.replace('.', '-')}", f"release-{version}"]
    for tag in dict.fromkeys(tags):
        for rel in ("LICENSE", "icu4c/LICENSE"):
            url = f"https://raw.githubusercontent.com/unicode-org/icu/{tag}/{rel}"
            try:
                data = download(url)
            except urllib.error.URLError:
                continue
            # icu4c/LICENSE is a symlink stub ("../LICENSE") in modern ICU tags.
            if len(data.strip()) >= 100 and not data.strip().startswith(b"../"):
                return url, data
    raise RuntimeError(f"Could not download ICU {version} license from upstream tags")


def collect_source_notices(source_arg, target_dir):
    source = source_arg.resolve()
    count = 0
    if source.is_dir():
        for file in source.rglob("*"):
            if file.is_file() and ".git" not in file.parts and license_name(file.name):
                target = target_dir / file.relative_to(source)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(file, target)
                count += 1
        return count
    archive_path = source if source.is_file() else source.with_name(source.name + ".tar.gz")
    if archive_path.is_file():
        with tarfile.open(archive_path, mode="r:*") as archive:
            for member in archive.getmembers():
                if not member.isfile():
                    continue
                relative = PurePosixPath(member.name)
                if relative.is_absolute() or ".." in relative.parts or ".git" in relative.parts:
                    continue
                if not license_name(relative.name):
                    continue
                stripped = Path(*relative.parts[1:]) if len(relative.parts) > 1 else Path(relative.name)
                target = target_dir / stripped
                target.parent.mkdir(parents=True, exist_ok=True)
                extracted = archive.extractfile(member)
                if extracted is not None:
                    target.write_bytes(extracted.read())
                    count += 1
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platform", choices=("linux", "windows", "macos"), default="linux")
    parser.add_argument("--qt-version", default="6.8.3")
    parser.add_argument("--icu-version", default="73.2")
    for name in ("ghostty", "json", "cli11", "uucode", "output"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--zlib", type=Path, help="optional zlib source directory whose LICENSE notice is bundled statically")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    manifests = []

    def qt_notices(module):
        url = f"https://codeload.github.com/qt/{module}/tar.gz/refs/tags/v{args.qt_version}"
        data = download(url)
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
            entries = {m.name: m for m in archive if m.isfile()}
            wanted = {name for name in entries if license_name(name) or name.endswith("qt_attributions.json")}
            # Some notices refer to copyright/license comments in a source file.
            for name in list(wanted):
                if not name.endswith("qt_attributions.json"):
                    continue
                try:
                    info = json.load(archive.extractfile(entries[name]))
                except (ValueError, UnicodeError):
                    continue
                for item in info if isinstance(info, list) else [info]:
                    files = item.get("LicenseFiles", item.get("LicenseFile", []))
                    if isinstance(files, str):
                        files = files.split()
                    for file in files:
                        target = str(PurePosixPath(name).parent / file)
                        if target in entries:
                            wanted.add(target)
            for name in sorted(wanted):
                relative = PurePosixPath(name)
                if relative.is_absolute() or ".." in relative.parts:
                    raise ValueError("Unsafe archive member")
                stripped = Path(*relative.parts[1:]) if len(relative.parts) > 1 else Path(relative.name)
                target = out / module / stripped
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(archive.extractfile(entries[name]).read())
        return {"name": module, "version": args.qt_version, "source": url,
                "source_sha256": hashlib.sha256(data).hexdigest(), "notice_files": len(wanted)}

    qt_modules = ("qtbase", "qtdeclarative", "qtwayland", "qtsvg") if args.platform == "linux" else ("qtbase", "qtdeclarative", "qtsvg")
    with ThreadPoolExecutor(max_workers=4) as pool:
        manifests.extend(pool.map(qt_notices, qt_modules))
    for name in ("ghostty", "json", "cli11", "uucode"):
        count = collect_source_notices(getattr(args, name), out / name)
        if not count:
            raise RuntimeError(f"No notices found for {name}")
        manifests.append({"name": name, "notice_files": count})
    if args.zlib:
        zcount = collect_source_notices(args.zlib, out / "zlib")
        if zcount:
            manifests.append({"name": "zlib", "notice_files": zcount})
    if args.platform == "linux":
        url, data = fetch_icu_license(args.icu_version)
        (out / f"ICU-{args.icu_version}-LICENSE.txt").write_bytes(data)
        manifests.append({"name": "ICU", "version": args.icu_version, "license_source": url,
                          "license_sha256": hashlib.sha256(data).hexdigest()})
    (out / "sources.json").write_text(json.dumps(manifests, indent=2) + "\n")
    print(f"Collected dependency notices in {out}")


if __name__ == "__main__":
    main()
