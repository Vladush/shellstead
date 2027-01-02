# Engineering documentation

Start with [remaining work](remaining-work.md) for an honest release-gap assessment.
The current code is a working prototype of milestones 1–4. The maintained overview
and release-gap assessment were reconciled with the source on **2026-11-16**.
Validation and decision records retain dated history; their earlier limits are
superseded where later entries record implementation or test evidence.

| Document | Purpose |
|---|---|
| [Architecture atlas](architecture/README.md) | All four C4 levels, landscape, deployment, dynamic flows, class diagrams, concurrency and data models |
| [Offline visual atlas](architecture/atlas.html) | All 32 rendered diagrams in one searchable HTML document |
| [Architecture overview](architecture.md) | Ownership, rendering, jobs and persistence in prose |
| [Decisions and trade-offs](decisions.md) | Implemented architectural choices, alternatives and consequences |
| [Remaining work](remaining-work.md) | Prioritized gaps with acceptance criteria and validation boundaries |
| [Validation record](validation.md) | What has actually been executed, and what has not |
| [Native platform test guide](native-validation.md) | Reproducible Windows, macOS, and Linux test harness (`scripts/validate_native.py`) |
| [Protocol reference](protocol.md) | Generated command, argument, result, error and event schemas |
| [Agent hooks](hooks.md) | Installer behavior, adapters and version boundaries |
| [Multi-agent workflows](multi-agent-workflows.md) | External peers, guarded wake, HITL prompts, SSH forwarding and gateway-pane meshes |
| [Dependencies](dependencies.md) | Immutable source pins and dependency notices |

The source-of-truth diagrams are Mermaid files in architecture/diagrams. Rendered SVGs,
chapter Markdown and an embedded-image HTML atlas are committed beside them.
No browser network connection is needed to view the rendered atlas.
