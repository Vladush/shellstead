# Shellstead workflows

Create a build watcher as a companion of the current explicit session:

```sh
shellsteadctl session companion new --target "$SHELLSTEAD_SESSION_ID" --name watcher --command 'make watch' --no-select
```

Use `tree` to obtain the companion's primary pane token. For fast synchronous 1:1 Q&A with an agent that has lifecycle hooks, prefer `send_and_read` with `status: "completed"` and `paneID`. For queued async coordination, deliver a message with `msg.send`, targeting the recipient session and passing `paneID` and `text` (include `fromSession` and `fromPane` when the recipient needs to reply); read and acknowledge in one call with `msg.read` (`"ack": true`), or read with `msg.read` and pass handled IDs to `msg.ack`.

To wait for an agent with lifecycle hooks, call `session.wait` with its session ID, optional `pane` or `paneID`, desired `status`, and `timeoutMs` (or use MCP `send_and_read` with `status: "completed"` and `paneID`). A disconnect removes only the waiter. Keep the parent and its companions together when moving them to another workspace.

For user choices, call `pick.open` with `items: [{"id":"yes","label":"Continue"},{"id":"no","label":"Cancel"}]` and `block: true`. For text, use `ask.open` with `input: "line"`, a title, buttons, and `block: true`. Both require an attached GUI. Treat cancelled/escaped results as cancellation, and read the returned choice rather than assuming the first button was selected.

Use a command overlay for a temporary interactive program. A closed overlay stops its own process; the original shell remains alive underneath.
