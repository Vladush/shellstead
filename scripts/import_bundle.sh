#!/usr/bin/env bash
# Distributed as install.sh beside shellstead.bundle in the portable handoff.
set -euo pipefail

script_dir="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
destination="${1:-/home/vlad/Projects/shellstead}"
bundle="${2:-$script_dir/shellstead.bundle}"

if [[ "$destination" != /* ]]; then
    printf '%s\n' 'Destination must be an absolute path.' >&2
    exit 2
fi
if [[ -e "$destination" || -L "$destination" ]]; then
    printf 'Refusing to replace existing destination: %s\n' "$destination" >&2
    exit 2
fi
if [[ ! -f "$bundle" || ! -f "$bundle.sha256" ]]; then
    printf 'Expected bundle and checksum beside it: %s\n' "$bundle" >&2
    exit 2
fi
command -v git >/dev/null
bundle_dir="$(CDPATH= cd -- "$(dirname -- "$bundle")" && pwd)"
bundle_name="$(basename -- "$bundle")"
bundle="$bundle_dir/$bundle_name"
if command -v sha256sum >/dev/null; then
    (cd -- "$bundle_dir" && sha256sum --check "$bundle_name.sha256")
elif command -v shasum >/dev/null; then
    (cd -- "$bundle_dir" && shasum -a 256 --check "$bundle_name.sha256")
else
    printf '%s\n' 'Install sha256sum or shasum to verify the bundle.' >&2
    exit 2
fi

mkdir -p -- "$(dirname -- "$destination")"
git clone --branch main -- "$bundle" "$destination"
git -C "$destination" remote remove origin
git -C "$destination" fsck --full
printf '\nCreated local repository: %s\n' "$destination"
git -C "$destination" log -2 --oneline
printf '\nOpen %s/docs/architecture/atlas.html for the diagrams.\n' "$destination"
