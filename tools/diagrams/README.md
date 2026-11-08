# Optional architecture rendering tools

The terminal build does not depend on Node or these packages. The repository
already contains editable Mermaid sources, rendered SVG files and an offline HTML atlas.

To regenerate, install Node 20+ and a local Chromium browser, then from the repository:

    PUPPETEER_SKIP_DOWNLOAD=1 npm ci --prefix tools/diagrams
    PUPPETEER_EXECUTABLE_PATH=/usr/bin/chromium npm run render --prefix tools/diagrams
    python3 scripts/build_architecture_docs.py
    python3 scripts/build_architecture_docs.py --check

On another OS, set the browser variable to its executable, or let Puppeteer install
its matching browser by omitting PUPPETEER_SKIP_DOWNLOAD during npm ci.
Keep Chromium sandboxing enabled on your workstation. The restricted validation
container used Chrome Headless Shell with SHELLSTEAD_DOCS_HEADLESS_SHELL=1 and
SHELLSTEAD_DOCS_NO_SANDBOX=1 for local, trusted diagram sources only. Headless Shell
avoids the regular browser profile's AF_UNIX singleton socket in that environment.

Each diagram is parsed and rendered by Mermaid CLI. rendered/manifest.json records
the source/config digest and the SVG digest. The Python builder checks these before
generating the chapter Markdown and the self-contained atlas. --check performs no
writes and rejects stale generated files, missing source references and broken
relative Markdown links. Edit diagrams/*.mmd and catalog.json, then regenerate;
do not edit the generated chapters or HTML directly.

The CLI and its Puppeteer peer are pinned in package-lock.json for reproducibility.
They are documentation-only dependencies, never linked or shipped in terminal binaries.
