#!/usr/bin/env python3
"""Generate the Chromium credits page for one Qt WebEngine version.

Qt WebEngine ships Chromium, and the Qt SDK holds no page with the licence
texts of the third-party code inside Chromium. This script writes that page
with Chromium's own tool, tools/licenses/licenses.py, from the official
qtwebengine source archive. The tool runs in its mode without a GN target: it
walks the third_party folders of the source tree, and this script hands it
every other folder that has a metadata file, apart from the ones the tool
prunes and its own test data. No build is needed. The page is
not cut down to what one platform links, and it is only as complete as the
metadata in the tree: an entry that is marked as shipped but has no licence
file or lacks a mandatory line is left out by the tool. This script adds such
an entry itself when a text for it is there: a licence file that the tool did
not use, or for the folders in HEADER_NOTICES the notice at the top of a
source file. The record that is written next to the page lists what was left
out and what was added.

The archive is large (566 MB for Qt 6.8.3), so this runs once for each pinned
Qt version and not in every packaging run. The result is committed under
packaging/chromium-credits/, and collect_package_notices.py copies it.

Only the files that the tool reads are unpacked: its own sources, the metadata
files (README.chromium and the like) and the licence files that they name. The
archive is read twice for that, because the names of the licence files are
known only after the metadata files are there.
"""
import argparse
import gzip
import hashlib
import html
import json
from pathlib import Path, PurePosixPath
import posixpath
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

REPO_ROOT = Path(__file__).resolve().parent.parent
CHROMIUM_IN_ARCHIVE = ("src", "3rdparty", "chromium")
TOOL_FILES = frozenset({
    "tools/licenses/licenses.py",
    "tools/licenses/spdx_writer.py",
    "build/action_helpers.py",
    "build/gn_helpers.py",
    "LICENSE",
    "chrome/VERSION",
})
TEMPLATE_DIR = "components/about_ui/resources/"
# Suffixes of README files that are plain documentation. Every other README.*
# may be a metadata file of the tool (README.chromium, README.v8, ...); the set
# of the tool itself is compared with this rule after the first pass.
README_DOC_SUFFIXES = frozenset({"md", "txt", "rst", "html", "markdown", "rtf"})
# Folders whose licence text stands only at the top of the source files. When
# the tool leaves such a folder out because it finds no licence file, the first
# comment block of the file named here is taken as the text.
HEADER_NOTICES = {
    "third_party/pdfium/third_party/agg23": "agg_basics.h",
    "third_party/pdfium/third_party/lcms": "include/lcms2.h",
    "third_party/pdfium/third_party/libopenjpeg": "openjpeg.h",
    "third_party/pdfium/third_party/libtiff": "tiffio.h",
}

