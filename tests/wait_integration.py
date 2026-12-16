"""B2: actual mixed daemon waits, shared saturation, cancellation and shutdown."""
import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time

from persistence_integration import Daemon, eventually


class Pending:
    def __init__(self, daemon, command, args=None, target=None):
        request = {'cmd': command}
        if args is not None:
            request['args'] = args
        if target is not None:
            request['target'] = target
        if daemon.opts.tcp_only:
            request['token'] = daemon.token
            self.socket = socket.create_connection(('127.0.0.1', daemon.port), timeout=5)
        else:
            self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.socket.settimeout(5)
            self.socket.connect(daemon.endpoint)
        self.socket.sendall(json.dumps(request).encode() + b'\n')

    def read(self, ok=True):
        with self.socket.makefile('rb') as stream:
            wire = stream.readline(64 * 1024 * 1024 + 1)
        assert wire.endswith(b'\n'), ('incomplete response', wire[:200])
        response = json.loads(wire)
        assert response['ok'] is ok, response
        return response

    def close(self):
        self.socket.close()


def run(opts):
    with tempfile.TemporaryDirectory(prefix='ss-waits-') as directory:
        daemon = Daemon(opts, Path(directory))
        sockets = []
        try:
            sid = daemon.sessions()[0]['id']
            client = daemon.rpc('shellstead.attach')['client']

            def pending(command, args=None, target=None):
                value = Pending(daemon, command, args, target)
                sockets.append(value)
                return value

            def count(expected):
                return daemon.rpc('version')['transport']['deferred'] == expected

            def view():
                return daemon.rpc('shellstead.snapshot', {'client': client})

            def responsive():
                started = time.monotonic()
                assert daemon.rpc('version')['transport']['deferredLimit'] == 64
                view()
                daemon.rpc('session.status', {'status': 'active'}, sid)
                assert time.monotonic() - started < 1, 'pending waits starved ordinary control'

            waits = [pending('session.wait', {'status': 'completed'}, sid) for _ in range(16)]
            question = pending('ask.open', {'title': 'Pending question', 'block': True})
            pick = daemon.rpc('pick.open', {'items': [{'id': 'one', 'label': 'One'}]})['id']
            choice = pending('shellstead.wait', target=pick)
            command = 'ping -n 60 127.0.0.1 >nul' if os.name == 'nt' else 'sleep 60'
            overlay = pending('session.overlay.open', {'command': command, 'block': True}, sid)
            eventually(lambda: count(19), 'all mixed waits admitted')
            responsive()
            def visible_overlay_id():
                overlays = view()['tree']['workspaces'][0]['sessions'][0].get('overlays', [])
                return overlays[0]['id'] if overlays else None
            overlay_id = eventually(visible_overlay_id, 'overlay did not become visible')
            snapshot = view()
            ask = next(item['id'] for item in snapshot['dialogs'] if item['kind'] == 'ask')
            daemon.rpc('session.status', {'status': 'completed'}, sid)
            for wait in waits:
                assert wait.read()['result']['status'] == 'completed'
            for job in (ask, pick, overlay_id):
                daemon.rpc('shellstead.cancel', target=job)
            for wait in (question, choice, overlay):
                wait.read()
            eventually(lambda: count(0), 'mixed completions drained')

            # Saturate the common registry while leaving model job capacity free.
            waits = [pending('session.wait', {'status': 'blocked'}, sid) for _ in range(63)]
            question = pending('ask.open', {'title': 'Saturation question', 'block': True})
            eventually(lambda: count(64), 'shared registry saturated')
            responsive()
            overflow = pending('pick.open', {'items': [{'id': 'one', 'label': 'One'}], 'block': True})
            assert overflow.read(False)['error'] == 'too many deferred requests'
            # Admission failure must cancel the newly created interactive owner.
            eventually(lambda: len(view()['dialogs']) == 1, 'overloaded dialog cancelled')
            excess = pending('session.wait', {'status': 'blocked'}, sid)
            assert excess.read(False)['error'] == 'too many deferred requests'
            waits[0].close()
            eventually(lambda: count(63), 'disconnect frees shared admission')
            waits[0] = pending('session.wait', {'status': 'blocked'}, sid)
            eventually(lambda: count(64), 'reconnected wait admitted')
            responsive()
            daemon.rpc('session.status', {'status': 'blocked'}, sid)
            for wait in waits:
                wait.read()
            ask = view()['dialogs'][0]['id']
            daemon.rpc('shellstead.cancel', target=ask)
            question.read()
            eventually(lambda: count(0), 'all saturated waits drained')

            for _ in range(16):
                pending('session.wait', {'status': 'completed'}, sid)
            eventually(lambda: count(16), 'shutdown waits admitted')
            started = time.monotonic()
            daemon.shutdown()
            # Daemon.shutdown() itself bounds process exit at eight seconds; keep
            # a distinct regression guard without assuming Linux process teardown
            # latency on hosted Windows runners.
            assert time.monotonic() - started < 8, 'shutdown stalled behind pending waits'
        except BaseException:
            daemon.report()
            raise
        finally:
            for connection in sockets:
                connection.close()
            daemon.stop()
    print('PASS: mixed waits, shared admission, overload cancellation, reconnect and shutdown')
    print('PASS: wait transport=' + ('TCP' if opts.tcp_only else 'AF_UNIX'))


