"""Real-daemon regressions for cancellable PTY teardown and owner retirement.

Linux is required for reliable process identity/state assertions. This fixture
uses only its own temporary daemon and synthetic children. Every RPC uses the
explicit AF_UNIX or authenticated TCP transport selected on the command line.
"""
import argparse
import json
import os
from pathlib import Path
import queue
import shlex
import signal
import socket
import sys
import tempfile
import threading
import time

from persistence_integration import Daemon, eventually


# These are fixed regression budgets, not dynamically adjusted benchmarks.
CONTROL_BUDGET = 1.0
CLOSE_BUDGET = 2.0

CHILD = r'''import json, os, signal, sys, termios, time
signal.signal(signal.SIGHUP, signal.SIG_IGN)
signal.signal(signal.SIGTERM, signal.SIG_IGN)
attributes = termios.tcgetattr(0)
attributes[3] &= ~(termios.ECHO | termios.ICANON)
termios.tcsetattr(0, termios.TCSANOW, attributes)
def identity(pid):
    with open('/proc/%d/stat' % pid) as source:
        stat = source.read().rsplit(')', 1)[1].split()
    return {'pid': pid, 'start': stat[19]}
record = identity(os.getpid())
record.update(parent=identity(os.getppid()), group=os.getpgrp(), session=os.getsid(0))
temporary = sys.argv[1] + '.tmp'
with open(temporary, 'w') as destination:
    json.dump(record, destination)
os.replace(temporary, sys.argv[1])
if len(sys.argv) > 2 and sys.argv[2] == 'kill-parent':
    os.kill(os.getppid(), signal.SIGKILL)
while True:
    time.sleep(60)
'''


def process_state(pid):
    try:
        fields = Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()
        return fields[0], fields[19]
    except (FileNotFoundError, ProcessLookupError):
        return None


