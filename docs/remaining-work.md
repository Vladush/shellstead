# What remains

Reviewed 2026-11-08 against prototype 0.4.1 and its local Linux package.
Milestones 1–4 have working implementations, but their original release-level goals
are not fully met. The largest remaining gap is **100% shellstead CLI/wire parity**;
the implementation deliberately documents a smaller supported surface.

## Milestone assessment

| Milestone | Implemented | Still required |
|---|---|---|
| 1 — engine and IPC | Real Ghostty VT; forkpty/ConPTY implementations; CLI; AF_UNIX and authenticated loopback TCP; event cursors; real-shell integration | Native Windows/macOS execution, native AF_UNIX tests in an unrestricted runner, full upstream differential tests, sustained PTY stress |
| 2 — terminal and sidebar | Qt Quick/QRhi glyph atlas; damaged-row updates; workspace/session/companion sidebar; four status states; view-only dashboard | IME preedit, terminal mouse protocols, accessibility, hyperlinks, richer glyph/style support, hardware performance evidence |
| 3 — surfaces and interaction | One split per session, retained scratch/Quick, separate process overlays, promise-backed pick/ask, disconnect cancellation, native hotkey code | Wayland global shortcut, native hotkey/focus/HiDPI validation, advanced upstream overlay/dialog semantics, launch/wait edge cases |
| 4 — hooks and persistence | Four hook adapters and installer; daemon-owned PTYs/VT; live GUI reconnect; fresh-shell and startup-command layout restore | Real agent-version tests, installer recovery/uninstall, daemon lifecycle policy, layout migration and failure recovery; no live restore after daemon death |

"Implemented" describes code and covered paths, not proof that every platform or
edge case works. [The validation record](validation.md) separates those claims.

## Release gates

Priorities reflect the stated goal: a dependable terminal on Windows 11, Linux and
macOS with full upstream compatibility. P0 gates that goal; P1 covers product and
operational readiness. These are engineering priorities, not invented completion
percentages or time estimates.

| ID | Priority | Work and concrete acceptance condition | Main source / current evidence |
|---|---|---|---|
| R01 | P0 | Pin an upstream compatibility target; inventory every command, flag, response, event and exit code. Run original upstream clients and independent fixtures against both servers, normalizing only volatile IDs/times. Every mismatch must be fixed or explicitly excluded from a revised product contract. | [Compatibility](compatibility.md); [CLI](../src/shellsteadctl_main.cpp); [extended CLI](../src/cli_extended.cpp); 13 wire fixtures are a subset |
| R02 | P0 | Build and execute on native Windows 11 with MSVC and the matching Qt SDK. Test continuous ConPTY output during resize/close, Unicode argv/environment, descendant cleanup, AF_UNIX ownership/ACLs, Direct3D and global shortcut focus. Repeatable logs and no deadlocks or orphan processes are required. | [Windows PTY](../src/pty_windows.cpp); cross-compilation/linking passed, native runtime not run |
| R03 | P0 | Build and execute on macOS with a matching Qt SDK. Exercise forkpty, Metal, Carbon shortcut registration/collision, keyboard modifiers, IME and multi-monitor scale changes. Record actual architecture/OS/toolchain and test results. | [POSIX PTY](../src/pty_posix.cpp); [hotkeys](../src/gui/hotkey.cpp); native macOS not run |
| R04 | P0 | Execute Linux AF_UNIX tests and real-desktop input/render checks on Debian/Ubuntu; retain reproducible source builds as an equally supported delivery path. Verify X11 and Wayland behavior separately. | Linux TCP-only suites and software Vulkan GUI passed; native AF_UNIX and physical desktop tests remain |
| R05 | P0 | Close the documented terminal-interaction gaps: IME preedit, mouse tracking/reporting, accessibility text, hyperlinks and necessary VT styles/Unicode behavior. Define terminal-app fixtures and demonstrate usable editors/TUIs on each OS. | [Terminal item](../src/gui/terminal_item.cpp); [renderer](../src/gui/terminal_renderer.cpp); basic committed IME, keyboard and selection exist |
| R06 | P1 | Validate each supported Claude Code/Codex/Pi/OpenCode version with real runs, permissions, cancellation, nested agents and session ownership. Record supported version ranges and ensure unrelated sessions never change status. | [Hooks](hooks.md); fixture and real emitter→CLI→daemon checks passed; actual agents not run |
| R07 | P1 | Measure idle, heavy-output and many-pane workloads on real GPUs at 60/120 Hz. Record input-to-presentation latency, frame time, CPU/GPU usage, memory and ordinary control latency while jobs wait. Set performance budgets from those measurements. | 120 Hz is a capture target only; JSON snapshots, global model lock and atlas exhaustion need measurement |
| R08 | P1 | Implement and test the Wayland global-shortcut portal; validate focus restoration and collision behavior for Win32/Carbon/X11. Clarify one global shortcut owner when several GUI processes/windows exist. | [GlobalHotkey](../src/gui/hotkey.cpp); Wayland currently has focused-app shortcut only |
| R09 | P1 | Exercise failure/lifecycle recovery: daemon crash, stale readiness/token, concurrent launch, malformed/truncated layout, lost viewer, child exit and shutdown under blocked I/O. Add layout schema migration and define startup/service behavior. Acceptance must distinguish daemon survival from fresh-shell recovery. | [Mux](../src/mux.cpp); [launcher](../src/gui/main.cpp); modes 1–3 tested on the covered Linux path |
| R10 | P1 | Define terminal settings/font/color behavior and complete GUI usability: selection gestures, clipboard behavior, clear error recovery, window focus and complete human-readable CLI output/help. | Basic UI works; one split and one companion level are intentional current limits |
| R11 | P1 | Produce deployable Windows, macOS and Linux packages with Qt/plugin deployment, dependency notices, reproducible build instructions and upgrade/uninstall tests. Add signing/notarization where appropriate. | Linux amd64 .deb now includes private Qt, X11/Wayland plugins, desktop/icon/AppStream metadata and notices; extracted-package launch/reconnect passed. Actual Kubuntu/Discover install, upgrade and remove are unverified. Windows/macOS bundles remain open. See [installation](installation-linux.md) |
| R12 | P1 | Run prolonged churn and concurrency tests with sanitizers and resource tracking; check threads, processes, descriptors/handles, memory, job retention, slow clients and frame-size limits. | ASan/UBSan passed 5/5 with leak detection disabled; LeakSanitizer and ThreadSanitizer not run |

