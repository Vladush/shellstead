# Multi-agent and remote workflows

Shellstead handles the local execution, supervision, and coordination layer for coding agents: detached PTYs owned by `shellstead-muxd`, per-pane inboxes with blocking waits, guarded PTY dispatch, per-pane token identity, and native human-in-the-loop (HITL) dialogs. Everything runs locally over `AF_UNIX` or token-authenticated loopback TCP with no external account or hosted control plane.

What Shellstead intentionally does not do: it is not a hosted registry, does not include a cross-user NAT relay, and restores workspace layouts and startup commands rather than serializing or resuming agent conversation transcripts. When you need cross-user messaging or portable transcripts, pair it with a dedicated mesh tool using the gateway-pane pattern below.

## External peers (IDE and GUI agents)

Agents do not have to run inside a Shellstead terminal pane to participate. IDE and GUI clients (such as Antigravity, Cursor, or Claude Desktop) and standalone bridge processes can connect to `shellstead-muxd` as leased external peers (`ext:<uuid>`):

```sh
shellsteadctl mcp --profile compact --compact-replies --external-peer
```

Or via environment variables:

```sh
SHELLSTEAD_EXTERNAL_PEER=1 SHELLSTEAD_EXTERNAL_NAME=cursor shellsteadctl mcp --profile compact --compact-replies
```

Runtime behavior:

- **Lease and heartbeats:** `mcp` joins with a bounded lease (default 60s TTL, automatic background heartbeat) and leaves cleanly on exit. Up to 64 external peers can be active at once.
- **Isolated inbox quotas:** 64 messages / 1 MiB per external peer, 512 messages / 8 MiB across all external peers.
- **Command allowlist:** `shellstead-muxd` restricts external peers to `version`, `tree`, `session.list`, `events.read`, `msg.send`, `msg.broadcast`, `msg.read`, `msg.wait`, `msg.ack`, and `peer`. External peers cannot invoke `session.type`, open or close sessions, or call daemon lifecycle commands.
- **Routing boundary:** External peers message Shellstead panes and receive replies from them; direct external-to-external delivery is rejected (`external_to_external`).

### MCP server flags

| Flag | Environment variable | Purpose |
|---|---|---|
| `--profile full\|compact\|minimal` | `SHELLSTEAD_MCP_PROFILE` | Tool catalog granularity (default `full`) |
| `--compact-replies` | `SHELLSTEAD_MCP_COMPACT_REPLIES=1` | Omit duplicate `structuredContent` JSON from `content.text` |
| `--allow-raw-rpc` | `SHELLSTEAD_MCP_ALLOW_RAW_RPC=1` | Expose `raw_rpc` in `minimal` profile (startup-only; `peer` `action=join` stays blocked) |
| `--external-peer` | `SHELLSTEAD_EXTERNAL_PEER=1` | Opt in as a leased `ext:<uuid>` peer when running outside a pane (`SHELLSTEAD_EXTERNAL_NAME` sets display name) |

## Blocking waits, long-poll, and waking pull-only CLIs

Instead of sleep-polling, agents wait directly on daemon events over their connection:

- **`msg.wait`:** Blocks until a matching message arrives in the target pane inbox (or `timeoutMs` elapses, up to 24 hours). Wire alias of `msg.read` with `wait: true`. Supports `after` sequence cursors, `replyTo`, `fromSession`, `headersOnly`, and `ack`.
- **`session.wait`:** Blocks until a session or specific pane reaches `idle`, `active`, `blocked`, or `completed`. Disconnecting cancels only that waiter.
- **Long-poll (`waitMs`):** Supported on `session.text`, `events.read`, and `shellstead.snapshot` when the daemon advertises the `long-poll` capability.

For CLI/TUI agents that do not have native auto-wake hooks (for example Codex, Grok, or other terminal agents), Shellstead can still wake them locally:

- **`session.type` with `bracketed: true` and `guardActive: true`:** Wraps input as a bracketed paste and rejects the write if the target pane is already busy, avoiding clobbered prompts.
- **MCP `send_and_read`:** Combines dispatch and waiting in one call. When waiting on a target status, it resets the target pane to `idle` before typing and then waits via `session.wait` or `long-poll` revision updates.

## Per-pane identity, tokens, and rate limiting

Spawned shells receive `SHELLSTEAD_PANE_TOKEN_FILE`, pointing to an exclusive `0600` file containing an HMAC-SHA256 pane token (`stp1_`). External peers receive `ste1_` tokens kept inside the MCP process rather than exposed in tool output (`peer` `action=join` is blocked in MCP calls).

- **Revocation and generations:** Respawning a pane revokes its prior token with zero grace period (128-entry retired ring). `msg.ack` with `upTo` requires `expectedGeneration` so an old consumer cannot acknowledge messages belonging to a respawned pane.
- **Ancestry checks:** Linux/POSIX peer verification checks caller process ancestry against the owning pane's child PIDs where available.
- **Fail-closed clients:** When `SHELLSTEAD_PANE_TOKEN_FILE` is set but unreadable, `shellsteadctl` and `mcp` fail instead of silently falling back to daemon identity.
- **Rate limiting:** `shellstead-muxd` enforces a two-tier fixed 64-slot rate limiter with separate lanes for normal peer operations, failures, and heartbeats.

## Human-in-the-loop (HITL) primitives

Agents can request user input or display context directly through the attached GUI without stalling unrelated IPC requests:

- **`ask` (`ask.open`):** Blocking form/confirmation prompt with text input and button choices.
- **`pick` (`pick.open`):** Blocking fuzzy picker fed via stdin or item arguments.
- **`notify`:** Queue a desktop notification to attached GUI windows.
- **`session.hud`:** Open, update, or close a non-modal heads-up text strip on a session.
- **`overlay` (`session.overlay.open`):** Full or split overlay hosting a separate PTY process, text/markdown/image viewer, or (with `shellstead-webengine`) HTML/URL content. Closing an overlay restores the underlying pane untouched.

See [protocol.md](protocol.md) for the exact schemas for each command.

## Multi-machine and external mesh workflows

### Your own remote hosts over SSH

For laptop-to-desktop or server-to-workstation work where you control both machines, forward the remote daemon's Unix socket over SSH with no third-party server:

```sh
ssh -N -L "$HOME/.shellstead/remote.sock:$HOME/.shellstead/shellstead.sock" user@remote-host
```

Then attach `shellstead`, `shellsteadctl`, or `shellsteadctl mcp` to `--socket "$HOME/.shellstead/remote.sock"`. Transport stays end-to-end encrypted by SSH, and you keep blocking `msg.wait`, guarded wake, and HITL dialogs across hosts.

### Cross-user meshes: the gateway-pane pattern

To collaborate across different people or organizations using an external mesh tool (such as [a4sx](https://github.com/crossvault/a4sx-cli) or another federated relay), avoid wiring every local agent straight into the external mesh. Instead, run the external mesh client inside one dedicated Shellstead companion pane as a gateway cell:

- The gateway pane survives closing and reopening the GUI and shows live status in the sidebar/dashboard.
- Local agents (including pull-only CLIs and `--external-peer` IDE clients) keep using Shellstead's local `msg.wait`, `msg.broadcast`, and guarded wake.
- Before acting on or forwarding an inbound remote request to the local swarm, the gateway pane can call `shellsteadctl ask` to get explicit human approval.

For an even tighter boundary, a standalone bridge process connecting an external mesh protocol to Shellstead can run with `shellsteadctl mcp --external-peer`. Because `shellstead-muxd` enforces the external-peer command allowlist, the bridge can exchange inbox messages with local panes without gaining `session.type`, pane creation, or daemon control access.