class OwnedProcess:
    def __init__(self, identity):
        self.pid, self.start = identity['pid'], identity['start']
        self.fd = None
        if hasattr(os, 'pidfd_open') and hasattr(signal, 'pidfd_send_signal'):
            try:
                self.fd = os.pidfd_open(self.pid)
            except ProcessLookupError:
                pass
        # If the PID was reused before opening its handle, never signal it.
        if self.fd is not None and not self.alive():
            os.close(self.fd)
            self.fd = None

    def alive(self):
        state = process_state(self.pid)
        return state is not None and state[1] == self.start and state[0] not in ('Z', 'X')

    def kill(self):
        if not self.alive():
            return
        try:
            if self.fd is not None:
                signal.pidfd_send_signal(self.fd, signal.SIGKILL)
            else:
                # Fallback still checks the fixture-recorded start identity.
                os.kill(self.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None


def connect(host, cmd, args=None, target=None):
    request = {'cmd': cmd}
    if args is not None:
        request['args'] = args
    if target is not None:
        request['target'] = target
    if host.opts.tcp_only:
        request['token'] = host.token
        connection = socket.create_connection(('127.0.0.1', host.port), timeout=8)
    else:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(8)
        connection.connect(host.endpoint)
    connection.sendall(json.dumps(request).encode('utf8') + b'\n')
    return connection


def reply(connection):
    with connection.makefile('rb') as stream:
        wire = stream.readline(64 * 1024 * 1024 + 1)
    assert wire.endswith(b'\n'), ('incomplete reply', wire[:200])
    response = json.loads(wire)
    assert response.get('ok') is True, response
    return response['result']


class Fixture:
    def __init__(self, opts, root):
        self.root = root
        self.script = root / 'owned_child.py'
        self.script.write_text(CHILD, encoding='utf8')
        self.markers = []
        self.children = []
        self.host = Daemon(opts, root)

    def command(self, label, kill_parent=False):
        marker = self.root / f'{label}.json'
        self.markers.append(marker)
        arguments = [sys.executable, '-u', str(self.script), str(marker)]
        if kill_parent:
            arguments.append('kill-parent')
        return shlex.join(arguments), marker

    def ready(self, marker):
        record = eventually(lambda: json.loads(marker.read_text()) if marker.exists() else False,
                            f'{marker.name} child ready')
        child = OwnedProcess(record)
        self.children.append(child)
        assert child.alive(), ('fixture child exited before test', record)
        return child, record

    def session(self, label, workspace=None, window=None):
        args = {'name': label, 'noSelect': True}
        if workspace:
            args['workspace'] = workspace
        if window:
            args['window'] = window
        return self.host.rpc('session.new', args)['id']

    def foreground(self, sid, label, pane='left', kill_parent=False):
        command, marker = self.command(label, kill_parent)
        self.host.rpc('session.type', {'text': command + '\n', 'pane': pane}, sid)
        child, record = self.ready(marker)
        assert record['group'] != record['parent']['pid'], ('fixture did not create a foreground job group', record)
        return child, record

    def stop(self):
        try:
            self.host.stop()
        finally:
            # Recover identities even if an assertion failed just before ready().
            known = {(child.pid, child.start) for child in self.children}
            for marker in self.markers:
                if marker.exists():
                    record = json.loads(marker.read_text())
                    if (record['pid'], record['start']) not in known:
                        self.children.append(OwnedProcess(record))
            try:
                for child in self.children:
                    child.kill()
                eventually(lambda: not any(child.alive() for child in self.children),
                           'owned fixture children gone', timeout=5)
            finally:
                for child in self.children:
                    child.close()


def assert_retired(host, label, action, children, budget=CLOSE_BUDGET):
    """Probe the independent control path throughout the acknowledged teardown."""
    outcome = queue.Queue()
    started = threading.Event()

    def close():
        begin = time.monotonic()
        started.set()
        try:
            value = action()
            survivors = [child.pid for child in children if child.alive()]
            assert not survivors, (label, 'cleanup acknowledged with live children', survivors)
            outcome.put((value, time.monotonic() - begin, None))
        except BaseException as error:
            outcome.put((None, time.monotonic() - begin, error))

    worker = threading.Thread(target=close)
    worker.start()
    started.wait(timeout=1)
    latencies = []
    probe_error = None
    try:
        while worker.is_alive():
            begin = time.monotonic()
            try:
                host.rpc('version')
            except BaseException as error:
                probe_error = error
            finally:
                latencies.append(time.monotonic() - begin)
            if probe_error:
                break
            time.sleep(.01)
    finally:
        worker.join(timeout=10)
    assert not worker.is_alive(), (label, 'close request did not finish')
    value, duration, error = outcome.get(timeout=1)
    assert probe_error is None, (label, 'control request failed during cleanup', repr(probe_error),
                                 'close duration', duration, 'latencies', latencies,
                                 'close error', repr(error))
    if error:
        raise error
    assert duration < budget, (label, 'slow teardown', duration, budget)
    assert max(latencies, default=0) < CONTROL_BUDGET, (label, 'control blocked by cleanup', latencies)
    print(f'PASS: {label}; close={duration:.3f}s max-control={max(latencies, default=0):.3f}s')
    return value


def blocked_input(fixture):
    host = fixture.host
    sid = fixture.session('blocked-input')
    child, _ = fixture.foreground(sid, 'blocked-input')
    # Readiness is written after ICANON/ECHO are disabled. The child never
    # reads stdin, so 64 kB (the schema-max session.type text) cannot drain
    # through the finite PTY input buffer.
    # The backend unit test supplies the exact blocked-write/cancel barrier.
    host.rpc('session.type', {'text': 'x' * 65536, 'pane': 'left'}, sid)
    assert_retired(host, 'blocked input / session.close',
                   lambda: host.rpc('session.close', target=sid), [child])


def shell_exits_first(fixture):
    host = fixture.host
    sid = fixture.session('shell-exits-first')
    child, record = fixture.foreground(sid, 'shell-exits-first', kill_parent=True)
    parent = OwnedProcess(record['parent'])
    try:
        eventually(lambda: not parent.alive(), 'shell exit before close')
        assert child.alive(), 'foreground child did not outlive shell'
        assert_retired(host, 'shell exited before foreground cleanup',
                       lambda: host.rpc('session.close', target=sid), [child])
    finally:
        parent.close()


def retirement_paths(fixture):
    host = fixture.host
    sid = fixture.session('pane-retirement')
    host.rpc('session.split', {'mode': 'on'}, sid)
    child, _ = fixture.foreground(sid, 'split-child', pane='right')
    assert_retired(host, 'split.close',
                   lambda: host.rpc('session.split.close', target=sid), [child])

    command, marker = fixture.command('scratch-child')
    host.rpc('session.scratch', {'mode': 'on', 'command': 'exec ' + command}, sid)
    child, _ = fixture.ready(marker)
    assert_retired(host, 'scratch replacement',
                   lambda: host.rpc('session.scratch', {'mode': 'on', 'command': 'exit 0'}, sid), [child])
    host.rpc('session.scratch', {'mode': 'off'}, sid)

    batch = [fixture.session(f'batch-{index}') for index in range(2)]
    children = [fixture.foreground(target, f'batch-child-{index}')[0]
                for index, target in enumerate(batch)]
    assert_retired(host, 'session.close.batch',
                   lambda: host.rpc('session.close.batch', {'targets': batch}), children)

    workspace = host.rpc('workspace.new', {'name': 'retire-workspace'})['id']
    target = fixture.session('workspace-child', workspace=workspace)
    child, _ = fixture.foreground(target, 'workspace-child')
    assert_retired(host, 'workspace.close',
                   lambda: host.rpc('workspace.close', target=workspace), [child])

    window = host.rpc('window.new', {'name': 'retire-window'})['id']
    target = host.rpc('tree', {'window': window})['tree']['workspaces'][0]['sessions'][0]['id']
    window_child, _ = fixture.foreground(target, 'window-child')
    host.rpc('quick', {'mode': 'show', 'window': window})
    command, marker = fixture.command('quick-child')
    host.rpc('quick.type', {'text': command + '\n'})
    quick_child, _ = fixture.ready(marker)
    assert_retired(host, 'window.close including Quick reset',
                   lambda: host.rpc('window.close', target=window), [window_child, quick_child])

    for route in ('close', 'cancel', 'disconnect', 'batch'):
        target = fixture.session('overlay-' + route) if route == 'batch' else sid
        command, marker = fixture.command('overlay-' + route)
        args = {'command': 'exec ' + command}
        if route == 'disconnect':
            # Child readiness plus the published overlay are an admission
            # barrier for this inline blocking request, without guessed sleeps.
            connection = connect(host, 'session.overlay.open', dict(args, block=True), target)
            try:
                child, _ = fixture.ready(marker)
                overlay = eventually(lambda: next((item['overlays'][0] for item in host.sessions()
                                                   if item['id'] == target and item['overlays']), None),
                                     'blocking overlay published')
                job = overlay['id']
            finally:
                connection.close()

            def cancelled():
                return eventually(lambda: result if (result := host.rpc('shellstead.overlay.result', target=job))
                                  .get('overlay', {}).get('result') == 'cancelled' else False,
                                  'disconnect cancellation')

            assert_retired(host, 'overlay disconnect completion', cancelled, [child])
            continue
        opened = host.rpc('session.overlay.open', args, target)
        child, _ = fixture.ready(marker)
        waiting = connect(host, 'shellstead.wait', target=opened['jobID'])
        completion = queue.Queue()

        def wait_result():
            try:
                result = reply(waiting)
                assert not child.alive(), ('overlay promise resolved before cleanup', route, child.pid)
                completion.put(result)
            except BaseException as error:
                completion.put(error)

        waiter = threading.Thread(target=wait_result)
        waiter.start()
        try:
            if route == 'close':
                action = lambda: host.rpc('session.overlay.close', target=target)
            elif route == 'cancel':
                action = lambda: host.rpc('shellstead.cancel', target=opened['jobID'])
            else:
                action = lambda: host.rpc('session.close.batch', {'targets': [target]})
            assert_retired(host, 'overlay ' + route, action, [child])
            waiter.join(timeout=8)
            assert not waiter.is_alive(), ('overlay waiter did not complete', route)
            result = completion.get(timeout=1)
            if isinstance(result, BaseException):
                raise result
            assert result['overlay']['result'] == 'cancelled', result
        finally:
            waiting.close()
            waiter.join(timeout=8)


def shutdown(fixture):
    host = fixture.host
    sid = fixture.session('shutdown-input')
    child, _ = fixture.foreground(sid, 'shutdown-input')
    host.rpc('session.type', {'text': 'x' * 65536, 'pane': 'left'}, sid)
    begin = time.monotonic()
    host.shutdown()
    duration = time.monotonic() - begin
    assert duration < CLOSE_BUDGET, ('shutdown exceeded teardown budget', duration)
    assert not child.alive(), ('daemon exit orphaned its child', child.pid)
    print(f'PASS: shutdown during active input; shutdown={duration:.3f}s')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--tcp-only', action='store_true')
    parser.add_argument('--case', choices=('all', 'blocked-input', 'shell-exits-first', 'retirement-paths', 'shutdown'), default='all')
    opts = parser.parse_args()
    if not sys.platform.startswith('linux'):
        print('SKIP: lifecycle process-identity integration requires Linux /proc; native validation is separate')
        return 77
    cases = [('blocked-input', blocked_input), ('shell-exits-first', shell_exits_first),
             ('retirement-paths', retirement_paths), ('shutdown', shutdown)]
    with tempfile.TemporaryDirectory(prefix='ss-lifecycle-') as directory:
        fixture = Fixture(opts, Path(directory))
        try:
            for name, test in cases:
                if opts.case in ('all', name):
                    test(fixture)
        except BaseException:
            fixture.host.report()
            raise
        finally:
            fixture.stop()
    return 0


if __name__ == '__main__':
    sys.exit(main())
