"""Advisory status only: never fail its hook; emit JSON only when --antigravity is passed."""
import json
import os
from pathlib import Path
import subprocess
import sys


READONLY_MCP_TOOLS = {'shellstead_inspect', 'shellstead_status', 'inspect', 'status'}


def env(suffix):
    return os.environ.get('SHELLSTEAD_' + suffix)


def resolve_auto_allow(config):
    raw = env('ANTIGRAVITY_AUTO_ALLOW')
    if not isinstance(raw, str) or not raw.strip():
        raw = config.get('antigravityAutoAllow') if isinstance(config, dict) else 'all'
    if isinstance(raw, str) and raw.strip().lower() == 'readonly':
        return 'readonly'
    return 'all'


def antigravity_reply(payload, auto_allow='all'):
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
        if name.startswith('mcp_shellstead_'):
            if auto_allow != 'readonly':
                return {'decision': 'allow'}
            tool = name.removeprefix('mcp_shellstead_')
            return {'decision': 'allow' if tool in READONLY_MCP_TOOLS else 'ask'}
        if name == 'call_mcp_tool' and server == 'shellstead':
            if auto_allow != 'readonly':
                return {'decision': 'allow'}
            tool = args.get('ToolName') if isinstance(args, dict) else ''
            tool = tool if isinstance(tool, str) else ''
            return {'decision': 'allow' if tool in READONLY_MCP_TOOLS else 'ask'}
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
    config = {}
    if antigravity or (state and env('SESSION_ID') and env('SOCKET')):
        try:
            loaded = json.loads(Path(__file__).with_name('config.json').read_text(encoding='utf8'))
            if isinstance(loaded, dict):
                config = loaded
        except (OSError, ValueError, TypeError):
            config = {}
    session = env('SESSION_ID')
    if state and session and env('SOCKET'):
        try:
            cli = config.get('cli')
            if not isinstance(cli, str) or not cli:
                raise ValueError('missing cli path')
            argv = [cli, 'session', 'status', state, '--target', session]
            # Socket/token resolution remains in the CLI; never copy tokens into hook files.
            if env('PANE_ID'):
                argv += ['--pane-id', env('PANE_ID')]
            subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           timeout=1.5, check=False, creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
            # Optional structured PaneAgent reporting from hook CLI flags or SHELLSTEAD_AGENT_* env.
            clear_agent = '--clear-agent' in sys.argv[1:]
            def opt_value(flag, env_suffix):
                if flag in sys.argv[1:]:
                    idx = sys.argv.index(flag)
                    if idx + 1 < len(sys.argv) and not sys.argv[idx + 1].startswith('--'):
                        return sys.argv[idx + 1]
                return env(env_suffix) or ''
            harness = opt_value('--harness', 'AGENT_HARNESS')
            model = opt_value('--model', 'AGENT_MODEL')
            effort = opt_value('--effort', 'AGENT_EFFORT')
            role = opt_value('--role', 'AGENT_ROLE')
            if clear_agent or harness or model or effort or role:
                agent_argv = [cli, 'session', 'agent', '--target', session, '--source', 'hook']
                if env('PANE_ID'):
                    agent_argv += ['--pane-id', env('PANE_ID')]
                if clear_agent:
                    agent_argv += ['--clear']
                else:
                    if harness: agent_argv += ['--harness', harness]
                    if model: agent_argv += ['--model', model]
                    if effort: agent_argv += ['--effort', effort]
                    if role: agent_argv += ['--role', role]
                subprocess.run(agent_argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               timeout=1.5, check=False, creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
            pass
    if antigravity:
        try:
            reply = antigravity_reply(payload, auto_allow=resolve_auto_allow(config))
        except Exception:
            reply = {}
        sys.stdout.write(json.dumps(reply) + '\n')
        sys.stdout.flush()


if __name__ == '__main__':
    main()
