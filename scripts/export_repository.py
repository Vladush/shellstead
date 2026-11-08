#!/usr/bin/env python3
"""Export a clean main branch as a Git bundle plus browsable source ZIP."""
from __future__ import annotations
import argparse
from datetime import datetime, timezone
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]

def git(*args: str) -> bytes:
    return subprocess.check_output(["git", "-C", str(ROOT), *args])

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="destination ZIP outside the source tree")
    args = parser.parse_args()
    output = args.output.expanduser().resolve()
    if output.is_relative_to(ROOT):
        raise SystemExit("Choose an output outside the repository")
    if git("status", "--porcelain").strip():
        raise SystemExit("Commit or resolve working-tree changes before export")
    if git("branch", "--show-current").decode().strip() != "main":
        raise SystemExit("Export the intended main branch explicitly")
    commit = git("rev-parse", "HEAD").decode().strip()
    subprocess.run([sys.executable, str(ROOT / "scripts/build_architecture_docs.py"), "--check"], check=True)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="shellstead-export-") as temp:
        temp = Path(temp)
        bundle = temp / "shellstead.bundle"
        git("bundle", "create", str(bundle), "refs/heads/main", "HEAD")
        git("bundle", "verify", str(bundle))
        checksum = hashlib.sha256(bundle.read_bytes()).hexdigest()
        count = len(git("ls-files", "-z").split(b"\0")) - 1
        delivery = {
            "project": "shellstead", "branch": "main", "commit": commit,
            "created_utc": datetime.now(timezone.utc).isoformat(),
            "tracked_files": count, "diagrams": 32,
            "bundle_sha256": checksum,
            "requested_local_path": "/home/vlad/Projects/shellstead",
            "remote": None,
            "source_export": "shellstead/",
            "installation": "Extract this ZIP, then run bash install.sh on the intended machine."
        }
        readme = f"""shellstead — complete local Git handoff

Commit: {commit}
Branch: main
Tracked files: {count}
Architecture diagrams: 32

This archive contains:
  shellstead/                 browsable source and documentation export
  shellstead.bundle           complete main-branch Git history
  shellstead.bundle.sha256    bundle checksum
  install.sh                safe clone into a NEW directory
  DELIVERY.json             exact delivery metadata

On the intended Linux machine, after extraction:
  bash install.sh

Default destination:
  /home/vlad/Projects/shellstead

To choose another new absolute path:
  bash install.sh /absolute/new/path/shellstead

The installer refuses an existing destination, verifies the checksum, clones the
bundle, removes its temporary origin and checks Git object integrity. It does not
build/install the terminal, configure agents or alter global Git identity.

Open shellstead/docs/architecture/atlas.html for all rendered diagrams, or inspect
shellstead/docs/remaining-work.md for release gaps. The source export has no .git;
use the bundle/installer to obtain the actual repository and commit history.

The requested path was created in the execution environment, not on an unmounted
user computer. Run the installer locally to place it on that computer.
"""
        source = zipfile.ZipFile(io.BytesIO(git("archive", "--format=zip", "--prefix=shellstead/", "HEAD")))
        staged = temp / output.name
        with zipfile.ZipFile(staged, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for info in source.infolist():
                archive.writestr(info, source.read(info.filename))
            archive.write(bundle, "shellstead.bundle")
            archive.writestr("shellstead.bundle.sha256", checksum + "  shellstead.bundle\n")
            archive.writestr("DELIVERY.json", json.dumps(delivery, indent=2) + "\n")
            archive.writestr("README-local.txt", readme)
            installer = zipfile.ZipInfo("install.sh")
            installer.external_attr = 0o100755 << 16
            archive.writestr(installer, (ROOT / "scripts/import_bundle.sh").read_bytes())
        # Stage in the destination directory for atomic replacement across filesystems.
        with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.name + ".", delete=False) as handle:
            final_temp = Path(handle.name)
            try:
                handle.write(staged.read_bytes())
            except BaseException:
                final_temp.unlink(missing_ok=True)
                raise
        try:
            final_temp.replace(output)
        finally:
            final_temp.unlink(missing_ok=True)
        print(json.dumps({"output": str(output), "commit": commit, "files": count,
                          "zip_bytes": output.stat().st_size, "bundle_sha256": checksum}, indent=2))

if __name__ == "__main__":
    main()
