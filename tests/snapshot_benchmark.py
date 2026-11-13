"""Compare legacy/full and negotiated metadata on the same build; no terminal data is saved."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import socket
import statistics
import tempfile
import time

from mux_integration import Host, eventually


def distribution(values):
    values = sorted(values)
    return {"median_ms": statistics.median(values), "p95_ms": values[int(.95 * (len(values) - 1))], "max_ms": max(values)}


def scenario(options, transport, name, count, output):
    with tempfile.TemporaryDirectory(prefix="shellstead-snapshot-bench-") as directory:
        host = Host(options.daemon, options.cli, directory, transport == "tcp")
        try:
            def rpc(command, args=None, target=None):
                request = {"cmd": command, "args": args or {}, "token": host.token}
                if target is not None:
                    request["target"] = target
                if transport == "tcp":
                    connection = socket.create_connection(("127.0.0.1", host.port), timeout=5)
                else:
                    connection = socket.socket(socket.AF_UNIX); connection.settimeout(5)
                    connection.connect(str(host.root / "shellstead.sock"))
                with connection:
                    connection.sendall(json.dumps(request).encode() + b"\n")
                    with connection.makefile("rb") as stream:
                        response = json.loads(stream.readline(64 * 1024 * 1024 + 1))
                assert response["ok"], response
                return response["result"]

            capabilities = rpc("version")["capabilities"]
            assert "snapshot-metadata-cursor" in capabilities
            has_frame_runs = "snapshot-frame-runs" in capabilities
            for i in range(count - 1):
                rpc("session.new", {"name": f"benchmark-{i}", "noSelect": True})
            sessions = rpc("tree")["tree"]["workspaces"][0]["sessions"]
            panes = [session["surfaces"][0]["paneID"] for session in sessions]
            for pane in panes:
                rpc("shellstead.resize", {"cols": options.cols, "rows": options.rows}, pane)
            if output:
                assert os.name != "nt", "sustained output fixture currently requires POSIX shell"
                # The fixture owns and shuts down this PTY. Keep output active
                # through every sample, including slower or longer runs.
                rpc("session.type", {"text": "i=0; while :; do printf 'BENCH_%06d\\n' \"$i\"; i=$((i+1)); sleep 0.005; done\n"}, sessions[0]["id"])
                eventually(lambda: "BENCH_000001" in rpc("session.text", {}, sessions[0]["id"])["text"])
            modes = {}
            for mode in ("legacy", "cursor"):
                modes[mode] = {"client": rpc("shellstead.attach")["client"], "revision": 0,
                               "frames": dict.fromkeys(panes, 0), "bytes": 0, "metadata_bytes": 0,
                               "snapshot_ms": [], "control_ms": []}

            def poll(mode, measured):
                state = modes[mode]
                args = {"client": state["client"], "frames": [{"id": p, "since": r} for p, r in state["frames"].items()]}
                if mode == "cursor":
                    args["sinceRevision"] = state["revision"]
                    if has_frame_runs:
                        args["frameFormat"] = "runs"
                began = time.perf_counter(); result = rpc("shellstead.snapshot", args)
                elapsed = 1000 * (time.perf_counter() - began)
                state["revision"] = result["revision"]
                for frame in result["frames"]: state["frames"][frame["id"]] = frame["revision"]
                if measured:
                    state["snapshot_ms"].append(elapsed)
                    state["bytes"] += len(json.dumps(result, separators=(",", ":"), ensure_ascii=False).encode())
                    metadata = {key: value for key, value in result.items() if key != "frames"}
                    state["metadata_bytes"] += len(json.dumps(metadata, separators=(",", ":"), ensure_ascii=False).encode())
                    began = time.perf_counter(); rpc("version")
                    state["control_ms"].append(1000 * (time.perf_counter() - began))

            for i in range(options.polls + 5):
                began = time.perf_counter()
                # Alternate order to reduce bias from changing terminal output.
                for mode in (("legacy", "cursor") if i % 2 else ("cursor", "legacy")):
                    poll(mode, i >= 5)
                time.sleep(max(0, options.interval_ms / 1000 - (time.perf_counter() - began)))
            result = {"transport": transport, "scenario": name, "panes": count, "polls_per_mode": options.polls, "modes": {}}
            result.update(cols=options.cols, rows=options.rows, paired_poll_interval_ms=options.interval_ms)
            for mode, state in modes.items():
                result["modes"][mode] = {"result_bytes": state["bytes"], "metadata_bytes": state["metadata_bytes"],
                                         "snapshot": distribution(state["snapshot_ms"]), "version": distribution(state["control_ms"])}
            result["model_lock"] = rpc("version")["modelLock"]
            return result
        finally:
            host.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--daemon", required=True); parser.add_argument("--cli", required=True)
    parser.add_argument("--output", type=Path, required=True); parser.add_argument("--polls", type=int, default=80)
    parser.add_argument("--tcp-only", action="store_true")
    parser.add_argument("--cols", type=int, default=80); parser.add_argument("--rows", type=int, default=24)
    parser.add_argument("--interval-ms", type=float, default=0, help="Minimum spacing between alternating poll pairs")
    options = parser.parse_args()
    if options.polls < 20: parser.error("at least 20 measured polls required")
    if not 1 <= options.cols <= 512 or not 1 <= options.rows <= 256 or not 0 <= options.interval_ms <= 1000:
        parser.error("cols 1..512, rows 1..256 and interval-ms 0..1000 required")
    result = {"recorded_at": datetime.now(timezone.utc).isoformat(), "platform": platform.platform(),
              "daemon_sha256": hashlib.sha256(Path(options.daemon).read_bytes()).hexdigest(),
              "test_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              "method": "Same build, paired alternating legacy/cursor requests after five warmups per mode; serialized result bytes exclude the envelope. Latency includes socket connect, request/reply and JSON parsing. Version sampled immediately after each snapshot. Not a GPU/FPS, sustained soak or before/after binary benchmark.",
              "scenarios": []}
    for transport in (["tcp"] if options.tcp_only else ["unix", "tcp"]):
        for name, count, output in [("idle", 1, False), ("sustained-output", 1, True), ("many-pane-idle", 16, False)]:
            item = scenario(options, transport, name, count, output); result["scenarios"].append(item)
            legacy, cursor = (item["modes"][mode] for mode in ("legacy", "cursor"))
            print(f"{transport} {name}: metadata bytes {legacy['metadata_bytes']} -> {cursor['metadata_bytes']}; "
                  f"snapshot p95 {legacy['snapshot']['p95_ms']:.3f} -> {cursor['snapshot']['p95_ms']:.3f} ms; "
                  f"control p95 {legacy['version']['p95_ms']:.3f} -> {cursor['version']['p95_ms']:.3f} ms", flush=True)
    options.output.parent.mkdir(parents=True, exist_ok=True)
    options.output.write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__": main()
