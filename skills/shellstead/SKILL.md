---
name: shellstead
description: Control Shellstead terminal sessions, panes, workspaces, dialogs, and agent status through its MCP server or shellsteadctl. Use when the user requests terminal automation or when coordinating work inside Shellstead.
---

<!-- shellstead-skill -->

# Shellstead

The daemon owns windows → workspaces → sessions → panes. Companion sessions share a parent session's workspace. Each session has a primary (`left`) pane, an optional split (`right`), and retained scratch pane. Overlays keep the underlying process alive.

Call `version` to discover the protocol and capabilities, then inspect `tree` before targeting another session. Prefer the grouped MCP tools; use `shellsteadctl rpc COMMAND --target ID --args '{...}' --json` for the same registry commands. `shellsteadctl commands --json` and [reference.md](reference.md) give every command and argument. MCP families use an `operation` field containing the full wire name.

## Identity and input

Children receive `SHELLSTEAD_SESSION_ID` (owning session UUID), `SHELLSTEAD_PANE_ID` (stable pane token), `SHELLSTEAD_PANE` (`left`, `right`, `scratch`, `overlay`, or `quick`), `SHELLSTEAD_SOCKET`, `SHELLSTEAD_STATE_DIR`, and `SHELLSTEAD_ENABLED=1`. TCP endpoints also supply `SHELLSTEAD_TOKEN_FILE`. Let the CLI read the token file.

Use your explicit session ID for status updates; an unrelated UI selection can change `active`. Supply `paneID` for the exact surface. `session.type` writes text literally and converts LF to Enter. Include `\n` in JSON text to submit, or use MCP `send_and_read` with `submit: true`. The shell example `"command\\n"` sends a literal backslash; use `printf 'command\n' | shellsteadctl session type --stdin` instead.

Use `session.wait` for a known status change. `send_and_read` can wait for status or for changing output to settle; settled output does not prove a long command has finished. Dialogs and overlays accept `block: true`: one socket request remains open, and disconnect cancels its job.

## Status and coordination

Set your pane to `active` while working, `blocked` while awaiting user input, and `completed` when finished. `msg.send/read/ack` provides bounded pane inboxes: acknowledge handled messages so space is available for new work. The inbox is live daemon state.

Read [cookbook.md](cookbook.md) for companion workers, build watchers, messages, and dialogs. Read [troubleshooting.md](troubleshooting.md) for endpoint and ownership failures.

## Detached processes

A long-lived daemon, tmux server, or screen session inherits the launching pane identity. Clear it when starting a process that must not report status as that pane:

```sh
env -u SHELLSTEAD_SESSION_ID -u SHELLSTEAD_PANE_ID -u SHELLSTEAD_PANE -u SHELLSTEAD_ENABLED tmux new-session
```

Keep socket/token environment only when the detached process still needs deliberate Shellstead control. Do not scrub identity for ordinary commands or companion workers created by the daemon.
