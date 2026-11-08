# Existing implementations and reuse assessment

README and control-documentation review, 2026-11-06. This is not a source-code audit
or a runtime test of the projects below. Upstream explicitly calls its related projects
independent and not maintained there. **Upstream-listed does not mean an official port.**

| Repository | Current description | Control interface | Relation / implication |
|---|---|---|---|
| [melonamin/agterm-linux](https://github.com/melonamin/agterm-linux) | Swift GTK4/libadwaita frontend, libghostty, shared agtermCore | `agtermctl` | Independent Linux-maintained fork listed upstream; strongest reference for shared protocol/controller behavior; platform-specific limitations remain |
| [yeroo/agwinterm](https://github.com/yeroo/agwinterm) | C#/.NET, Win32 + Direct2D, Rust emulator core and pty-host | `agwintermctl`, local named pipe, `AGWINTERM_*` | Independent from-scratch Windows implementation listed upstream; useful ConPTY/persistence reference, not a byte-identical AF_UNIX endpoint |
| [yeroo/agliteterm](https://github.com/yeroo/agliteterm) | C++ Win32/WTL frontend; consumes ABI-pinned Rust core and pty-host artifacts | `agwintermctl` dialect; README documents 65 verbs | Windows sibling linked by agwinterm; not independently listed in the inspected upstream agterm README; shared API subset, not proof of full upstream parity |
| [jokius/rook](https://github.com/jokius/rook) | macOS Swift/AppKit/SwiftUI, libghostty | **`rookctl`** | Direct fork listed upstream; app, CLI, and environment renamed; the supplied `agtermctl` label is stale |
| [ryuldashev/agx](https://github.com/ryuldashev/agx) | macOS agterm fork with connected-agent functionality | `agtermctl` plus **`agx`** | Community fork; README installs both control and agent-facing CLIs; not listed in the inspected upstream related-project list |

## Consequences for Shellstead

1. Existing native Windows products substantially reduce the need to build an entire
   terminal merely to obtain an agent-oriented Windows workflow. They should be evaluated
   first if a single C++/Qt application across all OSes is not itself a requirement.
2. Keeping the requested C++23/Qt/Ghostty architecture makes wholesale reuse of the
   C#/Rust or WTL/Rust application incompatible with that choice. Reuse would introduce
   another VT backend or another UI framework and requires a new architecture decision.
3. Named pipes, different executable names, environment conventions, event catalogs,
   response structures, and supported command subsets prevent assuming transparent
   compatibility from similar command names. A named-pipe backend adapter is a separate,
   testable integration option, not a reason to rename an executable and claim parity.
4. agwinterm's pty-host is a concrete reference for Milestone 4's lifecycle and process
   boundary. Its mere existence does not establish that its state-replay protocol can
   serialize a Ghostty VT instance or be linked directly into this C++ project.
5. No source from these forks was copied into this prototype. Direct code reuse should
   retain project-specific notices, check the relevant files' licenses and third-party
   dependencies, and pin both the core ABI and host protocol.

The Linux fork explicitly documents some desktop limitations (for example global
hotkey behavior and window placement), so describing the entire application as
unqualified "1:1 parity" would also be too strong.

Sources: the linked repository READMEs, [agwinterm control API](https://github.com/yeroo/agwinterm/blob/main/docs/control-api.md),
and [upstream related projects](https://github.com/umputun/agterm#related-projects).