## Compatibility work in more detail

The original flattened starter envelopes and guessed Ghostty functions were
corrected during implementation. Do not reintroduce them while extending the host.

- Keep the pinned ordinary request shape {cmd,target?,args?} and response shape
  {ok,result?,error?}. Event cursors pair a run UUID with the last scanned sequence.
- Complete the command/option catalog rather than treating a successful base
  command as proof that every supplied optional argument was honored. Optional
  wire arguments are not yet uniformly rejected when unsupported.
- Implement or explicitly renegotiate upstream remote-overlay streaming/handshake,
  HTML/HUD overlays and the full picker/prompt choice/style/follow semantics.
  The current second shellstead.wait RPC is a project extension.
- Check target parsing, default windows/workspaces, status/notification behavior,
  lifecycle events, human tree formatting, root help and failure exit codes.
  The four-state status model is not upstream's complete automatic status system.
- Decide whether "100%" means one pinned upstream revision or rolling compatibility;
  run a versioned conformance suite before making that claim.
- Treat WSL/container reachability as a tested deployment matrix. Loopback TCP plus
  a token does not establish transparent reachability from every guest network.

## Source-level concerns identified by this review

These are concrete follow-up candidates; this documentation pass does not silently
change terminal behavior.

| Concern | Why it matters | Next verification or correction |
|---|---|---|
| One model mutex covers dispatch/tick, process spawn/stop, frame extraction and layout I/O | A slow process or filesystem operation can stall unrelated clients despite eight socket workers | Measure contention and move blocking lifecycle/I/O work outside the model critical section with explicit ownership transitions |
| GUI uses JSON command and snapshot RPCs, frequently including tree metadata | Serialization and connection overhead can dominate large/multiple panes | Profile before choosing retained connections, binary frames or shared memory; preserve the ordinary compatibility endpoint |
| Glyph atlas has finite capacity and a replacement-glyph fallback | A long Unicode-heavy session can lose glyph fidelity; cache policy is not production-grade | Add deterministic atlas-capacity coverage and a tested eviction/rebuild or multi-atlas policy |
| Bridge retains frame caches by pane ID | High session churn can leave unused GUI cache entries | Measure churn, retire caches when pane ownership disappears, and verify reattachment still gets a full frame |
| Open and blocking wait are separate RPCs | A caller dying between them has not yet attached socket cancellation | Define an explicit ownership/TTL policy without changing intentional nonblocking jobs |
| GUI startup reads readiness/token state and binds to a logical window | Corrupt/stale state and restarted daemon IDs need predictable recovery | Cover malformed readiness, token rotation, daemon restart during a GUI session and simultaneous launch |
| Multiple GUI processes register the same global key | One process may win registration; Quick presentation depends on its window | Define routing/ownership and test all window combinations on native desktops |
| Loaded layout limits and UI state are incomplete | Stored selection, status, Quick, overlays and scrollback are not restored; imported layout validation differs from creation checks | Harden versioned layout validation, enforce consistent limits, and explicitly list persisted versus live-only state |
| Installer writes files atomically one by one | A multi-file failure is not a transaction and there is no automatic uninstall | Add rollback/removal that preserves unrelated user configuration and test interrupted upgrades |

No process can be live-restored after reboot by this daemon design. A future
"restart recovery" feature should promise fresh shells/commands or an explicit
checkpoint mechanism, not imply that disk layout JSON contains process memory.

## Recommended execution order

1. Establish the exact compatibility inventory and native build/runtime matrix
   (R01–R04). They expose architectural mismatches before more UI surface is added.
2. Fix terminal interaction and lifecycle correctness (R05, R08–R09), preserving the
   existing ownership and independent-reader invariants.
3. Validate real agents and measure workloads (R06–R07); use measurements to choose
   concurrency/transport changes.
4. Finish usability, packages, upgrade behavior and sustained resource checks
   (R10–R12), then update the release claim from measured evidence.

## Documentation and repository work completed in this pass

- Local Git baseline containing all previous code, tests, hooks, shaders and CI.
- All four C4 levels and supporting landscape/dynamic/deployment views.
- 32 Mermaid diagram sources with rendered SVGs and an offline HTML atlas.
- Explicit class ownership, thread/lock boundaries, event cursors, job cancellation,
  surface selection, restore semantics, input/render paths and deployment limits.
- Decision records, this release-gap assessment, and portable repository handoff.
