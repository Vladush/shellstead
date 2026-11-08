# Compatibility contract and corrections to the handoff

Verified against upstream commit `71a9483fd6b4cec0039241f995e1cf659f7849a7`
on 2026-11-06. The following is a deliberately bounded subset. Unsupported commands
fail explicitly; they are not implemented as successful no-ops.

## Wire corrections

The supplied handoff flattened command arguments and result fields. Upstream does not:

```json
{"cmd":"session.type","target":"active","args":{"text":"echo hello\n","select":false}}
```

```json
{"ok":true,"result":{"id":"SESSION-UUID","pane":"left"}}
```

```json
{"cmd":"events.read","args":{"run":"APP-RUN-UUID","after":"42","limit":100}}
```

```json
{"ok":true,"result":{"events":{"run":"APP-RUN-UUID","next":43,"items":[]}}}
```

`args.after` is a decimal **string** on the wire. `next` is the last scanned global
sequence, not the first unread sequence. A bootstrap read returns the current run
and sequence without replay. The cursor pairs run identity with sequence so restarting
the host cannot silently mix two histories. Expired, future, and different-run cursors
fail and carry a fresh anchor under `result.events`. Reads are non-destructive. Filters
advance through nonmatching entries, and a full page stops at its final matching entry.
The capacity is 4096; the default page size is 100, maximum 1000.

Upstream's event catalog includes `session.closed`, `tree.changed`, `pane.split`,
`pane.scratch`, and others. The handoff's `session.exited`/`overlay.exited` examples are
not members of the pinned upstream event enum. The original headless host emits `app.launched`,
`session.created`, `status`, and `session.closed`; the mux also emits split, scratch
and overlay tree-change events. On natural child exit it retains
the headless session for read-back and emits `session.closed`; that retention is a
prototype behavior, not a claim about upstream UI removal semantics.

Ordinary control calls are one newline-terminated JSON request and one
newline-terminated response per connection. However, current upstream also contains
special remote-overlay helper commands that switch to streaming after a handshake.
Therefore "every command closes immediately" is not an invariant for all of upstream.
Those streaming commands are out of scope here.

## Implemented surface

| Command | Mux scope / limitation |
|---|---|
| `tree [--window ...] [--json]` | Window-scoped workspaces, sessions, companions and surface IDs; additional GUI metadata is an extension |
| `window new`, `workspace new`, `session new` | Creates model objects and real shells; most advanced upstream creation options are absent |
| `session companion new`, `select`, `rename`, `close` | One companion level; no undo grace or batch close |
| `session split on/off/toggle/close --axis ...` | One retained split; vertical/horizontal axes; close destroys its PTY |
| `session scratch`, `quick` | Retained separate PTYs; show/hide and on/off aliases accepted |
| `session focus`, `session resize --split-ratio` | Primary/split selection and geometry |
| `session type TEXT` / `--stdin` | LF becomes Return; primary, split and scratch selection; GUI clipboard paste is a separate internal command |
| `session text [--all | --lines N]` | Real Ghostty visible/scrollback text for the selected surface |
| `session status STATE` | Four states and sidebar colors; no full upstream animation/auto-reset semantics |
| `session overlay open/close`, `overlay COMMAND` | Separate local process PTY; optional pane scope or floating size; adds jobID/paneID fields; no remote streaming helper or HTML overlay |
| `pick`, `ask`, their `open/result/cancel` forms | Basic fuzzy items, custom value, buttons and text input; no full upstream choice/style/follow contract |
| `events --json` | Polls events.read and prints bare event objects; simplified human formatting |
| `events read --json` | Extension: one event batch |
| `daemon stop`, `shellstead.*` | Extensions for daemon shutdown, GUI frames/input/leases and promise waits |

The old `shellstead-headless` deliberately retains its single-session M1 behavior and
regression suite; use `shellstead-muxd` for the features above. Explicit session targets
can resolve across windows; `--window` restricts the lookup. Targets accept `active`,
UUIDs/prefixes, and pane suffixes. GUI frames and raw input use stable pane IDs.
Companion rows are included in JSON; human tree output remains simplified.

Blocking CLI calls use a second `agterm-x.wait` RPC (alias: `shellstead.wait`) after upstream-shaped open calls.
This protocol extension is required by this implementation's CLI. It is **not** the
upstream overlay helper handshake, and an upstream client will not have the same
blocking/cancellation behavior. `--block`, `--no-block` and the implemented option
subset are documented project behavior, not a claim of complete CLI equivalence.
Unknown commands fail explicitly. Unimplemented optional wire arguments are not
uniformly rejected; do not infer support merely from a successful base command.