# Runs inside the unpacked tree with the tool's own parser. AbsolutePath is the
# one place where the tool asks whether a licence file exists; here it answers
# from the list of names in the archive and records what was asked for.
LICENCE_FILE_PROBE = r"""
import json, os, pathlib, posixpath, sys
tool_dir, root, names_path, out_path = sys.argv[1:5]
header_notices = json.loads(sys.argv[5])
sys.path.insert(0, tool_dir)
import licenses
with open(names_path, encoding="utf-8") as handle:
    known = set(json.load(handle))
requested = set()
def recorded_absolute_path(path, filename, root_dir):
    if filename.startswith("/"):
        relative = os.path.normpath(filename.lstrip("/"))
    else:
        relative = os.path.normpath(os.path.join(path, filename))
    key = relative.replace(os.sep, "/")
    if key in known:
        requested.add(key)
        return os.path.join(root_dir, relative)
    return None
licenses.AbsolutePath = recorded_absolute_path
# Without a GN target the tool takes the children of folders named third_party
# and a fixed list of other paths, and it does not go below the paths of that
# list (v8, for example). A folder with a metadata file that this walk does not
# reach is handed to the tool as an extra folder, unless the tool prunes it.
def pruned(directory):
    parts = directory.split("/")
    if parts[0].startswith("out") or any(part in licenses.PRUNE_DIRS for part in parts):
        return True
    return any(os.path.join(*parts[:end]) in licenses.PRUNE_PATHS for end in range(1, len(parts) + 1))
walked = {os.path.normpath(d) for d in licenses.FindThirdPartyDirs(licenses.PRUNE_PATHS, root)}
with_metadata = {posixpath.dirname(name) for name in known
                 if posixpath.basename(name) in licenses.METADATA_FILE_NAMES}
extra = sorted(d for d in with_metadata
               if d and os.path.normpath(d) not in walked and not pruned(d)
               and not (d + "/").startswith("tools/licenses/")  # the tool's own test data
               and not any(c in d for c in '"$\\'))
# The same folder can come twice with different separators; count it once.
dirs = sorted({os.path.normpath(d) for d in licenses.FindThirdPartyDirs(licenses.PRUNE_PATHS, root, extra)})
without_metadata = 0
with_errors = []
# Entries that the tool refuses although a text for them is there: a licence
# file exists but another mandatory line is missing, or the folder is in the
# table of header notices. The generator adds them to the page afterwards.
supplement = []
for directory in dirs:
    try:
        _, errors = licenses.ParseDir(directory, root)
    except licenses.LicenseError:
        without_metadata += 1
        continue
    if not errors:
        continue
    folder = directory.replace(os.sep, "/")
    with_errors.append(folder)
    if directory in licenses.SPECIAL_CASES:
        continue
    readmes = sorted(path for name in licenses.METADATA_FILE_NAMES
                     for path in pathlib.Path(root, directory).glob(name))
    for readme in readmes:
        try:
            dependencies = licenses.ParseMetadataFile(str(readme))
        except licenses.InvalidMetadata:
            continue
        for dependency in dependencies:
            # Only a licence file that the metadata names counts. Without such a
            # line the tool falls back to a file named LICENSE, and that file
            # can belong to another dependency of the same folder.
            named = bool(dependency.get("License File"))
            if not licenses.ProcessMetadata(dependency, str(readme), directory, root):
                continue  # the tool takes this one itself
            if dependency.get("Shipped") == licenses.NO:
                continue
            files = [os.path.relpath(path, root).replace(os.sep, "/")
                     for path in dependency.get("License File") or []] if named else []
            from_header = False
            header = header_notices.get(folder)
            if not files and header and folder + "/" + header in known:
                files = [folder + "/" + header]
                requested.add(files[0])
                from_header = True
            if files:
                supplement.append({"folder": folder, "name": dependency.get("Name") or folder,
                                   "url": dependency.get("URL") or "", "files": files,
                                   "from_header": from_header})
with open(out_path, "w", encoding="utf-8") as handle:
    json.dump({"requested": sorted(requested), "third_party_dirs": len(dirs), "extra_dirs": extra,
               "dirs_without_metadata": without_metadata,
               "dirs_with_metadata_errors": sorted(with_errors), "supplement": supplement,
               "metadata_names": sorted(licenses.METADATA_FILE_NAMES)}, handle)
"""


