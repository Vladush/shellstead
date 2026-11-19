#!/usr/bin/env python3
"""Generate the architecture chapters and offline atlas from reviewed Mermaid sources."""
from __future__ import annotations
import argparse
import base64
import hashlib
import html
import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
DOC = ROOT / "docs/architecture"
FENCE = chr(96) * 3
SECTIONS = {
    "c4": "C4 landscape, context, containers and components",
    "code": "Code-level class diagrams and persisted data",
    "deployment": "Platform deployment",
    "flows": "Runtime flows and lifecycles",
    "runtime": "Concurrency, trust, build and verification",
}
CSS = """
:root { color-scheme:light; --ink:#172d46; --muted:#52677d; --line:#dbe4ec; --accent:#107b66; }
* { box-sizing:border-box; }
body { margin:0; color:var(--ink); background:#f5f7fa; font:16px/1.65 system-ui,sans-serif; }
nav { position:fixed; width:290px; height:100vh; overflow:auto; background:#13283d; color:#eef5ff; padding:28px 22px; }
nav strong { display:block; font-size:24px; letter-spacing:-.6px; }
nav p { color:#b9cbdc; font-size:13px; margin-top:5px; }
nav a { display:block; color:#dbe9f6; text-decoration:none; font-size:13px; padding:5px 0; }
nav a:hover { color:white; text-decoration:underline; }
nav h3 { margin:24px 0 8px; color:#82d7c0; font-size:12px; text-transform:uppercase; letter-spacing:.08em; }
nav input { width:100%; border:1px solid #5b7085; border-radius:5px; padding:9px; color:white; background:#1f384e; }
main { margin-left:290px; max-width:1400px; padding:48px 48px 80px; }
header { border-bottom:1px solid var(--line); padding-bottom:30px; }
.eyebrow { color:var(--accent); font-weight:700; font-size:12px; letter-spacing:.12em; text-transform:uppercase; }
h1 { font-size:46px; line-height:1.1; letter-spacing:-1.8px; margin:14px 0 20px; }
h2 { font-size:27px; line-height:1.3; margin:8px 0 14px; }
p { max-width:850px; }
a { color:#155a92; text-underline-offset:3px; }
.badges { display:flex; flex-wrap:wrap; gap:8px; margin-top:20px; }
.badge { font-size:12px; border:1px solid var(--line); background:white; padding:5px 10px; border-radius:4px; }
article { background:white; border:1px solid var(--line); border-radius:8px; padding:30px; margin-top:28px; scroll-margin-top:20px; }
article[hidden], nav a[hidden] { display:none; }
figure { margin:22px 0; border:1px solid #e5ebf1; background:white; padding:18px; overflow:auto; border-radius:5px; }
figure a { display:block; }
figure img { display:block; width:100%; height:auto; margin:auto; }
figcaption { color:var(--muted); font-size:12px; margin-top:12px; }
ul { padding-left:22px; }
li { margin-bottom:7px; }
.sources { font-size:12px; color:var(--muted); }
.sources a { display:inline-block; margin-right:12px; }
details { margin-top:18px; font-size:13px; }
pre { overflow:auto; background:#f3f6fa; padding:16px; border-radius:4px; font-size:12px; line-height:1.5; }
.callout { padding:14px 18px; background:#e9f5f0; border-left:3px solid var(--accent); }
@media(max-width:900px) { nav { position:relative; width:auto; height:auto; max-height:340px; } main { margin:0; padding:28px 18px; } h1 {font-size:36px;} article {padding:20px;} }
@media print { nav {display:none;} main {margin:0; padding:0;} article {break-before:page; border:0; padding:10px;} figure {border:0; padding:0;} figure img {min-width:0; max-height:240mm;} details {display:none;} }
"""
SCRIPT = """
const input=document.getElementById('filter');
input.addEventListener('input',()=>{
  const term=input.value.trim().toLowerCase();
  for(const article of document.querySelectorAll('article')){
    const visible=article.textContent.toLowerCase().includes(term);
    article.hidden=!visible;
    document.querySelector('nav a[href="#'+article.id+'"]').hidden=!visible;
  }
});
"""

def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()

