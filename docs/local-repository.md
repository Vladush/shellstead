# Local Git repository and handoff

The current local checkout (reviewed 2026-11-16) is:

    /home/vlad/Projects/shellstead

The original handoff repository was restored in an execution workspace from a
saved 0.4.1 Git bundle, then rebranded on branch `main`, preserving the original
four commits. At that handoff, no remote was configured or push made, and commit
identity was supplied per command without changing global Git identity.

That handoff predated the current local checkout. The bundle/import instructions
below are for moving an exported revision to another machine or a new destination;
they are not required to use this existing repository. Exported archives also
include a plain source tree for browsing.

## Import an exported repository on another machine

Extract shellstead-repository.zip into a temporary directory, then run the included
installer from that directory:

    bash install.sh

The default destination is /home/vlad/Projects/shellstead. The installer verifies
the bundle checksum and refuses to replace an existing destination. An alternate
new destination may be passed as the first argument.

The equivalent direct Git command is:

    git clone --branch main /absolute/path/to/shellstead.bundle /home/vlad/Projects/shellstead

A direct clone configures its bundle path as origin. The provided installer removes
that temporary origin, leaving a completely local repository. It does not build
the application, install hooks, alter shell configuration or change Git identity.

After import:

    cd /home/vlad/Projects/shellstead
    git status
    git log --oneline
    git fsck --full
    python3 scripts/build_architecture_docs.py --check

Open docs/architecture/atlas.html in a browser. The diagrams are embedded SVG images
and need no network access. Use the root README for compilation and runtime setup.
The source export is convenient for browsing, but it has no history; use the bundle
to obtain the actual Git repository.

## Baseline provenance

| Item | Recorded value |
|---|---|
| Imported source version | milestones 1–4 prototype |
| Initial Git commit | 0c6fdbf |
| Prior delivered file | prototype-milestones2-4.zip |
| Prior archive SHA-256 | e4e18d8185f1e641507bd5146ce6a4b0dd4d3d7ef83c01259561ebf4632d0c9f |
| Source comparison | All 55 imported files matched that archive byte-for-byte |
| Repository branch | main |
| External remote | None |

Each exported delivery's DELIVERY.json records its commit and bundle checksum.
Source, tests, hook templates, shaders, CI and documentation are versioned.
Downloaded SDKs, build directories, node_modules, runtime tokens, user configuration,
local test homes and binaries are excluded. Dependencies are fetched from the
immutable pins in CMakeLists.txt, or supplied through its offline override options.

## Export a later revision

Commit the intended changes on main, then run:

    python3 scripts/export_repository.py /absolute/output/shellstead-repository.zip

The exporter requires a clean working tree, checks generated documentation, creates
and verifies the bundle, and includes a source export from the exact same commit.
The installer implementation is versioned in scripts/import_bundle.sh.
