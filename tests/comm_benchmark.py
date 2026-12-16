"""Quantify inter-agent communication propositions before/after the comms overhaul.

Runs the same scenario suite against two daemon/CLI pairs (current and baseline)
and records latency, RPC counts, success rates and availability. Features the
baseline lacks are reported as n/a instead of failing, so the suite always
completes on both binaries. No terminal data or message text is saved beyond
synthetic bench markers.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import platform
import statistics
import subprocess
import tempfile
import threading
import time

from mux_integration import Host


def distribution(values):
    values = sorted(values)
    return {"median_ms": statistics.median(values), "p95_ms": values[int(.95 * (len(values) - 1))], "max_ms": max(values)}


def probe(side, cmd, args=None, target=None):
    """Call RPC without asserting; returns (supported, result_or_error) using a raw round-trip."""
    try:
        with side["host"].connect(cmd, args, target) as connection:
            reply = json.loads(connection.makefile("rb").readline())
        return reply.get("ok") is True, reply.get("result", reply)
    except Exception:
        return False, {}


def timed(fn, repeat=1):
    """Wall-clock fn() repeat times; returns (last_result, seconds_list)."""
    results, times = None, []
    for _ in range(repeat):
        began = time.perf_counter()
        results = fn()
        times.append(time.perf_counter() - began)
    return results, times


def send_ok(side, target, text):
    ok, _ = probe(side, "msg.send", {"text": text, "fromSession": side["self"], "fromPane": "left"}, target)
    return ok


def drain(side, target):
    """Acknowledge every message in a session's primary pane inbox."""
    while True:
        ok, result = probe(side, "msg.read", {"ack": True, "limit": 1000}, target)
        if not ok or not result.get("messages"):
            break


def drain_all(side, targets):
    for target in targets:
        drain(side, target)


def ensure_sessions(side, count):
    if len(side["sessions"]) < count:
        for i in range(count - len(side["sessions"])):
            result = side["host"].rpc("session.new", {"name": f"bench-{side['label']}-{i}", "noSelect": True})
            side["sessions"].append(result["id"])
    return side["sessions"][:count]


def scenario_fanout(side, counts):
    """(a) N-target fan-out: msg.send loop vs msg.broadcast; wall time + RPC count."""
    out = {}
    for n in counts:
        targets = ensure_sessions(side, n)
        _, loop_times = timed(lambda: [send_ok(side, t, f"FANOUT_{n}") for t in targets], repeat=3)
        drain_all(side, targets)
        entry = {"targets": n, "rpc_count": n, "loop": distribution([1000 * t for t in loop_times]),
                 "loop_per_send": distribution([1000 * t / n for t in loop_times])}
        broadcast = None
        for shape in ({"text": f"BROADCAST_{n}", "targets": list(targets)}, {"text": f"BROADCAST_{n}"}):
            ok, payload = probe(side, "msg.broadcast", shape)
            if ok and isinstance(payload, dict) and ("count" in payload or "delivered" in payload):
                _, b_times = timed(lambda: probe(side, "msg.broadcast", shape), repeat=5)
                delivered_list = payload.get("delivered", []) if isinstance(payload.get("delivered"), list) else []
                broadcast = {"rpc_count": 1, "latency": distribution([1000 * t for t in b_times]),
                             "arg_shape": sorted(shape.keys()),
                             "delivered": len(delivered_list) or payload.get("count", 0)}
                if shape.get("targets"):
                    broadcast["hit_all_targets"] = set(shape["targets"]) <= {d.get("session") for d in delivered_list}
                break
        entry["broadcast"] = broadcast if broadcast else {"status": "n/a", "reason": "msg.broadcast unsupported"}
        if broadcast:
            delivered = sum(len(probe(side, "msg.read", {"ack": True}, t)[1].get("messages", [])) for t in targets)
            entry["broadcast_delivered"] = delivered
            drain_all(side, targets)
        out[f"n{n}"] = entry
    return out


def scenario_isolation(side, budget=1600):
    """(b) Fill one pane to cap, then measure delivery success to a healthy peer."""
    victim, peer = ensure_sessions(side, 2)
    cap, sent = None, 0
    began = time.perf_counter()
    while sent < budget:
        if not send_ok(side, victim, f"FILL_{sent}"):
            cap = sent
            break
        sent += 1
    fill_seconds = time.perf_counter() - began
    healthy = [send_ok(side, peer, f"HEALTHY_{i}") for i in range(10)]
    drain_all(side, [victim, peer])
    return {"fill_accepted": cap, "fill_throughput_msg_per_s": round(cap / max(fill_seconds, 1e-6), 1),
            "healthy_success_rate": round(sum(healthy) / len(healthy), 2),
            "note": "baseline shares a 1024-message global pool (starvation expected); improved isolates per pane (cap 256)"}