def sha256_of(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def default_source_url(qt_version):
    minor = ".".join(qt_version.split(".")[:2])
    return (f"https://download.qt.io/archive/qt/{minor}/{qt_version}/submodules/"
            f"qtwebengine-everywhere-src-{qt_version}.tar.xz")


def download(url, target):
    with urllib.request.urlopen(url, timeout=120) as response, target.open("wb") as handle:
        shutil.copyfileobj(response, handle, 1 << 20)


def published_sha256(url):
    """The SHA-256 that the Qt download server gives for a file, or None."""
    try:
        with urllib.request.urlopen(url + ".sha256", timeout=60) as response:
            words = response.read(4096).decode("ascii", "replace").split()
    except OSError:
        return None
    if words and len(words[0]) == 64 and all(c in "0123456789abcdef" for c in words[0].lower()):
        return words[0].lower()
    return None


def chromium_relative(member_name):
    """Path of an archive member below the Chromium root, or None."""
    parts = PurePosixPath(member_name).parts
    if len(parts) <= 1 + len(CHROMIUM_IN_ARCHIVE) or parts[1:1 + len(CHROMIUM_IN_ARCHIVE)] != CHROMIUM_IN_ARCHIVE:
        return None
    relative = parts[1 + len(CHROMIUM_IN_ARCHIVE):]
    # A backslash or a colon in a name would be a separator or a drive on
    # Windows, and the path could then leave the work folder.
    if any(part in ("", ".", "..") or "\\" in part or ":" in part for part in relative):
        return None
    return relative


def is_metadata_name(name):
    return name.startswith("README.") and name.split(".", 1)[1].lower() not in README_DOC_SUFFIXES


def wanted_in_first_pass(relative):
    path = "/".join(relative)
    name = relative[-1]
    return (path in TOOL_FILES
            or (path.startswith(TEMPLATE_DIR) and name.endswith(".tmpl"))
            or is_metadata_name(name)
            or name == "additional_readme_paths.json")


def read_archive(archive_path, root, wanted):
    """One pass over the archive. Unpacks the regular files that `wanted`
    accepts and returns the names of all regular files and of the symbolic
    links. Hard links and other member types are not looked at."""
    files = set()
    links = {}
    made_dirs = set()
    unpacked = 0
    with tarfile.open(archive_path, mode="r|*") as archive:
        for member in archive:
            relative = chromium_relative(member.name)
            if relative is None:
                continue
            # The tool finds its work by walking the tree for folders named
            # third_party, so each child of such a folder must exist, also
            # when nothing of it is unpacked.
            folders = relative if member.isdir() else relative[:-1]
            for index in range(len(folders) - 1):
                if folders[index] != "third_party":
                    continue
                child = folders[:index + 2]
                if child not in made_dirs:
                    made_dirs.add(child)
                    root.joinpath(*child).mkdir(parents=True, exist_ok=True)
            path = "/".join(relative)
            if member.issym():
                links[path] = member.linkname
                continue
            if not member.isfile():
                continue
            files.add(path)
            if not wanted(relative):
                continue
            source = archive.extractfile(member)
            if source is None:
                continue
            target = root.joinpath(*relative)
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("wb") as handle:
                shutil.copyfileobj(source, handle)
            unpacked += 1
    return files, links, unpacked


# Runs the tool as a program. Its folder is put on the module path here, because
# the tool imports a module that lies next to it and -P keeps Python from adding
# that folder by itself.
RUN_TOOL = r"""
import os, runpy, sys
tool_dir = sys.argv[1]
sys.path.insert(0, tool_dir)
sys.argv = [os.path.join(tool_dir, "licenses.py")] + sys.argv[2:]
runpy.run_path(sys.argv[0], run_name="__main__")
"""


def leading_comment(text):
    """The first comment block of a C or C++ source file."""
    lines = text.lstrip("\ufeff").splitlines()
    while lines and not lines[0].strip():
        lines.pop(0)
    block = []
    if lines and lines[0].lstrip().startswith("/*"):
        for line in lines:
            block.append(line)
            if "*/" in line:
                break
    else:
        for line in lines:
            if not line.lstrip().startswith("//"):
                break
            block.append(line)
    return "\n".join(block) + "\n"


def supplement_blocks(root, items):
    """Entries for the page, in the tool's own entry template, for what the
    tool left out although a text is there. Returns the HTML blocks and what
    goes into the record."""
    template = (root / "components" / "about_ui" / "resources" / "about_credits_entry.tmpl").read_text(encoding="utf-8")
    blocks = []
    added = []
    for item in items:
        texts = []
        for relative in item["files"]:
            text = root.joinpath(*relative.split("/")).read_text(encoding="utf-8", errors="replace")
            texts.append(leading_comment(text) if item["from_header"] else text)
        licence = "\n\n".join(texts)
        if item["from_header"] and "copyright" not in licence.lower():
            # The file does not start with a notice; better no entry than a wrong one.
            print(f"WARNING: no notice at the top of {item['files'][0]}; no entry is added for {item['name']}")
            continue
        values = {"id": f"added-{len(blocks)}", "name": item["name"], "url": item["url"] or "#", "license": licence}
        # One pass over the template, so that "{{...}}" inside a text stays as it
        # is. The values are escaped as the tool escapes them.
        block = re.sub(r"\{\{([a-z-]+)\}\}",
                       lambda match: html.escape(values.get(match.group(1), ""), quote=True).replace("*/", "* /"),
                       template)
        blocks.append("<!-- Added by generate_chromium_credits.py: licenses.py leaves this entry out. "
                      f"Text from {', '.join(item['files'])} -->\n{block}")
        added.append({"name": item["name"], "folder": item["folder"], "text_from": item["files"],
                      "from_source_header": item["from_header"]})
    return blocks, added


def run_python(what, code, arguments, cwd):
    # -E -s -P: no environment, no user site, and no folder on the module path
    # that is not asked for.
    result = subprocess.run([sys.executable, "-E", "-s", "-P", "-c", code, *arguments], cwd=cwd,
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        raise RuntimeError(f"{what} failed:\n{result.stdout}\n{result.stderr}")
    return result.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qt-version", required=True, help="for example 6.8.3")
    parser.add_argument("--source-archive", type=Path,
                        help="qtwebengine-everywhere-src-<version>.tar.xz that is already on disk")
    parser.add_argument("--source-url", help="where to get the archive; default is download.qt.io/archive")
    parser.add_argument("--work-dir", type=Path, help="empty folder for the unpacked files; default is a temporary one")
    parser.add_argument("--output-dir", type=Path, default=REPO_ROOT / "packaging" / "chromium-credits")
    parser.add_argument("--allow-unverified-archive", action="store_true",
                        help="go on when the download server gives no SHA-256 for the archive")
    args = parser.parse_args()
    # The version becomes part of a URL and of file names.
    if not re.fullmatch(r"\d+\.\d+\.\d+", args.qt_version):
        raise SystemExit(f"Not a Qt version: {args.qt_version!r}")

    url = args.source_url or default_source_url(args.qt_version)
    own_work_dir = args.work_dir is None
    work = (Path(tempfile.mkdtemp(prefix="chromium-credits-")) if own_work_dir else args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        raise SystemExit(f"{work} is not empty")
    try:
        archive_path = args.source_archive
        if archive_path is None:
            archive_path = work / url.rsplit("/", 1)[-1]
            print(f"Downloading {url}")
            download(url, archive_path)
        archive_sha256 = sha256_of(archive_path)
        expected = published_sha256(url)
        if expected is None:
            # The tool inside the archive is run below, so an archive that was
            # not compared with anything needs a clear yes.
            if not args.allow_unverified_archive:
                raise SystemExit("The download server gave no SHA-256 for the archive. Check the archive yourself "
                                 "and pass --allow-unverified-archive to go on.")
            print("WARNING: the archive is not compared with a SHA-256 of the server")
        elif expected != archive_sha256:
            raise SystemExit(f"SHA-256 of {archive_path.name} is {archive_sha256}, the server says {expected}")

        root = work / "chromium"
        neutral = work / "empty"
        root.mkdir()
        neutral.mkdir()
        print("First pass: the tool, its templates and the metadata files")
        files, links, unpacked = read_archive(archive_path, root, wanted_in_first_pass)
        missing_tool_files = sorted(TOOL_FILES - files)
        if missing_tool_files:
            raise SystemExit(f"Not in the archive: {', '.join(missing_tool_files)}")
        print(f"  {len(files)} files in the Chromium tree, {unpacked} unpacked")

        # A link counts as a file when it points to a regular file in the tree.
        link_targets = {}
        for path, linkname in links.items():
            target = posixpath.normpath(posixpath.join(posixpath.dirname(path), linkname))
            if target in files:
                link_targets[path] = target
        names_path = work / "names.json"
        names_path.write_text(json.dumps(sorted(files | set(link_targets))), encoding="utf-8")
        probe_path = work / "probe.json"
        tool_dir = root / "tools" / "licenses"
        run_python("The licence file probe", LICENCE_FILE_PROBE,
                   [str(tool_dir), str(root), str(names_path), str(probe_path), json.dumps(HEADER_NOTICES)], neutral)
        probe = json.loads(probe_path.read_text(encoding="utf-8"))
        unknown_names = [name for name in probe["metadata_names"] if not is_metadata_name(name)]
        if unknown_names:
            raise SystemExit(f"The tool reads metadata files that the first pass did not unpack: {unknown_names}")

        # Where each requested path comes from: itself, or the target of a link.
        sources = {}
        for path in probe["requested"]:
            sources.setdefault(link_targets.get(path, path), []).append(path)
        print(f"Second pass: {len(probe['requested'])} licence files")
        read_archive(archive_path, root, lambda relative: "/".join(relative) in sources)
        for source, requested_paths in sources.items():
            for path in requested_paths:
                target = root.joinpath(*path.split("/"))
                if path != source:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(root.joinpath(*source.split("/")), target)
                if not target.is_file():
                    raise SystemExit(f"Licence file was not unpacked: {path}")

        page_path = work / "chromium-credits.html"
        # The extra folders go to the tool as a GN list, which is what its
        # option takes.
        run_python("licenses.py credits", RUN_TOOL,
                   [str(tool_dir), "--extra-third-party-dirs=" + json.dumps(probe["extra_dirs"], ensure_ascii=False),
                    "credits", str(page_path)], neutral)
        page = page_path.read_bytes()
        tool_entries = page.count(b'class="product"')
        blocks, added = supplement_blocks(root, probe["supplement"])
        if blocks:
            # The entries stand in one container, which is closed by the last
            # </div> of the page. The added ones go in front of that tag.
            text = page.decode("utf-8")
            end = text.rstrip().rfind("</div>")
            if not text.rstrip().endswith("</div>") or end < 0:
                raise SystemExit("The page does not end as expected; the added entries have no place")
            page = (text[:end] + "\n".join(blocks) + "\n" + text[end:]).encode("utf-8")
        entries = page.count(b'class="product"')
        entries_without_text = page.count(b"<pre></pre>")
        if len(page) < (1 << 20) or entries < 100 or b"Generated by licenses.py" not in page[:200]:
            raise SystemExit(f"The page does not look complete: {len(page)} bytes, {entries} entries")

        version_fields = dict(line.split("=", 1) for line in
                              (root / "chrome" / "VERSION").read_text(encoding="ascii").split() if "=" in line)
        chromium_version = ".".join(version_fields.get(key, "?") for key in ("MAJOR", "MINOR", "BUILD", "PATCH"))
        out = args.output_dir.resolve()
        out.mkdir(parents=True, exist_ok=True)
        stem = f"chromium-credits-qt-{args.qt_version}"
        # The hash below is of the page, not of the gzip file: the same page can
        # give different gzip bytes with another zlib.
        (out / f"{stem}.html.gz").write_bytes(gzip.compress(page, compresslevel=9, mtime=0))
        info = {
            "qt_version": args.qt_version,
            "chromium_version": chromium_version,
            "source": url,
            "source_sha256": archive_sha256,
            "source_sha256_matches_server": True if expected is not None else None,
            "tool": "chromium/tools/licenses/licenses.py credits (no GN target)",
            "third_party_dirs": probe["third_party_dirs"],
            "extra_dirs": len(probe["extra_dirs"]),
            "dirs_without_metadata": probe["dirs_without_metadata"],
            # The tool does not stop for metadata that it cannot use (no licence
            # file, or a mandatory line is missing). Such an entry is left out,
            # or for a few built-in paths printed without a text. The folders
            # are listed here so that the gaps can be seen. For some of them
            # this script adds an entry itself; those are in entries_added.
            "dirs_with_metadata_errors": probe["dirs_with_metadata_errors"],
            "license_files": len(probe["requested"]),
            "entries": entries,
            "entries_from_tool": tool_entries,
            # Added by this script, not by the tool: see supplement_blocks.
            "entries_added": added,
            "entries_without_text": entries_without_text,
            "page_bytes": len(page),
            "page_sha256": hashlib.sha256(page).hexdigest(),
        }
        (out / f"{stem}.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"Wrote {out / (stem + '.html.gz')}: {entries} entries, {len(page)} bytes unpacked")
        if probe["dirs_with_metadata_errors"]:
            print(f"{len(probe['dirs_with_metadata_errors'])} folders have incomplete metadata. The tool leaves "
                  f"them out or prints no text ({entries_without_text} entries without text); {len(added)} entries "
                  f"were added by this script. See dirs_with_metadata_errors and entries_added in {stem}.json")
    finally:
        if own_work_dir:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
