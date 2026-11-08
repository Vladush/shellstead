# Local Git repository and handoff

The requested project location is:

    /home/vlad/Projects/shellstead

The current working repository was restored in the execution workspace from the
saved 0.4.1 Git bundle, then rebranded on branch `main`. The original four commits
are preserved. No remote is configured and no push was made. Commit identity is
supplied only to individual commit commands; global Git identity is unchanged.

The user's computer is not mounted here. Importing the portable Git bundle on
that computer is what creates the repository at the default destination above.
The plain source export is also included for browsing.

## Install the repository on the intended machine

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
| Imported source version | agterm-x 0.4.0, milestones 1–4 prototype |
| Initial Git commit | 0c6fdbf |
| Prior delivered file | agterm-x-milestones2-4.zip |
| Prior archive SHA-256 | e4e18d8185f1e641507bd5146ce6a4b0dd4d3d7ef83c01259561ebf4632d0c9f |
| Source comparison | All 55 imported files matched that archive byte-for-byte |
| Repository branch | main |
| External remote | None |

The delivery's DELIVERY.json records the final commit and bundle checksum.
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