The tests verify schemas and behavior of this subset. They do not run the original
Swift agtermctl against this server and are not a comprehensive differential conformance
suite. Full equivalence requires pinned upstream fixtures and bidirectional testing of
every command, option, error, output formatter, environment rule, and lifecycle transition.

## Socket resolution and bridge

Pinned upstream CLI resolution is `--socket`, then `AGTERM_STATE_DIR/agterm.sock`,
then macOS application support (or `/tmp/agterm/agterm.sock`). It does **not** read
`AGTERM_SOCKET` in the inspected implementation.

Shellstead resolution is `--socket` > `SHELLSTEAD_SOCKET` >
`SHELLSTEAD_STATE_DIR/shellstead.sock` > `AGTERM_SOCKET` >
`AGTERM_STATE_DIR/agterm.sock` > the OS default. The new family wins over legacy
configuration. Linux uses `$XDG_RUNTIME_DIR/shellstead.sock` or
`/tmp/shellstead-UID/shellstead.sock`; Windows uses
`%LOCALAPPDATA%\shellstead\shellstead.sock`; macOS uses
`~/Library/Application Support/shellstead/shellstead.sock` (or `/tmp/shellstead/shellstead.sock`).
The package wrapper defaults to `$XDG_STATE_HOME/shellstead`, or
`~/.local/state/shellstead`, only when neither family is configured.
Children receive both variable families with identical endpoint/session/pane values.
Token-file lookup accepts `SHELLSTEAD_TOKEN_FILE`, falling back to `AGTERM_TOKEN_FILE`.

Servers accept both `shellstead.*` and legacy `agterm-x.*` extension commands.
Clients retain the old extension spelling on the wire for existing daemon compatibility;
ordinary upstream-shaped commands are unchanged. Legacy executable aliases are installed.
These are Shellstead compatibility extensions, not claims of upstream full parity.

They are not additions required by upstream. WSL2 localhost requires an appropriate
networking configuration; NAT mode and Docker are not transparently covered.

## Implementation decisions

* Uses **nlohmann/json**, an alternative explicitly listed in the handoff, with CLI11.
  It simplifies preserving and validating the evolving optional upstream JSON fields.
  No binary-size or sub-millisecond-startup claim is made.
* Includes the real `<ghostty/vt.h>` and links the pinned upstream CMake target.
  The supplied `ghostty_vt_new/feed/dump_text` declarations are not the actual ABI.
* ConPTY receives synchronous handles, as Microsoft requires. Overlapped I/O is on
  the host ends of named pipes. A separate reader remains active during resize/close.
* Input is bounded and queued to a dedicated writer, including terminal-query replies,
  avoiding a write-back deadlock inside the VT output parser.
* A bounded worker pool replaces detached per-client threads. Frame limits, whole-frame
  deadlines, partial writes, UTF-8 JSON parsing, and orderly worker joins are implemented.
* The starter's unchecked socket truncation, unconditional unlink, missing closure,
  successful `--json` exit on server errors, empty-argument indexing, and incomplete
  PTY process lifecycle are addressed.
* The WezTerm Go shim is not included: its tree and response schemas are not upstream's,
  and it is a small adapter rather than a protocol-compatible implementation.

## Primary references

* [ControlProtocol.swift](https://github.com/umputun/agterm/blob/71a9483fd6b4cec0039241f995e1cf659f7849a7/agtermCore/Sources/agtermCore/ControlProtocol.swift)
* [ControlResponse.swift](https://github.com/umputun/agterm/blob/71a9483fd6b4cec0039241f995e1cf659f7849a7/agtermCore/Sources/agtermCore/ControlResponse.swift)
* [ControlEvents.swift](https://github.com/umputun/agterm/blob/71a9483fd6b4cec0039241f995e1cf659f7849a7/agtermCore/Sources/agtermCore/ControlEvents.swift)
* [CLI common options](https://github.com/umputun/agterm/blob/71a9483fd6b4cec0039241f995e1cf659f7849a7/agtermCore/Sources/agtermctlKit/Commands.swift)
* [Ghostty C API](https://github.com/ghostty-org/ghostty/tree/83fb95624b0439ee660c2679b43b38c8b63769cd/include/ghostty/vt)
* [Microsoft ConPTY creation guidance](https://learn.microsoft.com/en-us/windows/console/creating-a-pseudoconsole-session)
* [Microsoft WSL networking guidance](https://learn.microsoft.com/en-us/windows/wsl/networking)