def load():
    catalog = json.loads((DOC / "diagrams/catalog.json").read_text(encoding="utf-8"))
    receipts = json.loads((DOC / "rendered/manifest.json").read_text(encoding="utf-8"))
    by_id = {item["id"]: item for item in receipts["diagrams"]}
    config = (ROOT / "tools/diagrams/mermaid.json").read_bytes()
    ids = set()
    for item in catalog["diagrams"]:
        ident = item["id"]
        if ident in ids or item["section"] not in SECTIONS:
            raise ValueError(f"Invalid or duplicate catalog entry: {ident}")
        ids.add(ident)
        source = (DOC / "diagrams" / (ident + ".mmd")).read_bytes()
        svg = (DOC / "rendered" / (ident + ".svg")).read_bytes()
        record = by_id[ident]
        if record["source_config_sha256"] != sha(source + config) or record["svg_sha256"] != sha(svg):
            raise ValueError(f"Stale render: {ident}; run the renderer first")
        image = ET.fromstring(svg)
        viewbox = [float(v) for v in image.attrib["viewBox"].split()]
        if min(viewbox[2:]) <= 0 or not any(n.tag.endswith("text") for n in image.iter()):
            raise ValueError(f"Empty or invalid rendered diagram: {ident}")
        for path in item["sources"]:
            if not (ROOT / path).is_file():
                raise ValueError(f"Missing source reference: {path}")
        item["body"] = source.decode()
        item["svg"] = svg
        item["svg_width"] = viewbox[2]
    if ids != set(by_id) or ids != {p.stem for p in (DOC / "diagrams").glob("*.mmd")}:
        raise ValueError("Catalog, sources and rendered receipt have different diagram sets")
    return catalog, receipts

def source_links(item):
    return ", ".join(f"[{p}](../../{p})" for p in item["sources"])

def chapter(section, items):
    lines = [f"# {SECTIONS[section]}", "", "[Atlas index](README.md) · [Offline rendered atlas](atlas.html)", "",
             "Generated from the reviewed diagram sources and catalog. Solid relationships describe current code;",
             "dashed relationships are qualified reference, conditional or planned links, as labelled.", ""]
    for item in items:
        lines += [f"## {item['id'][:2]}. {item['title']}", "", f"**{item['kind']}**", "", item["summary"], "",
                  f"[Editable Mermaid](diagrams/{item['id']}.mmd) · [Rendered SVG](rendered/{item['id']}.svg)", "",
                  FENCE + "mermaid", item["body"].rstrip(), FENCE, ""]
        lines += ["- " + note for note in item["notes"]]
        lines += ["", "**Source:** " + source_links(item), ""]
    return "\n".join(lines)

def index(catalog):
    lines = ["# shellstead architecture atlas", "", f"Reviewed {catalog['date']} against prototype {catalog['project_version']}.",
      "All four C4 levels are included, with system landscape, dynamic and deployment supporting views.",
      "Class diagrams form C4 level 4; C4 is notation-independent, so the structural views use labelled Mermaid flowcharts.",
      "", "[Open the offline rendered atlas](atlas.html) · [Remaining work](../remaining-work.md) · "
      "[Architecture decisions](../decisions.md) · [Validation evidence](../validation.md)", "",
      "The diagrams describe implemented code. Conditional Windows/WSL connectivity and unexecuted validation gates "
      "are labelled explicitly. A container means an executable or data store, not a Docker container.", "",
      "## Browse by concern", ""]
    for key, title in SECTIONS.items():
        lines.append(f"- [{title}]({key}.md)")
    lines += ["", "## Diagram catalog", "", "| # | View | Level or purpose |", "|---|---|---|"]
    for item in catalog["diagrams"]:
        lines.append(f"| {item['id'][:2]} | [{item['title']}](rendered/{item['id']}.svg) | {item['kind']} |")
    lines += ["", "## Ownership invariants", "",
      "- The daemon owns every PTY and Ghostty terminal. A GUI exit cannot destroy a session.",
      "- A companion is a session with a parent ID; primary, split, scratch, Quick and overlay are distinct PTY surfaces.",
      "- Snapshot damage and event cursors are per reader. Reads do not consume another reader's state.",
      "- Overlay jobs own separate processes. Closing an overlay reveals the continuing underlying terminal.",
      "- Viewer leases control UI availability; they are not per-pane authorization boundaries.",
      "- Live restore requires a living daemon. Disk layout restore starts new processes.",
      "", "## Rebuild and review", "",
      "Edit diagrams/*.mmd and diagrams/catalog.json; regenerate SVGs and documents using",
      "[the documentation toolchain](../../tools/diagrams/README.md). --check verifies hashes,",
      "source references, generated content and local Markdown links. Rendered SVGs and this HTML atlas",
      "require no Mermaid installation or network connection to view.",
      "", "## Reference", "",
      "[The official C4 diagram taxonomy](https://c4model.com/diagrams) defines the four static",
      "levels and landscape/dynamic/deployment supporting views. All architecture content here",
      "was derived from this repository; C4 examples were not copied.", ""]
    return "\n".join(lines)

