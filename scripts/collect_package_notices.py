#!/usr/bin/env python3
"""Collect unmodified dependency notices from the exact source versions used.

Qt source archives are downloaded from Qt's official GitHub mirror. This is a
packaging prerequisite, not an installation-time network operation.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import posixpath
import shutil
import struct
import tarfile
import urllib.error
import urllib.request
import zlib

try:
    # Chromium packs some resources with Brotli. The module is optional: without
    # it those resources are counted and skipped, and the summary says so. The
    # workflows do not ask for it by name; there it comes with aqtinstall, which
    # needs py7zr, which needs brotli on CPython.
    import brotli
except ImportError:
    brotli = None

# Header of a Brotli resource in a .pak file: these two bytes, then the
# unpacked size in six bytes, then the Brotli stream.
PAK_BROTLI_MAGIC = b"\x1e\x9b"
PAK_BROTLI_HEADER_SIZE = 8


def looks_like_chromium_credits(page: bytes) -> bool:
    if len(page) < 10 * 1024:
        return False
    # The page may start with a byte order mark or a generator comment, so
    # the tag is searched and not expected at the first byte.
    head = page[:4096].lower()
    if b"<!doctype html" not in head and b"<html" not in head:
        return False
    lower = page.lower()
    return b"credits" in lower and b"chromium" in lower


def extract_chromium_credits_from_pak(pak_path: Path) -> tuple[bytes | None, dict]:
    """Extract the embedded Chromium credits HTML page from a DataPack v4/v5 .pak.

    Returns the page (or None) and a summary of what the file held, for the
    error message of the caller.
    """
    summary = {"pak_version": None, "resources": 0, "brotli_resources": 0,
               "brotli_unreadable": 0, "brotli_module": brotli is not None}
    data = pak_path.read_bytes()
    if len(data) < 9:
        return None, summary
    version = struct.unpack_from("<I", data, 0)[0]
    summary["pak_version"] = version
    if version == 5:
        if len(data) < 12:
            return None, summary
        resource_count, alias_count = struct.unpack_from("<HH", data, 8)
        table_offset = 12
    elif version == 4:
        resource_count = struct.unpack_from("<I", data, 4)[0]
        alias_count = 0
        table_offset = 9
    else:
        return None, summary
    summary["resources"] = resource_count
    entry_size = 6  # uint16 resource_id + uint32 offset
    table_end = table_offset + (resource_count + 1) * entry_size + alias_count * 4
    if table_end > len(data):
        return None, summary
    entries = [
        struct.unpack_from("<HI", data, table_offset + i * entry_size)
        for i in range(resource_count + 1)
    ]
    best = None
    for i in range(resource_count):
        start = entries[i][1]
        end = entries[i + 1][1]
        if end <= start or end > len(data):
            continue
        raw = data[start:end]
        is_brotli = raw[:2] == PAK_BROTLI_MAGIC and len(raw) > PAK_BROTLI_HEADER_SIZE
        if is_brotli:
            summary["brotli_resources"] += 1
        if len(raw) < 1024:
            continue
        if raw[:2] == b"\x1f\x8b":
            try:
                raw = gzip.decompress(raw)
            except (OSError, EOFError, zlib.error):
                continue
        elif is_brotli:
            if brotli is None:
                continue
            try:
                raw = brotli.decompress(raw[PAK_BROTLI_HEADER_SIZE:])
            except brotli.error:
                summary["brotli_unreadable"] += 1
                continue
        # The credits page is the largest page that matches; a short page
        # that only links to it must not win.
        if looks_like_chromium_credits(raw) and (best is None or len(raw) > len(best)):
            best = raw
    return best, summary


def install_generated_credits(credits_dir: Path, qt_version: str, target_dir: Path) -> dict | None:
    """Copy the credits page that scripts/generate_chromium_credits.py wrote for
    this Qt version. Returns its manifest entry, or None when there is no page
    for the version. A page that does not match its own record is an error.
    """
    stem = f"chromium-credits-qt-{qt_version}"
    page_path = credits_dir / f"{stem}.html.gz"
    info_path = credits_dir / f"{stem}.json"
    if not page_path.is_file() and not info_path.is_file():
        return None
    if not page_path.is_file() or not info_path.is_file():
        raise RuntimeError(f"{page_path.name} and {info_path.name} belong together, one is missing in {credits_dir}")
    try:
        info = json.loads(info_path.read_text(encoding="utf-8"))
        page = gzip.decompress(page_path.read_bytes())
    except (OSError, EOFError, ValueError, zlib.error) as error:
        raise RuntimeError(f"{page_path.name} or {info_path.name} in {credits_dir} cannot be read: {error}") from error
    digest = hashlib.sha256(page).hexdigest()
    if info.get("qt_version") != qt_version or info.get("page_sha256") != digest:
        raise RuntimeError(f"{page_path.name} does not match {info_path.name} (Qt version or SHA-256 of the page)")
    (target_dir / "chromium-credits.html").write_bytes(page)
    return {
        "file": "qtwebengine/chromium-credits.html",
        "generated_from": info.get("source"),
        "source_sha256": info.get("source_sha256"),
        "chromium_version": info.get("chromium_version"),
        "entries": info.get("entries"),
        "sha256": digest,
        "bytes": len(page),
    }


def license_name(name):
    upper = PurePosixPath(name).name.upper()
    return any(word in upper for word in ("LICENSE", "LICENCE", "COPYING", "COPYRIGHT", "NOTICE"))


def in_licenses_dir(name):
    # REUSE layout: the licence texts are LICENSES/<SPDX id>.txt, for example
    # LICENSES/LGPL-3.0-only.txt. Their file names say nothing by themselves.
    return "LICENSES" in PurePosixPath(name).parts[:-1]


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
    parser.add_argument("--with-webengine", action="store_true",
                        help="Collect qtwebengine, qtwebchannel and qtpositioning notices for bundled builds")
    parser.add_argument("--qt-sdk", type=Path,
                        help="Optional Qt SDK prefix for WebEngine SBOM files (and a credits page, if the SDK holds one)")
    parser.add_argument("--chromium-credits-dir", type=Path,
                        default=Path(__file__).resolve().parent.parent / "packaging" / "chromium-credits",
                        help="Folder with the pages written by scripts/generate_chromium_credits.py")
    for name in ("ghostty", "json", "cli11", "uucode", "output"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--zlib", type=Path, help="optional zlib source directory whose LICENSE notice is bundled statically")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    manifests = []

    def is_attribution_json(name):
        return name.endswith("qt_attributions.json") or name.endswith("qt_attribution.json")

    def qt_notices(module):
        url = f"https://codeload.github.com/qt/{module}/tar.gz/refs/tags/v{args.qt_version}"
        data = download(url)
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
            entries = {m.name: m for m in archive if m.isfile()}
            wanted = {name for name in entries
                      if license_name(name) or in_licenses_dir(name) or is_attribution_json(name)}
            # Some notices refer to copyright/license comments in a source file.
            for name in list(wanted):
                if not is_attribution_json(name):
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
                        # A path such as "../../LICENSES/MIT.txt" names a member
                        # only after it is normalised.
                        target = posixpath.normpath(str(PurePosixPath(name).parent / file))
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

    qt_modules = ["qtbase", "qtdeclarative", "qtwayland", "qtsvg"] if args.platform == "linux" else ["qtbase", "qtdeclarative", "qtsvg"]
    if args.with_webengine:
        qt_modules.extend(["qtwebengine", "qtwebchannel", "qtpositioning"])
    with ThreadPoolExecutor(max_workers=4) as pool:
        manifests.extend(pool.map(qt_notices, qt_modules))
    if args.with_webengine:
        webengine_out = out / "qtwebengine"
        webengine_out.mkdir(parents=True, exist_ok=True)
        sbom_files = []
        # The page that was generated for this Qt version comes first. The Qt
        # SDK is asked only when there is none.
        credits_info = install_generated_credits(args.chromium_credits_dir.resolve(), args.qt_version, webengine_out)
        credits_missing = "no --qt-sdk was given"
        qt_sdk = args.qt_sdk.resolve() if args.qt_sdk else None
        for sbom_dir in ((qt_sdk / "sbom", qt_sdk / "lib/qt6/sbom") if qt_sdk else ()):
            if not sbom_dir.is_dir():
                continue
            for sbom in sorted(sbom_dir.glob("*.spdx")):
                lower_name = sbom.name.lower()
                if any(tok in lower_name for tok in ("webengine", "webchannel", "positioning")):
                    dest = webengine_out / "sbom" / sbom.name
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(sbom, dest)
                    sbom_files.append(sbom.name)
        if qt_sdk and credits_info is None:
            credits_missing = f"no qtwebengine_resources.pak under {qt_sdk}"
        for res_dir in ((qt_sdk / "resources", qt_sdk / "share/qt6/resources") if qt_sdk and credits_info is None else ()):
            pak = res_dir / "qtwebengine_resources.pak"
            if not pak.is_file():
                continue
            credits_html, pak_summary = extract_chromium_credits_from_pak(pak)
            credits_missing = f"no credits page in {pak.name}: {json.dumps(pak_summary)}"
            if pak_summary["brotli_resources"] and not pak_summary["brotli_module"]:
                credits_missing += "; its Brotli resources were not read (Python module 'brotli' is not installed)"
            if credits_html is not None:
                credits_path = webengine_out / "chromium-credits.html"
                credits_path.write_bytes(credits_html)
                credits_info = {
                    "file": "qtwebengine/chromium-credits.html",
                    "source_pak": str(pak.name),
                    "sha256": hashlib.sha256(credits_html).hexdigest(),
                    "bytes": len(credits_html),
                }
            break
        attributions = {
            "name": "qtwebengine-runtime-attributions",
            "version": args.qt_version,
            "sbom_files": sbom_files,
            "chromium_credits": credits_info,
        }
        if credits_info is None:
            # The bundle would hold Chromium without the licence texts of the
            # third-party code in it. The page is in our own hands now, so this
            # stops the run.
            raise RuntimeError(
                f"No Chromium credits page for Qt {args.qt_version}: "
                f"{args.chromium_credits_dir} has none for this version, and the Qt SDK gave none "
                f"({credits_missing}). Run scripts/generate_chromium_credits.py --qt-version "
                f"{args.qt_version} (or the workflow 'Chromium credits') and commit the two files it writes.")
        print(f"Chromium credits: {credits_info['bytes']} bytes, "
              + (f"generated from {credits_info['generated_from']}" if "generated_from" in credits_info
                 else f"from {credits_info['source_pak']}"))
        manifests.append(attributions)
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
