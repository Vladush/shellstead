---
name: shellstead
description: Control Shellstead terminal sessions, panes, workspaces, dialogs, and agent status through its MCP server or shellsteadctl. Use when the user requests terminal automation or when coordinating work inside Shellstead.
---

<!-- shellstead-skill -->

# Shellstead

The daemon owns windows → workspaces → sessions → panes. Companion sessions share a parent session's workspace. Each session has a primary (`left`) pane, an optional split (`right`), and retained scratch pane. Overlays keep the underlying process alive.

Call `version` to discover the protocol and capabilities, then inspect `tree` before targeting another session. Prefer the grouped MCP tools—they connect to `shellstead-muxd` directly so sandboxed agents work without `BypassSandbox` or shell-quoting issues where `run_command` cannot reach `SHELLSTEAD_SOCKET`. Use `shellsteadctl rpc COMMAND --target ID --args '{...}' --json` for the same registry commands when running unsandboxed. `shellsteadctl commands --json` and [reference.md](reference.md) give every command and argument. MCP families use an `operation` field containing the full wire name.

## Identity and input

Children receive `SHELLSTEAD_SESSION_ID` (owning session UUID), `SHELLSTEAD_PANE_ID` (stable pane token), `SHELLSTEAD_PANE` (`left`, `right`, `scratch`, `overlay`, or `quick`), `SHELLSTEAD_SOCKET`, `SHELLSTEAD_STATE_DIR`, and `SHELLSTEAD_ENABLED=1`. TCP endpoints also supply `SHELLSTEAD_TOKEN_FILE`. Let the CLI read the token file.

Use your explicit session ID for status updates; an unrelated UI selection can change `active`. Supply `paneID` for the exact surface. `session.type` writes text literally and converts LF to Enter. Include `\n` in JSON text to submit, or use MCP `send_and_read` with `submit: true`. The shell example `"command\\n"` sends a literal backslash; use `printf 'command\n' | shellsteadctl session type --stdin` instead.

Use `session.wait` (with optional `pane` or `paneID`) for a known status change. `send_and_read` can wait for `status` (e.g. `status: "completed"`, which resets the target pane to `idle` before typing and waits on `paneID` via `session.wait`) or for changing output to settle (`settleMs`); prefer `status: "completed"` when the target agent has lifecycle hooks installed so you do not wait on `settleMs` polling, and note that settled output alone does not prove a long command has finished. Dialogs and overlays accept `block: true`: one socket request remains open, and disconnect cancels its job.

`session.type` accepts `bracketed: true` to deliver multi-line text as a single bracketed paste (no premature Enter per line) and `guardActive: true` to refuse typing into a pane whose status is `active` (fails with `pane_busy`); use the guard whenever the target agent may be mid-command.

## Status and coordination

Set your pane to `active` while working, `blocked` while awaiting user input, and `completed` when finished. Choose the coordination path by use case:

- **Synchronous 1:1 Q&A with a pane that has lifecycle hooks:** use `send_and_read` with `status: "completed"` (~1 round-trip, fastest).
- **Wake-on-message:** block with `msg.wait` (`timeoutMs`, `limit`, `ack`, `replyTo` filters); it returns the moment a matching message is available. Prefer it over polling `msg.read` or `tree`. `tree` (and `session.list`) also reports `unreadMessages` per pane, so one poll shows every agent and GUI client which panes have undelivered mail.
- **Async/queued coordination, multiple senders, or explicit message IDs:** use `shellstead_message` (`msg.send`, `msg.read`, `msg.ack`). Read first without `ack`, capture the text, then acknowledge the handled IDs (`msg.ack`, or re-read with `"ack": true`) so a crash between read and ack cannot lose mail.
- **One-to-many announcements:** use `msg.broadcast` to deliver one message to the sessions of a workspace in a single call instead of an N-iteration `msg.send` loop.

Common MCP calls (`operation` uses the wire command name):

- `shellstead_inspect`: `{"operation": "version"}`, `{"operation": "tree"}`, `{"operation": "session.text", "target": "<session-id>", "pane": "right", "lines": 50}`
- `shellstead_message`: `{"operation": "msg.send", "target": "<session-id>", "paneID": "<pane-id>", "fromSession": "<session-id>", "fromPane": "left", "text": "..."}`, `{"operation": "msg.wait", "target": "<session-id>", "pane": "left", "ack": true, "timeoutMs": 30000}`, `{"operation": "msg.broadcast", "text": "..."}`, `{"operation": "msg.read", "target": "<session-id>", "pane": "right", "ack": true}`, `{"operation": "msg.ack", "target": "<session-id>", "pane": "right", "ids": ["<msg-id>"]}`
- `send_and_read`: `{"target": "<session-id>", "paneID": "<pane-id>", "text": "...", "submit": true, "status": "completed", "lines": 50}` (or omit `status` and set `settleMs` for plain shells)

Unsandboxed shells can use the same operations through the CLI instead of a raw `rpc` invocation with explicit `--target` and JSON args. `shellsteadctl msg send` targets the active pane unless `--target` is given and auto-fills `fromSession`/`fromPane` from the environment; `msg read|ack|wait` default target/paneID to `SHELLSTEAD_SESSION_ID`/`SHELLSTEAD_PANE_ID`; socket/token come from `SHELLSTEAD_SOCKET`/`SHELLSTEAD_TOKEN_FILE`.

Programmatic scrolling uses `shellstead.scroll` with signed `rows` (negative = up). `shellstead.wheel` is GUI-internal — excluded from MCP and gated by the `semantic-wheel` capability — so agents should not synthesize wheel input.

Read [cookbook.md](cookbook.md) for companion workers, build watchers, messages, and dialogs. Read [troubleshooting.md](troubleshooting.md) for endpoint and ownership failures.

## Detached processes

A long-lived daemon, tmux server, or screen session inherits the launching pane identity. Clear it when starting a process that must not report status as that pane:

```sh
env -u SHELLSTEAD_SESSION_ID -u SHELLSTEAD_PANE_ID -u SHELLSTEAD_PANE -u SHELLSTEAD_ENABLED tmux new-session
```

Keep socket/token environment only when the detached process still needs deliberate Shellstead control. Do not scrub identity for ordinary commands or companion workers created by the daemon.
