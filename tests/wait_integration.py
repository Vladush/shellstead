"""B2: actual mixed daemon waits, shared saturation, cancellation and shutdown."""
import argparse
import json
import os
from pathlib import Path
import socket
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


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--tcp-only', action='store_true')
    run(parser.parse_args())
