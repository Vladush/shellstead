# Shellstead workflows

Create a build watcher as a companion of the current explicit session:

```sh
shellsteadctl session companion new --target "$SHELLSTEAD_SESSION_ID" --name watcher --command 'make watch' --no-select
```

Use `tree` to obtain the companion's primary pane token. For fast synchronous 1:1 Q&A with an agent that has lifecycle hooks, prefer `send_and_read` with `status: "completed"` and `paneID`.

For queued async coordination, deliver a message with `msg.send`, targeting the recipient session and passing `paneID` and `text` (include `fromSession` and `fromPane` when the recipient needs to reply). Block for the next message with `msg.wait` (`timeoutMs`, `limit`, `ack`, `replyTo`) instead of polling `msg.read`; it returns the moment a matching message arrives, and `replyTo` correlates a reply with its request. Announce to many peers in one call with `msg.broadcast` rather than an N-iteration `msg.send` loop.

Read-then-ack: call `msg.read` without `ack` and capture the text, then acknowledge handled IDs with `msg.ack` (or re-read with `"ack": true`). Consuming in the same call as reading is faster but loses the text if the process dies in between. To see which panes owe you attention, read the per-pane `unreadMessages` field from one `tree` poll.

Unsandboxed shells can skip raw `rpc` invocations: `shellsteadctl msg send|read|broadcast` fills the target and endpoint from the environment (`SHELLSTEAD_SESSION_ID`, `SHELLSTEAD_SOCKET`, `SHELLSTEAD_TOKEN_FILE`).

```sh
shellsteadctl msg send --text 'ready for review'
shellsteadctl msg read
shellsteadctl msg broadcast --text 'checkpoint in 5 minutes'
```

Type into a peer PTY only deliberately: pass `bracketed: true` for multi-line text so it lands as one paste, and `guardActive: true` so `session.type` fails with `pane_busy` instead of interrupting a pane whose status is `active`. In mixed-agent swarms (OpenCode, Mistral Vibe, Antigravity, Claude Code, Codex, Pi, or other MCP/TUI workers), pair guarded `session.type` (or `send_and_read`) to trigger idle workers with MCP `msg.send`/`msg.read`/`msg.wait`/`msg.broadcast` for structured replies; this keeps sandboxed agents working without `BypassSandbox` and does not depend on per-agent wake hooks.

Scroll a pane programmatically with `shellstead.scroll` and signed `rows` (negative = up); it works on exited panes too. Do not call `shellstead.wheel` from agents: it is a GUI-internal command (gated by the `semantic-wheel` capability) that the daemon routes through Ghostty's mouse/arrow encoders using live terminal modes.

To wait for an agent with lifecycle hooks, call `session.wait` with its session ID, optional `pane` or `paneID`, desired `status`, and `timeoutMs` (or use MCP `send_and_read` with `status: "completed"` and `paneID`). A disconnect removes only the waiter. Keep the parent and its companions together when moving them to another workspace.

For user choices, call `pick.open` with `items: [{"id":"yes","label":"Continue"},{"id":"no","label":"Cancel"}]` and `block: true`. For text, use `ask.open` with `input: "line"`, a title, buttons, and `block: true`. Both require an attached GUI. Treat cancelled/escaped results as cancellation, and read the returned choice rather than assuming the first button was selected.

Use a command overlay for a temporary interactive program. A closed overlay stops its own process; the original shell remains alive underneath.
