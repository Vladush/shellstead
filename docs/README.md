# Engineering documentation

Start with [remaining work](remaining-work.md) for an honest release-gap assessment.
The current code is a working prototype of milestones 1–4, with a documented subset
of the upstream interface.

| Document | Purpose |
|---|---|
| [Architecture atlas](architecture/README.md) | All four C4 levels, landscape, deployment, dynamic flows, class diagrams, concurrency and data models |
| [Offline visual atlas](architecture/atlas.html) | All 32 rendered diagrams in one searchable HTML document |
| [Architecture overview](architecture.md) | Ownership, rendering, jobs and persistence in prose |
| [Decisions and trade-offs](decisions.md) | Implemented architectural choices, alternatives and consequences |
| [Remaining work](remaining-work.md) | Prioritized gaps with acceptance criteria and validation boundaries |
| [Compatibility contract](compatibility.md) | Supported commands, actual upstream wire shape and extensions |
| [Validation record](validation.md) | What has actually been executed, and what has not |
| [Agent hooks](hooks.md) | Installer behavior, adapters and version boundaries |
| [Dependencies](dependencies.md) | Immutable source pins and dependency notices |
| [Ecosystem](ecosystem.md) | Related forks and native Windows reimplementations |
| [Local repository](local-repository.md) | Git baseline, bundle import and the requested local path |
| [Gemini Argon 4 High handover](handover-gemini-argon-4-high.md) | Continuation prompt, source map, protocol, evidence and prioritized next tasks |

The source-of-truth diagrams are Mermaid files in architecture/diagrams. Rendered SVGs,
chapter Markdown and an embedded-image HTML atlas are committed beside them.
No browser network connection is needed to view the rendered atlas.