def scenario_unread(side, panes_k=5):
    """(c) Discover unread across K panes: K x msg.read polls vs 1 x tree with unreadMessages."""
    targets = ensure_sessions(side, panes_k)
    for t in targets:
        send_ok(side, t, "UNREAD_PROBE")

    def find_unread(node):
        found = []
        if isinstance(node, dict):
            for key, value in node.items():
                if key == "unreadMessages":
                    found.append(value)
                found += find_unread(value)
        elif isinstance(node, list):
            for item in node:
                found += find_unread(item)
        return found

    _, poll_times = timed(lambda: [probe(side, "msg.read", {"ack": False}, t) for t in targets], repeat=5)
    _, tree_times = timed(lambda: side["host"].rpc("tree"), repeat=5)
    _, compact_times = timed(lambda: side["host"].rpc("tree", {"compact": True}), repeat=5)
    unread = find_unread(side["host"].rpc("tree"))
    compact_unread = find_unread(side["host"].rpc("tree", {"compact": True}))
    drain_all(side, targets)
    tree_entry = {"rpc_count": 1, "tree_latency": distribution([1000 * t for t in tree_times])}
    if unread:
        tree_entry.update({"unread_field_present": True, "sample": unread[:3]})
    else:
        tree_entry.update({"status": "n/a", "reason": "tree has no unreadMessages field"})
    compact_entry = {"rpc_count": 1, "compact_tree_latency": distribution([1000 * t for t in compact_times])}
    if compact_unread:
        compact_entry.update({"unread_field_present": True, "sample": compact_unread[:3]})
    else:
        compact_entry.update({"status": "n/a", "reason": "compact tree has no unreadMessages field"})
    return {"panes": panes_k,
            "discovery_via_reads": {"rpc_count": panes_k, "latency": distribution([1000 * t for t in poll_times])},
            "discovery_via_tree": tree_entry, "discovery_via_compact_tree": compact_entry}


def scenario_wait_order(side, iterations=12, batch=10):
    """(d) msg.wait batch delivery latency, FIFO ordering, filtered msg.read."""
    target = ensure_sessions(side, 1)[0]
    delivery_totals, ordered_flags = [], []

    def waiter(results, index):
        collected = []
        while len(collected) < batch:
            connection = side["host"].connect("msg.wait", {"pane": "left", "ack": True,
                                            "limit": batch - len(collected), "timeoutMs": 5000}, target)
            with connection:
                reply = json.loads(connection.makefile("rb").readline())
                result = reply.get("result", {}) if reply.get("ok") is True else {}
                collected += result.get("messages", [])
        results[index] = collected

    for i in range(iterations):
        drain(side, target)
        results = [None]
        thread = threading.Thread(target=waiter, args=(results, 0), daemon=True)
        thread.start()
        time.sleep(0.05)  # registration head start; the retry loop absorbs any remainder
        began = time.perf_counter()
        for j in range(batch):
            send_ok(side, target, f"FIFO_{i}_{j}")
        thread.join(timeout=12)
        delivery_totals.append(1000 * (time.perf_counter() - began))
        collected = results[0] or []
        ordered_flags.append([m.get("text", "") for m in collected] == [f"FIFO_{i}_{j}" for j in range(batch)])
    filtered = {"status": "n/a", "reason": "no fromSession filter on msg.read"}
    ok, _ = probe(side, "msg.read", {"fromSession": side["self"]}, target)
    if ok:
        _, f_times = timed(lambda: probe(side, "msg.read", {"fromSession": side["self"]}, target), repeat=5)
        filtered = {"arg": "fromSession", "latency": distribution([1000 * t for t in f_times])}
    drain(side, target)
    return {"batch_delivery_total_ms": distribution(delivery_totals), "fifo_batches_ordered": sum(ordered_flags),
            "fifo_batches_total": len(ordered_flags), "filtered_read": filtered}


def _parse(text):
    try:
        return json.loads(text)
    except Exception:
        return None


