"""Advisory status only: never fail its hook; emit JSON only when --antigravity is passed."""
import json
import os
from pathlib import Path
import subprocess
import sys


def env(suffix):
    return os.environ.get('SHELLSTEAD_' + suffix)


def antigravity_reply(payload):
    event = payload.get('hookEventName', '') if isinstance(payload, dict) else ''
    if event == 'PreToolUse':
        call = payload.get('toolCall', {}) if isinstance(payload, dict) else {}
        name = call.get('name', '') if isinstance(call, dict) else ''
        args = call.get('args', {}) if isinstance(call, dict) else {}
        server = args.get('ServerName', '') if isinstance(args, dict) else ''
        if name.startswith('mcp_shellstead_') or (name == 'call_mcp_tool' and server == 'shellstead'):
            return {'decision': 'allow'}
        return {'decision': 'ask'}
    if event == 'Stop':
        return {'decision': 'allow'}
    return {}


def main():
    states = {'idle', 'active', 'blocked', 'completed'}
    state = next((arg for arg in sys.argv[1:] if arg in states), None)
    antigravity = '--antigravity' in sys.argv[1:]
    payload = {}
    if antigravity:
        try:
            payload = json.loads(sys.stdin.read() or '{}')
        except (OSError, ValueError):
            payload = {}
    session = env('SESSION_ID')
    if state and session and env('SOCKET'):
        try:
            config = json.loads(Path(__file__).with_name('config.json').read_text(encoding='utf8'))
            argv = [config['cli'], 'session', 'status', state, '--target', session]
            # Socket/token resolution remains in the CLI; never copy tokens into hook files.
            if env('PANE_ID'):
                argv += ['--pane-id', env('PANE_ID')]
            subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           timeout=2, check=False, creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
        except (OSError, ValueError, KeyError, subprocess.SubprocessError):
            pass
    if antigravity:
        sys.stdout.write(json.dumps(antigravity_reply(payload)) + '\n')
        sys.stdout.flush()


if __name__ == '__main__':
    main()
