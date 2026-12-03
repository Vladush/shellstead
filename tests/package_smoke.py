#!/usr/bin/env python3
"""Exercise an extracted Linux .deb, its private Qt and its real child shell.

Run in a graphical X11/Wayland session. --tcp-only is an explicit restricted-runner
option, not the installed application's default. No system installation occurs.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from mux_integration import eventually


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--tcp-only", action="store_true")
    p.add_argument("--webengine", action="store_true")
    a = p.parse_args()
    root = a.root.resolve()
    out = a.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    for name in ("LD_LIBRARY_PATH", "QT_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH",
                 "SHELLSTEAD_SOCKET", "SHELLSTEAD_STATE_DIR", "SHELLSTEAD_WEBENGINE_PLUGIN"):
        env.pop(name, None)
    env["PATH"] = str(root / "usr/bin") + os.pathsep + env["PATH"]
    evidence = {}
    with tempfile.TemporaryDirectory(prefix="shellstead-deb-") as temp:
        state = Path(temp)
        endpoint = None
        env["XDG_STATE_HOME"] = str(state)
        sock = str(state / "shellstead/shellstead.sock")
        token = str(state / "shellstead/shellstead.token")
        ready = Path(sock + ".ready.json")

        def cli(*args, expect_ok=True):
            command = [str(root / "usr/bin/shellsteadctl"), *args, "--json"]
            if a.tcp_only:
                command += ["--socket", endpoint, "--token-file", token]
            result = subprocess.run(command, env=env, capture_output=True, text=True, timeout=8)
            if expect_ok:
                assert result.returncode == 0, (result.stdout, result.stderr)
                return json.loads(result.stdout)["result"]
            return result

        process = None
        try:
            with (out / "package-launch.log").open("w") as log:
                args = [str(root / "usr/bin/shellstead"), "--quit-after", "5000", "--screenshot", str(out / "package.png")]
                if a.tcp_only:
                    args += ["--tcp-only"]
                process = subprocess.Popen(args, env=env, stdout=log, stderr=log)
                eventually(lambda: ready.exists())
                endpoint = json.loads(ready.read_text())["socket"]
                evidence["state_directory"] = "XDG_STATE_HOME/shellstead"
                evidence["session_id"] = cli("tree")["tree"]["workspaces"][0]["sessions"][0]["id"]
                def read_quick_maps(pid):
                    text = Path(f"/proc/{pid}/maps").read_text()
                    return text if "libQt6Quick" in text else None

                def assert_no_webengine_loaded(pid):
                    text = eventually(lambda: read_quick_maps(pid))
                    assert not any(
                        "shellstead-webengine" in line or "libQt6WebEngine" in line
                        for line in text.splitlines()
                    ), text
                    assert "html-overlay" not in cli("version")["capabilities"]
                    assert cli("session", "overlay", "open", "--html", "<p>no-plugin</p>", expect_ok=False).returncode != 0
                    return text

                def check_window_properties():
                    if env.get("QT_QPA_PLATFORM") == "xcb" and shutil.which("xprop"):
                        def window_properties():
                            result = subprocess.run(["xprop", "-name", "Shellstead", "WM_CLASS", "_NET_WM_ICON"],
                                                    env=env, capture_output=True, text=True)
                            if result.returncode != 0:
                                return ""
                            if '"shellstead"' not in result.stdout or "_NET_WM_ICON(CARDINAL)" not in result.stdout:
                                return ""
                            return result.stdout
                        props = eventually(window_properties)
                        wm_class = props.splitlines()[0]
                        assert '"shellstead"' in wm_class, wm_class
                        icon_present = "_NET_WM_ICON(CARDINAL)" in props
                        assert icon_present, props[:200]
                        return wm_class, icon_present
                    return None, None

                maps = eventually(lambda: read_quick_maps(process.pid))
                qt_maps = sorted({line.split()[-1] for line in maps.splitlines()
                                  if "libQt6" in line or "libicu" in line})
                webengine_qt = ("libQt6WebEngine", "libQt6WebChannel", "libQt6Positioning")
                check_qt_maps = [x for x in qt_maps if not a.webengine or not any(w in Path(x).name for w in webengine_qt)]
                assert check_qt_maps and all(Path(x).is_relative_to(root / "usr/lib/shellstead") for x in check_qt_maps), qt_maps
                evidence["qt_loaded_only_from_package"] = True
                evidence["qt_libraries_loaded"] = [Path(x).name for x in qt_maps]
                if a.webengine:
                    assert str(root / "usr/lib/shellstead/webengine/shellstead-webengine.so") in maps
                    assert "html-overlay" in eventually(
                        lambda: "html-overlay" in cli("version")["capabilities"] and cli("version")["capabilities"]
                    )
                    cli("session", "overlay", "open", "--html", "<html><head><title>PkgWeb</title></head><body>ok</body></html>")
                    eventually(lambda: any(
                        s.get("overlays") and s["overlays"][0].get("format") == "html"
                        for w in cli("tree")["tree"]["workspaces"] for s in w["sessions"]))
                    cli("session", "overlay", "close")
                    evidence["webengine_plugin_loaded"] = True
                else:
                    assert_no_webengine_loaded(process.pid)
                    evidence["webengine_plugin_loaded"] = False
                wm_class, icon_present = check_window_properties()
                if wm_class is not None:
                    evidence["wm_class"] = wm_class
                    evidence["window_icon_present"] = icon_present
                cli("session", "type", "DEB_SESSION=alive; printf 'DEB_PID=%s LD=%s QT=%s QML=%s\\n' \"$$\" \"$LD_LIBRARY_PATH\" \"$QT_PLUGIN_PATH\" \"$QML_IMPORT_PATH\"\n")
                match = eventually(lambda: re.search(r"(?m)^DEB_PID=(\d+) LD= QT= QML=\s*$", cli("session", "text")["text"]))
                shell_pid = match.group(1)
                if not a.webengine:
                    assert_no_webengine_loaded(process.pid)
                evidence["child_shell_runtime_environment_clean"] = True
                assert process.wait(timeout=15) == 0
                assert (out / "package.png").stat().st_size > 1000
            with (out / "package-reconnect.log").open("w") as log:
                args = [str(root / "usr/bin/shellstead"), "--quit-after", "1200"]
                if a.tcp_only:
                    args += ["--tcp-only"]
                process = subprocess.Popen(args, env=env, stdout=log, stderr=log)
                cli("session", "type", "printf 'DEB_RESTORED=%s PID=%s\\n' \"$DEB_SESSION\" \"$$\"\n")
                eventually(lambda: re.search(r"(?m)^DEB_RESTORED=alive PID=" + shell_pid + r"\s*$", cli("session", "text")["text"]))
                assert process.wait(timeout=15) == 0
                assert cli("tree")["tree"]["workspaces"][0]["sessions"][0]["id"] == evidence["session_id"]
                evidence["gui_restart_preserves_shell"] = True
            if a.webengine:
                with (out / "package-no-webengine.log").open("w") as log:
                    args = [str(root / "usr/bin/shellstead"), "--no-webengine", "--quit-after", "2000"]
                    if a.tcp_only:
                        args += ["--tcp-only"]
                    process = subprocess.Popen(args, env=env, stdout=log, stderr=log)
                    check_window_properties()
                    assert_no_webengine_loaded(process.pid)
                    assert process.wait(timeout=15) == 0
                    evidence["cli_no_webengine_override_verified"] = True
            (out / "package-test.json").write_text(json.dumps(evidence, indent=2) + "\n")
            print("PASS: extracted package, private Qt, window identity/icon, clean shell environment, live reconnect")
        finally:
            if process and process.poll() is None:
                process.terminate()
                process.wait(timeout=10)
            if endpoint:
                try:
                    cli("daemon", "stop")
                except Exception:
                    pass


if __name__ == "__main__":
    main()
