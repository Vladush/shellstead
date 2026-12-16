# Troubleshooting

- **Wrong status row:** compare `SHELLSTEAD_SESSION_ID` and `SHELLSTEAD_PANE_ID` with `tree`. Use explicit IDs and clear inherited identity before starting detached daemons.
- **Endpoint unavailable:** `SHELLSTEAD_SOCKET` overrides the platform default. Check that the intended daemon is running. A TCP endpoint must use its matching private `SHELLSTEAD_TOKEN_FILE`; the CLI reads it automatically.
- **Unknown argument:** run `shellsteadctl commands --json` or read the generated reference for the actual supported schema. Unsupported options are errors, even if another version supported them.
- **Modal fails:** attach a GUI to the target window. Disconnecting a blocking caller or losing the last presentation client cancels the modal.
- **`message capacity reached`:** the pane inbox is full; acknowledge handled messages (`msg.read` with `"ack": true`, or `msg.ack` by ID) to free space. Current builds cap each pane's inbox separately (256), so one undrained pane cannot starve other panes; older daemons shared one 1024-message pool across all panes and could. Blocking `msg.wait` calls also count against a global waiter limit — prefer fewer, longer waits.
- **Lost or duplicated messages:** re-read without `ack` to inspect what is pending, then acknowledge by ID. `msg.read` with `"ack": true` consumes in the same call; capture the text first when the content matters.
- **Typed into a busy pane or split a paste:** `session.type` with `guardActive: true` rejects with `pane_busy` while the target status is `active`; retry after it settles. Multi-line input belongs in `bracketed: true` so it arrives as one paste instead of one Enter per line.
- **Wheel does not scroll viewport in a TUI:** the application has mouse tracking (1000/1002/1003) or alternate scroll (1007) enabled, so the GUI routes wheel gestures to the app. Hold Shift+wheel in the GUI to force primary-screen viewport scrolling (alternate screens have no scrollback); programmatically use `shellstead.scroll` for primary-screen viewport scrolling.
- **`pane_unavailable` on input:** the pane exited. `shellstead.scroll` still scrolls the retained buffer and `session.text` reads pre-exit output, but key/paste and app-routed wheel are rejected.
- **Event cursor error:** retain both `run` and `next` from `events.read`; send `after` as a decimal string. A daemon restart changes `run`; an expired cursor requires a fresh snapshot.
- **Skill update preserved a file:** the agent installer leaves edited skill files intact. Compare that file with the packaged skill before replacing it deliberately.

The packaged `shellsteadctl agent install --agent all` provisions skills and hooks plus MCP registrations where supported. Pi uses its extension and direct CLI; no native Pi MCP setting is assumed. Agent application versions still need native integration validation.