def atlas(catalog, receipts):
    esc = html.escape
    nav = [f'<nav><strong>Shellstead</strong><p>Architecture atlas · prototype {esc(catalog["project_version"])}</p>',
           '<label for="filter">Find a view</label><input id="filter" type="search" placeholder="e.g. restore, PTY, Windows">']
    for key, title in SECTIONS.items():
        nav.append(f"<h3>{esc(title)}</h3>")
        for item in catalog["diagrams"]:
            if item["section"] == key:
                nav.append(f'<a href="#{item["id"]}">{item["id"][:2]} · {esc(item["title"])}</a>')
    nav.append('</nav>')
    main = [f'<main><header><div class="eyebrow">Engineering reference · {esc(catalog["date"])}</div>',
       '<h1>A native terminal.<br>One persistent process owner.</h1>',
       '<p>The implemented Shellstead architecture, from system context to C++ ownership, threads and control flows. '
       'Every view links to source files and calls out its limits.</p>',
       '<div class="badges"><span class="badge">32 diagrams</span><span class="badge">All 4 C4 levels</span>'
       '<span class="badge">Offline SVG atlas</span><span class="badge">C++23 · Qt 6.8 · Ghostty</span></div></header>',
       '<p class="callout"><strong>Status:</strong> milestones 1–4, protocol conformance fixtures, Wayland shortcut '
       'integration and split Linux packages are implemented. Known runtime/UX defects, native Windows/macOS '
       'execution, terminal interaction, real-agent validation, extended performance checks and package '
       'install/upgrade validation remain open.</p>',
       '<p><a href="../remaining-work.md">Remaining work and acceptance gates</a> · '
       '<a href="../decisions.md">Architecture decisions</a> · <a href="../validation.md">Validation record</a> · '
       '<a href="../local-repository.md">Local Git setup</a></p>',
       '<p>Solid relationships describe implemented behavior. Dashed links are reference, conditional or planned '
       'relationships as labelled. Deployment views show code targets, not proof that native runtime tests passed. '
       'Click a diagram to inspect its standalone SVG; original Mermaid text is included below each view.</p>']
    for item in catalog["diagrams"]:
        encoded = base64.b64encode(item["svg"]).decode()
        main += [f'<article id="{item["id"]}"><div class="eyebrow">{esc(item["kind"])}</div>',
                 f'<h2>{item["id"][:2]} / {esc(item["title"])}</h2><p>{esc(item["summary"])}</p>',
                 f'<figure><a href="rendered/{item["id"]}.svg" target="_blank" rel="noopener">'
                 f'<img src="data:image/svg+xml;base64,{encoded}" style="max-width:{item["svg_width"]}px" alt="{esc(item["title"])}"></a>'
                 '<figcaption>Rendered from the versioned Mermaid source. The embedded image works offline.</figcaption></figure>',
                 '<ul>' + ''.join('<li>' + esc(n) + '</li>' for n in item["notes"]) + '</ul>',
                 '<p class="sources"><strong>Source:</strong> ' +
                 ''.join(f'<a href="../../{esc(p)}">{esc(p)}</a>' for p in item["sources"]) + '</p>',
                 '<details><summary>Mermaid source</summary><pre>' + esc(item["body"]) + '</pre></details></article>']
    main += ['<p class="sources">C4 terminology: <a href="https://c4model.com/diagrams">c4model.com</a>. '
             'Rendered with Mermaid CLI ' + esc(receipts["mermaid_cli"]) + '. '
             'No external scripts, fonts or image requests are required.</p></main>']
    return '<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">' \
        '<title>Shellstead — Architecture atlas</title><style>' + CSS + '</style></head><body>' \
        + ''.join(nav + main) + '<script>' + SCRIPT + '</script></body></html>\n'

def check_links():
    errors = []
    for path in [ROOT / "README.md", *(ROOT / "docs").rglob("*.md"), ROOT / "tools/diagrams/README.md"]:
        for dest in re.findall(r"!?\[[^\]]*\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)", path.read_text(encoding="utf-8")):
            if dest.startswith(("https:", "http:", "mailto:", "#", "data:")):
                continue
            target = dest.split("#")[0]
            if target and not (path.parent / target).exists():
                errors.append(f"{path.relative_to(ROOT)}: {dest}")
    if errors:
        raise ValueError("Broken relative links:\n" + "\n".join(errors))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify without writing")
    args = parser.parse_args()
    catalog, receipts = load()
    outputs = {DOC / "README.md": index(catalog), DOC / "atlas.html": atlas(catalog, receipts)}
    for key in SECTIONS:
        outputs[DOC / (key + ".md")] = chapter(key, [d for d in catalog["diagrams"] if d["section"] == key])
    for path, contents in outputs.items():
        if args.check:
            if not path.exists() or path.read_text(encoding="utf-8") != contents:
                raise ValueError(f"Stale generated document: {path.relative_to(ROOT)}")
        else:
            path.write_text(contents, encoding="utf-8", newline="\n")
    check_links()
    print(f"{len(catalog['diagrams'])} rendered diagrams; {len(outputs)} generated documents; hashes and local links verified")

if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
