# Troubleshooting

- **Wrong status row:** compare `SHELLSTEAD_SESSION_ID` and `SHELLSTEAD_PANE_ID` with `tree`. Use explicit IDs and clear inherited identity before starting detached daemons.
- **Endpoint unavailable:** `SHELLSTEAD_SOCKET` overrides the platform default. Check that the intended daemon is running. A TCP endpoint must use its matching private `SHELLSTEAD_TOKEN_FILE`; the CLI reads it automatically.
- **Unknown argument:** run `shellsteadctl commands --json` or read the generated reference for the actual supported schema. Unsupported options are errors, even if another version supported them.
- **Modal fails:** attach a GUI to the target window. Disconnecting a blocking caller or losing the last presentation client cancels the modal.
- **Event cursor error:** retain both `run` and `next` from `events.read`; send `after` as a decimal string. A daemon restart changes `run`; an expired cursor requires a fresh snapshot.
- **Skill update preserved a file:** the agent installer leaves edited skill files intact. Compare that file with the packaged skill before replacing it deliberately.

The packaged `shellsteadctl agent install --agent all` provisions skills and hooks plus MCP registrations where supported. Pi uses its extension and direct CLI; no native Pi MCP setting is assumed. Agent application versions still need native integration validation.
