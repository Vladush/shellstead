# Shellstead 0.5.0 — rename and migration

Shellstead is the new name of AgTerm-X. This release preserves the C++23, Qt,
Ghostty and detached-daemon architecture and the pinned upstream agterm contract.
It does not claim additional upstream parity or native-platform validation.

| Surface | Primary name | Compatibility |
|---|---|---|
| GUI | `shellstead` | `agterm`, `agterm-x` aliases |
| Control | `shellsteadctl` | `agtermctl`, `agterm-xctl` aliases |
| Daemon / M1 test host | `shellstead-muxd`, `shellstead-headless` | Legacy names in source builds and CMake installs |
| Build flags | `SHELLSTEAD_BUILD_GUI`, `SHELLSTEAD_TEST_TCP_ONLY` | Old `AGTERM_*` flags accepted when the new flag is unset |
| Environment | `SHELLSTEAD_*` | Legacy `AGTERM_*` accepted; children receive both |
| C++ / QML | `shellstead` namespace and include directory; `Shellstead` QML module | Source consumers must rebuild and update imports |
| Desktop identity | `local.shellstead.Shellstead` | New menu entry and home/terminal icon |
| Debian package | `shellstead` | Replaces/conflicts with the old `agterm-x` package |

The local repository keeps its four original commits. The rename is a new commit;
history and authorship are not rewritten. No external remote is configured.

## Existing sessions and layout

The new package defaults to `${XDG_STATE_HOME:-$HOME/.local/state}/shellstead`.
It does not move the old `agterm-x` directory, kill daemons, or enable a service.
Close/save work and stop the old daemon before replacing its package when convenient:

```sh
agtermctl daemon stop
sudo apt install ./shellstead_0.5.0-1_amd64.deb
```

Stopping a daemon ends its live processes. Layout restore starts fresh shells;
it cannot recover shell variables or jobs from a stopped daemon. To reuse the old
layout location, explicitly choose its original endpoint when launching:

```sh
shellstead --socket "${XDG_STATE_HOME:-$HOME/.local/state}/agterm-x/agterm.sock"
```

This also selects the existing adjacent layout file. Control it using the same
`--socket` argument or `AGTERM_STATE_DIR` pointing to that old directory. A legacy
state directory retains the `agterm.sock` filename; `SHELLSTEAD_STATE_DIR` uses
`shellstead.sock`. Explicit `--socket` wins, followed by the new socket/state
variables, then the old socket/state variables, then the OS default.

The daemon accepts both `shellstead.*` and `agterm-x.*` extension RPCs. Clients
retain the established `agterm-x.*` wire spelling to remain usable with existing
daemons. For a legacy TCP daemon, explicitly provide its old token file as well.
Ordinary command envelopes and persisted layout schema are unchanged.

## Agent hooks

Installing the package does not touch agent settings. To update hooks deliberately:

```sh
python3 /usr/share/shellstead/scripts/install_hooks.py \
  --agent all --cli /usr/bin/shellsteadctl --dry-run
python3 /usr/share/shellstead/scripts/install_hooks.py \
  --agent all --cli /usr/bin/shellsteadctl
```

The installer removes the old managed Codex block and replaces matching generated
Claude entries. It backs up and retires legacy Pi/OpenCode adapters only when their
import identifies the old managed reporter; an unrecognized file stops migration
before writes. New adapters live under Shellstead paths. Unrelated hooks and
settings are preserved. As before, multi-file installation is not transactional.

Both old and new environment families work with the updated emitter. The old
support directory and backups remain available; no system-wide cleanup is performed.

## Validation boundaries

See [the validation record](validation.md) for the checks performed on this release.
Native Kubuntu/Discover package transactions, Wayland, physical GPUs, Windows and
macOS still require validation on those systems. The older handover retains its
historical 0.4.1 evidence; this document and the 0.5.0 validation entry supersede
its names, paths, package version and continuation status.