def scenario_mcp(side, calls=10):
    """(e) MCP 2026-07-28 mode: content[0].text readability + tools/call latency."""
    try:
        from mcp import Client, StdioServerParameters
    except ImportError:
        return {"status": "skipped", "reason": "mcp SDK not installed"}
    import asyncio

    async def run():
        parameters = StdioServerParameters(command=side["cli_path"], args=["mcp", "--socket", side["host"].endpoint,
                                            "--token-file", str(side["host"].token_path)])
        async with Client(parameters, mode="auto") as client:
            version = client.protocol_version
            await client.list_tools()
            target = side["sessions"][0]
            latencies, sample = [], None
            for i in range(calls):
                began = time.perf_counter()
                response = await client.call_tool("shellstead_message", {"operation": "msg.send", "target": target,
                                                  "pane": "left", "fromSession": side["self"], "fromPane": "left",
                                                  "text": f"MCP_BENCH_{i}"})
                latencies.append(1000 * (time.perf_counter() - began))
                if sample is None and not response.is_error and response.content:
                    text = getattr(response.content[0], "text", "") or ""
                    body = text.split("\n", 1)[1] if "\n" in text and _parse(text) is None else text
                    parsed = _parse(body)
                    sample = {"text_len": len(text), "json_parseable": parsed is not None,
                              "has_id": bool(parsed and "id" in parsed), "has_text_field": bool(parsed and "text" in parsed)}
            drain(side, target)
            return {"protocol_version": version, "call_latency": distribution(latencies), "content_readability": sample}

    return asyncio.run(run())


def primary_pane(side, session):
    for ws in side["host"].rpc("tree")["tree"]["workspaces"]:
        for entry in ws["sessions"]:
            if entry["id"] == session:
                return entry["surfaces"][0]["paneID"]
    raise AssertionError(f"session {session} not in tree")


def scenario_pty_safety(side):
    """(f) session.type bracketed multiline integrity + guardActive rejection of an active pane."""
    target = ensure_sessions(side, 1)[0]
    pane = primary_pane(side, target)
    out = {}
    multiline = "BENCH_LINE_ONE\necho BENCH_MARKER_TWO\nBENCH_LINE_THREE\n"
    typed = False
    for shape in ({"text": multiline, "bracketedPaste": True}, {"text": multiline, "bracketed": True}, {"text": multiline}):
        ok, _ = probe(side, "session.type", shape, target)
        if ok:
            typed = True
            out["multiline_arg"] = sorted(shape.keys())
            break
    if typed:
        deadline, text = time.monotonic() + 5, ""
        while time.monotonic() < deadline:
            text = side["host"].rpc("session.text", {"paneID": pane, "lines": 40}, target).get("text", "")
            if "BENCH_MARKER_TWO" in text:
                break
            time.sleep(0.05)
        _, type_times = timed(lambda: probe(side, "session.type", {"text": "echo TICK\n"}, target), repeat=5)
        # Observation only: /bin/sh lacks readline bracketed-paste support, so integrity
        # is not asserted here; bracketed-aware shells are the functional tests' domain.
        out.update({"multiline_observation": {"marker_executed": "BENCH_MARKER_TWO" in text,
                                              "first_line_executed_as_command": "BENCH_LINE_ONE" in text and "not found" in text.lower()},
                    "type_latency": distribution([1000 * t for t in type_times])})
    else:
        out["multiline_integrity"] = {"status": "n/a", "reason": "session.type failed on all arg shapes"}
    guard = {"status": "n/a", "reason": "guardActive unsupported"}
    side["host"].rpc("session.status", {"status": "active", "paneID": pane}, target)
    for arg in ("guardActive", "guard"):
        ok, _ = probe(side, "session.type", {"text": "echo SHOULD_NOT_RUN\n", arg: True}, target)
        if ok:
            guard = {"arg": arg, "rejected_active": False, "note": "typed into an active pane without rejection"}
            break
        error = json.dumps(side["host"].rpc("session.type", {"text": "echo X\n", arg: True}, target, ok=False))
        if "busy" in error.lower():
            guard = {"arg": arg, "rejected_active": True, "error_excerpt": error[:200]}
            break
        # Invalid-argument rejection: arg name unsupported; try the next candidate.
    side["host"].rpc("session.status", {"status": "idle", "paneID": pane}, target)
    out["guard_active"] = guard
    return out


