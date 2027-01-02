# Agent status hooks

The built-in `shellsteadctl agent install --agent all` provisions packaged skills,
status adapters and supported MCP registrations. The Python entry point remains
`scripts/install_hooks.py --agent all --mcp --cli ABSOLUTE_PATH` (Python 3.11+).
The CLI and Python executable paths are saved in a private adapter config. An optional
`--root` selects a different home directory; environment-specific agent config roots
must be mapped explicitly through that option. The installer does not search for or
modify arbitrary project-local agent configs.

| Agent | Installed location below `--root` | Mapping |
|---|---|---|
| Antigravity | `.gemini/config/hooks.json`, `.gemini/config/skills/shellstead/`, `.gemini/config/mcp_config.json` and `.gemini/antigravity/mcp_config.json` | SessionStart idle; PreInvocation/PreToolUse/PostToolUse active (auto-allowing Shellstead MCP calls); Stop completed; packaged skill and C++ stdio MCP |
| Claude Code | `.claude/settings.json` | SessionStart/End idle; prompt/tool activity active; PermissionRequest and permission notifications blocked; Stop completed |
| Codex CLI | `.codex/config.toml` | Inline lifecycle hooks; features.hooks enabled; start/end idle, prompt/tool active, permission blocked, stop completed |
| Pi | `.pi/agent/extensions/shellstead-status.ts` | agent_start active; agent_settled completed; ui_prompt_start blocked; ui_prompt_end resumes previous activity; shutdown idle |
| OpenCode current TUI | `.config/opencode/shellstead-status/` and `cli.json` | Selected session family; execution boundaries active/completed/blocked; permission and form waits blocked |
| OpenCode v1 option | `.config/opencode/plugins/shellstead-status.js` | Legacy session.status / permission / question events; server must be launched within the terminal |

Skills are copied to the selected agents' skill folders, including the generated
reference, cookbook and troubleshooting guide. A hash manifest preserves user edits.
Claude MCP registration lives in `.claude.json`, Codex uses `mcp_servers.shellstead`
in TOML, and Antigravity uses `mcp_config.json`. Pi uses its extension and direct CLI;
the installer does not assume a native Pi MCP configuration format.

Because the bundled stdio MCP server (`shellsteadctl mcp --profile compact --compact-replies`)
connects to `shellstead-muxd` outside the agent's shell sandbox, sandboxed agents such as
Antigravity can inspect trees, exchange pane inbox messages, and dispatch commands without
enabling `BypassSandbox` or fighting shell quoting. Workers that do not have a built-in
status-hook installer entry—such as Mistral Vibe or other MCP-capable and TUI-based coding
agents—can still join Shellstead swarms by registering the stdio MCP server for structured
messaging (`msg.send`, `msg.read`, `msg.wait`, `msg.broadcast`) and receiving prompts via
guarded `session.type` (`bracketed: true`, `guardActive: true`) or `send_and_read`.
IDE/GUI agents running outside a terminal pane can join via `--external-peer` under the
daemon's read/messaging allowlist (no PTY input or daemon lifecycle commands), and spawned
panes authenticate fail-closed with `SHELLSTEAD_PANE_TOKEN_FILE`. See
[multi-agent-workflows.md](multi-agent-workflows.md) for details, HITL prompts, and remote
or gateway-pane setups.

Shared helpers live in `.config/shellstead/hooks/`. Python invokes `shellsteadctl` with an
argument vector and no shell, inherits SHELLSTEAD socket/token resolution, and returns
success even if the terminal has closed. Node adapters serialize reports so slow
spawns cannot reorder status. No hook uploads data or logs agent prompts.

The installer parses all configurations before writing, preserves unrelated hooks,
keeps original restrictive file modes, creates timestamped backups and atomically
replaces each changed file. Repeating the same installation changes zero files.
`--dry-run` reports destinations without writing. Unusual inline TOML feature-table
layouts are rejected with a precise instruction instead of being rewritten. There
is no multi-file transaction: a filesystem failure during installation may leave a
partial installation; backups remain available. Remove only the generated entries
or restore a backup to uninstall. Switching OpenCode generations requires removing
the previous generated adapter/config entry to avoid duplicate reports.

Claude uses the documented command **exec form** (`command` plus `args`) to preserve
spaces and Unicode on every OS; this requires a release supporting that form.
Codex uses shell-quoted command hooks with a PowerShell `commandWindows` override.
Antigravity uses `.gemini/config/hooks.json` under the `shellstead` key, invoking
`emit.py --shellstead-hook STATE --antigravity`, which reads the hook event payload
from stdin, updates the pane status, and prints the required JSON response on stdout
(returning `{"decision": "allow"}` for `Stop` and for `PreToolUse` calls targeting the
`shellstead` MCP server so MCP calls do not block on interactive permission prompts,
`{"decision": "ask"}` for other MCP servers, and `{}` for `SessionStart`,
`PreInvocation`, and `PostToolUse`).
Current Pi imports `@earendil-works/pi-coding-agent` and uses `agent_settled`, which
waits for retries and queued continuations; old Pi releases may lack these events.
The OpenCode default is a TUI plugin using `data.listen` and `ui.router.current()`;
it retains the local terminal's environment when connected to a shared server.
It initializes settled state from cached metadata; attaching mid-execution can remain
idle until the next execution/permission event. The optional v1 adapter cannot safely
associate a remote/shared server with a local pane.

Tests execute generated Antigravity, Claude, and Codex hooks through a real CLI/daemon
and run Pi and OpenCode event fixtures under Node. Native Windows shell quoting and
live-agent version compatibility across releases still need validation. Status reflects
hook events; it is not a guarantee that a permission prompt is awaiting a human or that
an entire parent agent tree has finished.

Primary API references checked 2026-11-07:

* [Claude Code hook exec form and lifecycle](https://code.claude.com/docs/en/hooks)
* [Codex configuration reference](https://learn.chatgpt.com/docs/config-file/config-reference)
* [Pi extensions](https://github.com/earendil-works/pi/blob/main/packages/coding-agent/docs/extensions.md)
* [OpenCode TUI plugin API](https://opencode.ai/docs/build/plugins/cli)
* [OpenCode plugin loading](https://opencode.ai/docs/build/plugins)

No third-party hook implementation is bundled. The adapters provide a lightweight,
deterministic lifecycle status mapping for each agent.
