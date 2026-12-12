"""Real PTY + Ghostty + two executable integration. No fake terminal or JSON server."""
import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import queue
import re
import socket
import stat
import subprocess
import tempfile
import threading
import time
import uuid

parser = argparse.ArgumentParser()
parser.add_argument('--host', required=True)
parser.add_argument('--cli', required=True)
parser.add_argument('--tcp-only', action='store_true')
opts = parser.parse_args()
host, cli = str(Path(opts.host).resolve()), str(Path(opts.cli).resolve())

def eventually(check, timeout=10):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = check()
        if value:
            return value
        time.sleep(.04)
    raise AssertionError('condition timed out')

with tempfile.TemporaryDirectory(prefix='shellstead-') as directory:
    root = Path(directory)
    endpoint, token_file = root / 'shellstead.sock', root / 'shellstead.token'
    cwd = root / 'working ä directory'; cwd.mkdir()
    program = [os.environ.get('COMSPEC', 'cmd.exe'), '/D', '/Q'] if os.name == 'nt' else ['/bin/sh', '-i']
    stderr = (root / 'host.stderr').open('w+', encoding='utf-8')
    mode = ['--tcp-only'] if opts.tcp_only else []
    proc = subprocess.Popen([host, *mode, '--socket', str(endpoint), '--tcp-port', '0', '--token-file', str(token_file),
                             '--cwd', str(cwd), '--', *program], stdout=subprocess.PIPE, stderr=stderr,
                            text=True, encoding='utf-8')
    ready_queue = queue.Queue()
    threading.Thread(target=lambda: ready_queue.put(proc.stdout.readline()), daemon=True).start()
    port = None
    try:
        ready_line = ready_queue.get(timeout=15)
        if not ready_line:
            stderr.seek(0); raise AssertionError(stderr.read())
        ready = json.loads(ready_line); port = ready['tcp_port']
        cli_endpoint = f'tcp://127.0.0.1:{port}' if opts.tcp_only else str(endpoint)
        auth = ['--token-file', str(token_file)] if opts.tcp_only else []
        token = token_file.read_text().strip()
        assert re.fullmatch(r'[0-9a-f]{64}', token)
        if os.name != 'nt':
            assert stat.S_IMODE(token_file.stat().st_mode) == 0o600
            if not opts.tcp_only:
                assert stat.S_IMODE(endpoint.stat().st_mode) == 0o600

        def request(payload, authenticated=True, chunks=False):
            payload = dict(payload)
            if authenticated:
                payload['token'] = token
            wire = json.dumps(payload).encode() + b'\n'
            with socket.create_connection(('127.0.0.1', port), timeout=8) as connection:
                if chunks:
                    for byte in wire:
                        connection.sendall(bytes([byte]))
                else:
                    connection.sendall(wire)
                reply = connection.makefile('rb').readline()
                return json.loads(reply)

        def run_cli(*arguments, ok=True, env=None):
            result = subprocess.run([cli, *arguments, '--socket', cli_endpoint, *auth, '--json'],
                                    capture_output=True, text=True, encoding='utf-8', timeout=10, env=env)
            assert (result.returncode == 0) == ok, (arguments, result.returncode, result.stdout, result.stderr)
            return json.loads(result.stdout)

        def text(all=False):
            flags = ['--all'] if all else []
            return run_cli('session', 'text', *flags)['result']['text']

        def type_text(value):
            return run_cli('session', 'type', value)

        tree = run_cli('tree')['result']['tree']
        assert tree['workspaces'][0]['sessions'][0]['id'] == ready['session']
        assert request({'cmd': 'tree'}, chunks=True)['ok']
        assert not request({'cmd': 'tree'}, authenticated=False)['ok']
        assert not request({'cmd': 'tree', 'token': '0' * 64}, authenticated=False)['ok']
        tcp_cli = subprocess.run([cli, 'tree', '--json', '--socket', f'tcp://127.0.0.1:{port}',
                                  '--token-file', str(token_file)], capture_output=True, text=True, timeout=10)
        assert tcp_cli.returncode == 0, tcp_cli.stderr

        # Only a standalone output line passes, not the echoed command at the shell prompt.
        eol = '\r\n' if os.name == 'nt' else '\n'
        type_text('echo hello_shellstead' + eol)
        eventually(lambda: re.search(r'(?m)^hello_shellstead\s*$', text()))
        if os.name == 'nt':
            type_text('echo %SHELLSTEAD_SOCKET%' + eol)
        else:
            type_text('printf "socket=<%s>\\n" "$SHELLSTEAD_SOCKET"\n')
        eventually(lambda: cli_endpoint in text())
        if os.name != 'nt':
            type_text("printf '\\033[31mcolor_\\033[0mokay\\n'\n")
            eventually(lambda: re.search(r'(?m)^color_okay\s*$', text()))
            type_text("printf 'Unicode: \\303\\244 \\342\\234\\223\\n'\n")
            eventually(lambda: 'Unicode: ä ✓' in text())
            type_text('pwd\n')
            eventually(lambda: str(cwd) in text())

        anchor = run_cli('events', 'read')['result']['events']
        assert anchor['items'] == []
        for value in ('active', 'blocked', 'completed'):
            assert run_cli('session', 'status', value)['ok']
        cursor = ['--run', anchor['run'], '--after', str(anchor['next'])]
        batch = run_cli('events', 'read', *cursor)['result']['events']
        assert [event['payload']['status'] for event in batch['items']] == ['active', 'blocked', 'completed']
        assert run_cli('events', 'read', *cursor)['result']['events'] == batch
        limited = run_cli('events', 'read', *cursor, '--limit', '1')['result']['events']
        assert len(limited['items']) == 1 and limited['next'] < batch['next']
        filtered = run_cli('events', 'read', *cursor, '--kind', 'notify')['result']['events']
        assert filtered['items'] == [] and filtered['next'] == batch['next']
        assert not run_cli('events', 'read', '--run', str(uuid.uuid4()), '--after', '0', ok=False)['ok']
        assert not run_cli('events', 'read', '--run', anchor['run'], '--after', '999999', ok=False)['ok']
        assert not request({'cmd': 'events.read', 'args': {'after': '0'}})['ok']
        assert not run_cli('session', 'text', '--target', 'missing', ok=False)['ok']

        # Invalid invocation must not index an empty positional array or silently succeed.
        for arguments in (['--json'], ['session', 'type'], ['tree', '--unknown'], ['session', 'text', '--all', '--lines', '1']):
            bad = subprocess.run([cli, *arguments], capture_output=True, timeout=5)
            assert bad.returncode != 0, arguments

        env = dict(os.environ, SHELLSTEAD_SOCKET=cli_endpoint, SHELLSTEAD_TOKEN_FILE=str(token_file))
        implicit = subprocess.run([cli, 'tree', '--json'], env=env, capture_output=True, text=True, timeout=5)
        assert implicit.returncode == 0
        if opts.tcp_only:
            # A TCP-only GUI/daemon publishes readiness metadata. Clients must
            # discover it when no endpoint is configured, as on Windows where the
            # GUI defaults to authenticated loopback TCP.
            ready_file = root / 'shellstead.sock.ready.json'
            ready_file.write_text(
                json.dumps({'ready': True, 'socket': cli_endpoint, 'protocol': 1}) + '\n',
                encoding='utf8',
            )
            discovered_env = dict(
                os.environ,
                SHELLSTEAD_STATE_DIR=str(root),
                SHELLSTEAD_SOCKET='',
                SHELLSTEAD_TOKEN_FILE='',
            )
            discovered = subprocess.run(
                [cli, 'tree', '--json'], env=discovered_env, capture_output=True, text=True, timeout=5,
            )
            assert discovered.returncode == 0, discovered.stderr
            assert json.loads(discovered.stdout)['ok']
        second = subprocess.run([host, *mode, '--tcp-port', '0', '--socket', str(endpoint), '--', *program], capture_output=True, timeout=10)
        assert second.returncode != 0
        assert run_cli('tree')['ok'], 'second host must not unlink live endpoint'

        # Independent readers and large output exercise concurrency and partial socket writes.
        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as executor:
            replies = list(executor.map(lambda _: request({'cmd': 'tree'}), range(30)))
        assert all(reply['ok'] for reply in replies)
        if os.name != 'nt':
            type_text("i=0; while [ $i -lt 500 ]; do printf 'scroll_%04d_abcdefghijklmnopqrstuvwxyz\\n' $i; i=$((i+1)); done\n")
            for width in (90, 70, 100, 80):
                assert request({'cmd': 'shellstead.resize', 'args': {'cols': width, 'rows': 24}})['ok']
            eventually(lambda: 'scroll_0499_' in text(True))
            assert 'scroll_0000_' in text(True)
            assert 'scroll_0000_' not in text()

        with socket.create_connection(('127.0.0.1', port), timeout=5) as connection:
            connection.sendall(b'not-json\n')
            assert not json.loads(connection.makefile('rb').readline())['ok']
        with socket.create_connection(('127.0.0.1', port), timeout=5) as connection:
            connection.sendall(b'{"cmd":"tree"}')
            connection.shutdown(socket.SHUT_WR)
            assert not json.loads(connection.makefile('rb').readline())['ok']
        exit_anchor = run_cli('events', 'read')['result']['events']
        type_text('exit 7' + eol)
        def exited():
            batch = run_cli('events', 'read', '--run', exit_anchor['run'], '--after', str(exit_anchor['next']))['result']['events']
            return any(event['kind'] == 'session.closed' for event in batch['items'])
        eventually(exited)
        assert not run_cli('session', 'type', 'echo should_not_run' + eol, ok=False)['ok']
        # A stalled frame must not stall shutdown or leave detached worker threads alive.
        stalled = socket.create_connection(('127.0.0.1', port), timeout=5)
        stalled.sendall(b'{')
        assert request({'cmd': 'shellstead.shutdown'})['ok']
        proc.wait(timeout=10); stalled.close()
        assert proc.returncode == 0
        transport = 'TCP only (AF_UNIX not exercised)' if opts.tcp_only else 'AF_UNIX + TCP'
        print('PASS: real shell echo, socket environment, ' + transport + ', authentication,')
        print('      event cursors, errors, fragmented frames, concurrency, child exit, shutdown')
        if os.name != 'nt':
            print('PASS: UTF-8/VT, cwd read-back, scrollback and concurrent resize')
        else:
            print('NOT EXERCISED on Windows: UTF-8/VT output, cwd read-back, scrollback and resize')
    finally:
        if proc.poll() is None:
            try:
                if port is not None:
                    request({'cmd': 'shellstead.shutdown'})
                proc.wait(timeout=10)
            except Exception:
                proc.kill(); proc.wait(timeout=5)
        stderr.seek(0)
        diagnostics = stderr.read()
        if diagnostics:
            print('Host stderr:', diagnostics)
        stderr.close()
