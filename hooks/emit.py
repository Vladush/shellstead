"""Advisory status only: never fail its hook; emit JSON only when --antigravity is passed."""
import json
import os
from pathlib import Path
import subprocess
import sys


def env(suffix):
    return os.environ.get('SHELLSTEAD_' + suffix)


def antigravity_reply(payload):
    if not isinstance(payload, dict):
        return {}
    event = payload.get('hookEventName')
    if event == 'PreToolUse':
        call = payload.get('toolCall')
        if not isinstance(call, dict):
            return {'decision': 'ask'}
        name = call.get('name')
        name = name if isinstance(name, str) else ''
        args = call.get('args')
        server = args.get('ServerName') if isinstance(args, dict) else ''
        server = server if isinstance(server, str) else ''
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
            payload = json.loads(sys.stdin.read(1024 * 1024) or '{}')
        except (OSError, ValueError):
            payload = {}
    session = env('SESSION_ID')
    if state and session and env('SOCKET'):
        try:
            config = json.loads(Path(__file__).with_name('config.json').read_text(encoding='utf8'))
            cli = config.get('cli')
            if not isinstance(cli, str) or not cli:
                raise ValueError('missing cli path')
            argv = [cli, 'session', 'status', state, '--target', session]
            # Socket/token resolution remains in the CLI; never copy tokens into hook files.
            if env('PANE_ID'):
                argv += ['--pane-id', env('PANE_ID')]
            subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           timeout=1.5, check=False, creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
            pass
    if antigravity:
        try:
            reply = antigravity_reply(payload)
        except Exception:
            reply = {}
        sys.stdout.write(json.dumps(reply) + '\n')
        sys.stdout.flush()


if __name__ == '__main__':
    main()