def scenario_cli(side, repeat=5):
    """(g) shellsteadctl msg send/read latency + env auto-fill vs raw rpc."""
    target = ensure_sessions(side, 1)[0]
    env_auto = {"SHELLSTEAD_SESSION_ID": target, "SHELLSTEAD_TOKEN_FILE": str(side["host"].token_path)}
    out = {}

    def run_cli(args, env):
        began = time.perf_counter()
        proc = subprocess.run([side["cli_path"], *args, *side["host"].auth, "--json"], env={**env},
                              capture_output=True, text=True, timeout=15)
        return proc, 1000 * (time.perf_counter() - began)

    raw_times, proc = [], None
    for _ in range(repeat):
        proc, ms = run_cli(["rpc", "msg.send", "--target", target, "--args",
                            json.dumps({"text": "CLI_RAW", "fromSession": side["self"], "fromPane": "left"})], {})
        raw_times.append(ms)
    out["raw_rpc"] = {"latency": distribution(raw_times), "argv_words": 7, "ok": proc.returncode == 0}
    send_times, read_times, delivered_any, working_style, last = [], [], False, None, None
    for style, args in (("positional", ["msg", "send", "CLI_SUBCOMMAND"]), ("flag", ["msg", "send", "--text", "CLI_SUBCOMMAND"])):
        style_times, style_delivered = [], False
        for _ in range(repeat):
            last, ms = run_cli(args, env_auto)
            style_times.append(ms)
        pending = side["host"].rpc("msg.read", {"ack": True}, target).get("messages", [])
        style_delivered = any(m.get("text") == "CLI_SUBCOMMAND" for m in pending)
        if style_delivered and not delivered_any:
            delivered_any, working_style, send_times = True, style, style_times
    if delivered_any:
        for _ in range(repeat):
            _, ms_r = run_cli(["msg", "read"], env_auto)
            read_times.append(ms_r)
        out["msg_subcommand"] = {"style": working_style, "latency_send": distribution(send_times),
                                 "latency_read": distribution(read_times), "argv_words": 4 if working_style == "positional" else 6,
                                 "env_autofill": "target from SHELLSTEAD_SESSION_ID", "argv_reduction_vs_rpc": "7 -> 4/6",
                                 "delivered_to_env_session": True}
        drain(side, target)
    else:
        out["msg_subcommand"] = {"status": "n/a", "reason": "shellsteadctl msg subcommands did not deliver",
                                 "last_returncode": last.returncode if last else None,
                                 "last_stderr": (last.stderr or "")[:200] if last else None}
    return out


def measure_side(label, daemon, cli, counts):
    side = {"label": label, "sessions": [], "cli_path": str(Path(cli).resolve())}
    with tempfile.TemporaryDirectory(prefix=f"shellstead-comm-bench-{label}-") as directory:
        host = Host(daemon, cli, directory, False)
        side["host"] = host
        try:
            side["self"] = host.sessions()[0]["id"]
            return {
                "version_capabilities": host.rpc("version").get("capabilities", []),
                "fanout": scenario_fanout(side, counts),
                "inbox_isolation": scenario_isolation(side),
                "unread_discovery": scenario_unread(side),
                "wait_order_filter": scenario_wait_order(side),
                "mcp_2026": scenario_mcp(side),
                "pty_safety": scenario_pty_safety(side),
                "cli_ergonomics": scenario_cli(side),
            }
        finally:
            host.stop()


def summarize(name, current, baseline):
    def state(entry):
        if not isinstance(entry, dict):
            return "?"
        if entry.get("status") in ("n/a", "skipped"):
            return entry.get("status")
        return "ok" if any(isinstance(v, dict) and v.get("status") != "n/a" for v in entry.values()) or "latency" in json.dumps(entry) else "ok"

    return f"{name}: current={state(current)} baseline={state(baseline)}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--daemon", required=True)
    parser.add_argument("--cli", required=True)
    parser.add_argument("--baseline-daemon", required=True)
    parser.add_argument("--baseline-cli", required=True)
    parser.add_argument("--json-out", type=Path, required=True)
    parser.add_argument("--max-targets", type=int, default=30, help="largest fan-out N (5/15/30 by default)")
    options = parser.parse_args()
    counts = sorted({5, 15, options.max_targets})
    result = {"recorded_at": datetime.now(timezone.utc).isoformat(), "platform": platform.platform(),
              "daemon_sha256": hashlib.sha256(Path(options.daemon).read_bytes()).hexdigest(),
              "baseline_daemon_sha256": hashlib.sha256(Path(options.baseline_daemon).read_bytes()).hexdigest(),
              "test_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              "method": "Same scenarios against current and baseline daemon/CLI pairs in isolated temp hosts over unix sockets. "
                        "Latency includes socket connect, request/reply and JSON parsing; CLI latencies include process spawn. "
                        "Features the baseline lacks are probed and reported n/a. Fan-out N=5/15/30; batch delivery totals "
                        "cover first send to full-batch acknowledgement via blocking msg.wait; synthetic messages are drained "
                        "after each scenario.",
              "counts": counts}
    for label, daemon, cli in (("current", options.daemon, options.cli), ("baseline", options.baseline_daemon, options.baseline_cli)):
        began = time.perf_counter()
        result[label] = measure_side(label, daemon, cli, counts)
        result[label]["wall_seconds"] = round(time.perf_counter() - began, 1)
    options.json_out.write_text(json.dumps(result, indent=2, sort_keys=True))
    for name in ("fanout", "inbox_isolation", "unread_discovery", "wait_order_filter", "mcp_2026", "pty_safety", "cli_ergonomics"):
        print(summarize(name, result["current"].get(name), result["baseline"].get(name)))
    print(f"wrote {options.json_out}")


if __name__ == "__main__":
    main()
