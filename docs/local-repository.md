# Offline Git bundle export and import

The repository at <https://github.com/Vladush/shellstead> tracks full source, tests,
hooks, shaders, CI workflows, and architecture documentation on `main`.

The bundle/import instructions below support transferring an exported revision to an
air-gapped or offline machine. Exported archives also include a plain source tree for
browsing.

## Import an exported repository on another machine

Extract `shellstead-repository.zip` into a temporary directory, then run the included
installer from that directory:

    bash install.sh

The default destination is `$HOME/Projects/shellstead`. The installer verifies the
bundle checksum and refuses to replace an existing destination. An alternate new
destination may be passed as the first argument:

    bash install.sh /absolute/path/to/shellstead

The equivalent direct Git command is:

    git clone --branch main /absolute/path/to/shellstead.bundle /absolute/path/to/shellstead

A direct clone configures its bundle path as `origin`. The provided installer removes
that temporary origin, leaving a self-contained clone without altering global Git
identity or shell configuration.

After import:

    cd /absolute/path/to/shellstead
    git status
    git log --oneline
    git fsck --full
    python3 scripts/build_architecture_docs.py --check

Open `docs/architecture/atlas.html` in a browser. The diagrams are embedded SVG images
and need no network access. Use the root `README.md` for compilation and runtime setup.
The source export is convenient for browsing, but it has no `.git` history; use the
bundle to obtain the actual Git repository.

## Archive contents and dependency pins

Each exported archive's `DELIVERY.json` records its commit hash and bundle checksum.
Source, tests, hook templates, shaders, CI, and documentation are versioned.
Downloaded SDKs, build directories, `node_modules`, runtime tokens, user configuration,
local test homes, and binaries are excluded. Dependencies are fetched from the immutable
pins in `CMakeLists.txt`, or supplied through its offline override options
(`FETCHCONTENT_SOURCE_DIR_*` and `scripts/prefetch_ghostty.py`).

## Export a later revision

Commit the intended changes on main, then run:

    python3 scripts/export_repository.py /absolute/output/shellstead-repository.zip

The exporter requires a clean working tree, checks generated documentation, creates
and verifies the bundle, and includes a source export from the exact same commit.
The installer implementation is versioned in scripts/import_bundle.sh.