def _first_session(daemon):
    tree = daemon.rpc('tree')['tree']
    session = tree['workspaces'][0]['sessions'][0]
    return session, tree['workspaces'][0]


def run_messaging(opts):
    """First-class inter-agent messaging: msg.send/read/ack/wait/broadcast + CLI.

    Runs against its own daemon so the mailbox assertions stay isolated from the
    wait-transport phase above.
    """
    with tempfile.TemporaryDirectory(prefix='ss-msg-') as directory:
        daemon = Daemon(opts, Path(directory))
        cli_path = str(Path(opts.cli).resolve())
        token_path = str(Path(directory) / 'shellstead.token')
        # Strip the Shellstead environment so serialization is deterministic, then
        # opt back in explicitly for the auto-fill assertions.
        base_env = {k: v for k, v in os.environ.items() if not k.startswith('SHELLSTEAD_')}
        extra = ['--token-file', token_path] if opts.tcp_only else []

        def cli(*arguments, env_extra=None, stdin=None, expect=0):
            env = dict(base_env)
            if env_extra:
                env.update(env_extra)
            command = [cli_path, *arguments, '--socket', daemon.endpoint, *extra, '--json']
            result = subprocess.run(command, input=stdin, capture_output=True, text=True,
                                    env=env, timeout=20)
            assert result.returncode == expect, (arguments, result.returncode,
                                                 result.stdout, result.stderr)
            return json.loads(result.stdout) if result.stdout.strip() else {}

        def cli_start(*arguments, env_extra=None):
            env = dict(base_env)
            if env_extra:
                env.update(env_extra)
            return subprocess.Popen([cli_path, *arguments, '--socket', daemon.endpoint,
                                     *extra, '--json'], stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, stdin=subprocess.PIPE,
                                    text=True, env=env)

        waiter_sockets = []
        children = []
        try:
            session, workspace = _first_session(daemon)
            sid = session['id']
            pane = session['surfaces'][0]['paneID']

            # --- send / read / ack with remaining accounting ---
            sent = [cli('msg', 'send', text, '--target', sid, '--pane-id', pane)['result']
                    for text in ('m0', 'm1', 'm2', 'm3')]
            assert [m['text'] for m in sent] == ['m0', 'm1', 'm2', 'm3']
            first = cli('msg', 'read', '--target', sid, '--pane-id', pane, '--limit', '2')
            assert len(first['result']['messages']) == 2 and first['result']['remaining'] == 4
            acked = cli('msg', 'read', '--target', sid, '--pane-id', pane,
                        '--limit', '2', '--ack')['result']
            assert acked['acknowledged'] == 2 and acked['remaining'] == 2
            rest = cli('msg', 'read', '--target', sid, '--pane-id', pane)['result']
            assert len(rest['messages']) == 2 and rest['remaining'] == 2, rest
            assert cli('msg', 'ack', rest['messages'][0]['id'], '--target', sid,
                       '--pane-id', pane)['result']['acknowledged'] == 1
            cli('msg', 'read', '--target', sid, '--pane-id', pane, '--ack')

            # --- fromSession/fromPane auto-fill + default target/pane ---
            auto = cli('msg', 'send', 'from-env', '--target', sid, '--pane-id', pane,
                       env_extra={'SHELLSTEAD_SESSION_ID': 'alice',
                                  'SHELLSTEAD_PANE_ID': 'ALICE-PANE'})['result']
            assert auto['fromSession'] == 'alice' and auto['fromPane'] == 'ALICE-PANE'
            defaulted = cli('msg', 'read',
                            env_extra={'SHELLSTEAD_SESSION_ID': sid,
                                       'SHELLSTEAD_PANE_ID': pane})['result']
            assert any(m['text'] == 'from-env' for m in defaulted['messages']), defaulted
            cli('msg', 'read', '--target', sid, '--pane-id', pane, '--ack')

            # --- read filters: --from and --reply-to ---
            cli('msg', 'send', 'from-alice', '--target', sid, '--pane-id', pane,
                '--reply-to', 'orig', env_extra={'SHELLSTEAD_SESSION_ID': 'alice'})
            cli('msg', 'send', 'from-bob', '--target', sid, '--pane-id', pane,
                env_extra={'SHELLSTEAD_SESSION_ID': 'bob'})
            only_alice = cli('msg', 'read', '--target', sid, '--pane-id', pane,
                             '--from', 'alice')['result']
            assert [m['text'] for m in only_alice['messages']] == ['from-alice'], only_alice
            only_reply = cli('msg', 'read', '--target', sid, '--pane-id', pane,
                             '--reply-to', 'orig')['result']
            assert [m['text'] for m in only_reply['messages']] == ['from-alice'], only_reply
            cli('msg', 'read', '--target', sid, '--pane-id', pane, '--ack')

            # --- unreadMessages in tree (per surface and per session) ---
            cli('msg', 'send', 'u0', '--target', sid, '--pane-id', pane)
            cli('msg', 'send', 'u1', '--target', sid, '--pane-id', pane)
            tree = daemon.rpc('tree')['tree']
            node = tree['workspaces'][0]['sessions'][0]
            assert node['unreadMessages'] == 2, node
            assert node['surfaces'][0]['unreadMessages'] == 2, node['surfaces'][0]
            cli('msg', 'read', '--target', sid, '--pane-id', pane, '--ack')
            node = daemon.rpc('tree')['tree']['workspaces'][0]['sessions'][0]
            assert node['unreadMessages'] == 0 and node['surfaces'][0]['unreadMessages'] == 0

            # --- per-pane inbox isolation ---
            daemon.rpc('session.split', {'mode': 'on'}, sid)
            surfaces = _first_session(daemon)[0]['surfaces']
            right = next(s['paneID'] for s in surfaces if s['kind'] == 'right')
            cli('msg', 'send', 'left-only', '--target', sid, '--pane-id', pane)
            assert cli('msg', 'read', '--target', sid, '--pane-id', right)['result']['messages'] == []
            left_read = cli('msg', 'read', '--target', sid, '--pane-id', pane)['result']
            assert [m['text'] for m in left_read['messages']] == ['left-only'], left_read
            cli('msg', 'read', '--target', sid, '--pane-id', pane, '--ack')
            daemon.rpc('session.split', {'mode': 'off'}, sid)

            # --- FIFO msg.wait: inbox head order with one waiter at a time ---
            for text in ('a', 'b', 'c'):
                daemon.rpc('msg.send', {'text': text, 'paneID': pane}, sid)
            for expected in ('a', 'b', 'c'):
                waiter = Pending(daemon, 'msg.wait', {'paneID': pane, 'limit': 1, 'ack': True,
                                                      'timeoutMs': 5000}, sid)
                waiter_sockets.append(waiter)
                got = waiter.read()['result']['messages'][0]['text']
                assert got == expected, (expected, got)

            # --- FIFO fan-out: concurrent waiters each consume one distinct message ---
            waiters = [Pending(daemon, 'msg.wait', {'paneID': pane, 'limit': 1, 'ack': True,
                                                    'timeoutMs': 5000}, sid) for _ in range(3)]
            waiter_sockets.extend(waiters)
            eventually(lambda: daemon.rpc('version')['transport']['deferred'] >= 3,
                       'msg waiters admitted')
            for text in ('x', 'y', 'z'):
                daemon.rpc('msg.send', {'text': text, 'paneID': pane}, sid)
            distinct = sorted(w.read()['result']['messages'][0]['text'] for w in waiters)
            assert distinct == ['x', 'y', 'z'], distinct

            # --- msg.wait timeout is a clean timedOut result (exit 0) ---
            timed = cli('msg', 'wait', '--target', sid, '--pane-id', pane,
                        '--timeout-ms', '150')
            assert timed['result']['timedOut'] is True and timed['result']['messages'] == [], timed

            # --- msg.broadcast: workspace scope, targets, sender exclusion, skipped ---
            peer = daemon.rpc('session.new', {'name': 'peer', 'workspace': workspace['id'],
                                              'noSelect': True})['id']
            peer_pane = next(s for s in daemon.rpc('tree')['tree']['workspaces'][0]['sessions']
                             if s['id'] == peer)['surfaces'][0]['paneID']
            scope = cli('msg', 'broadcast', 'scope-msg', '--scope', 'workspace',
                        env_extra={'SHELLSTEAD_SESSION_ID': sid})['result']
            assert scope['count'] == 1, scope  # peer only; sender excluded by default
            assert any(skip['reason'] == 'sender' for skip in scope['skipped']), scope
            peer_inbox = cli('msg', 'read', '--target', peer, '--pane-id', peer_pane)['result']
            assert any(m['text'] == 'scope-msg' for m in peer_inbox['messages']), peer_inbox
            cli('msg', 'read', '--target', peer, '--pane-id', peer_pane, '--ack')

            targets = cli('msg', 'broadcast', 'targets-msg', '--targets', sid, peer,
                          '--include-sender',
                          env_extra={'SHELLSTEAD_SESSION_ID': sid})['result']
            assert targets['count'] == 2, targets
            excluded = cli('msg', 'broadcast', 'excluded-msg', '--targets', sid, peer,
                           '--exclude-sender',
                           env_extra={'SHELLSTEAD_SESSION_ID': sid})['result']
            assert excluded['count'] == 1, excluded
            assert any(skip['reason'] == 'sender' for skip in excluded['skipped']), excluded
            missing = cli('msg', 'broadcast', 'ghost-msg', '--targets', 'no-such-session',
                          env_extra={'SHELLSTEAD_SESSION_ID': sid})['result']
            assert missing['count'] == 0 and any(skip['reason'] == 'session_not_found'
                                                 for skip in missing['skipped']), missing
            for target, target_pane in ((sid, pane), (peer, peer_pane)):
                cli('msg', 'read', '--target', target, '--pane-id', target_pane, '--ack')

            # --- shellsteadctl session wait CLI ---
            daemon.rpc('session.status', {'status': 'idle'}, sid)
            child = cli_start('session', 'wait', 'blocked', '--target', sid, '--timeout-ms', '5000')
            children.append(child)
            time.sleep(.2)
            assert child.poll() is None, 'session wait should still be blocking'
            daemon.rpc('session.status', {'status': 'blocked'}, sid)
            out, err = child.communicate(timeout=5)
            assert child.returncode == 0 and json.loads(out)['result']['status'] == 'blocked', (out, err)

            # --- msg send --stdin ---
            piped = cli('msg', 'send', '--stdin', '--target', sid, '--pane-id', pane,
                        stdin='piped-body')['result']
            assert piped['text'] == 'piped-body', piped
            cli('msg', 'read', '--target', sid, '--pane-id', pane, '--ack')

            print('PASS: msg send/read/ack/wait, filters+remaining, unreadMessages, per-pane '
                  'isolation, FIFO waiters, broadcast, and session/msg wait CLI')
        except BaseException:
            daemon.report()
            raise
        finally:
            for connection in waiter_sockets:
                connection.close()
            for child in children:
                if child.poll() is None:
                    child.kill()
                    child.wait()
                for stream in (child.stdin, child.stdout, child.stderr):
                    if stream and not stream.closed:
                        stream.close()
            daemon.stop()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--tcp-only', action='store_true')
    options = parser.parse_args()
    run(options)
    run_messaging(options)
