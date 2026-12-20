"""Real-daemon regressions for transactional restore and recoverable layout writes.

The normal invocation uses AF_UNIX for every direct RPC. --tcp-only instead
uses authenticated loopback TCP. Every fixture owns its daemon and temporary
directory; a bind/startup failure is never accepted as a restore-test success.
"""
import argparse
import json
import os
from pathlib import Path
import queue
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time


def eventually(check, description, timeout=10):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = check()
        if last:
            return last
        time.sleep(.035)
    raise AssertionError(f'timed out waiting for {description}; last={last!r}')


def daemon_command(opts, root):
    program = ([os.environ.get('COMSPEC', 'cmd.exe'), '/D', '/Q']
               if os.name == 'nt' else ['/bin/sh', '-i'])
    return [str(Path(opts.daemon).resolve()),
            '--socket', str(root / 'shellstead.sock'), '--tcp-port', '0',
            '--token-file', str(root / 'shellstead.token'),
            '--layout-file', str(root / 'layout.json'), '--cwd', str(root),
            *(['--tcp-only'] if opts.tcp_only else []), '--', *program]


class Daemon:
    def __init__(self, opts, root):
        self.opts = opts
        self.root = root
        self.log = (root / 'daemon.stderr').open('w+', encoding='utf8')
        self.process = subprocess.Popen(daemon_command(opts, root),
                                        stdout=subprocess.PIPE, stderr=self.log,
                                        text=True, encoding='utf8')
        ready_queue = queue.Queue()
        threading.Thread(target=lambda: ready_queue.put(self.process.stdout.readline()),
                         daemon=True).start()
        try:
            line = ready_queue.get(timeout=15)
            assert line, 'daemon exited without a readiness record'
            ready = json.loads(line)
            assert ready['ready'] is True, ready
            self.port = ready['tcp_port']
            self.endpoint = ready['socket']
            self.token = (root / 'shellstead.token').read_text().strip()
            assert self.process.poll() is None, 'daemon exited after readiness'
        except BaseException:
            self.report()
            self.stop()
            raise

    def report(self):
        self.log.flush()
        print(f'daemon stderr ({self.root}):\n' +
              (self.root / 'daemon.stderr').read_text(encoding='utf8'), file=sys.stderr)

    def rpc(self, cmd, args=None, target=None, ok=True):
        assert self.process.poll() is None, ('daemon exited', self.process.returncode, cmd)
        request = {'cmd': cmd}
        if args is not None:
            request['args'] = args
        if target is not None:
            request['target'] = target
        if self.opts.tcp_only:
            request['token'] = self.token
            connection = socket.create_connection(('127.0.0.1', self.port), timeout=5)
        else:
            assert hasattr(socket, 'AF_UNIX'), 'AF_UNIX is unavailable; use explicit --tcp-only'
            connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            connection.settimeout(5)
            connection.connect(self.endpoint)
        with connection:
            connection.sendall(json.dumps(request).encode('utf8') + b'\n')
            # A bounded complete line, not a single recv(4096), defines a reply.
            with connection.makefile('rb') as stream:
                # Match the protocol's response cap. `tree` exposes the active
                # workspace and all windows, so large overlay text may occur twice.
                wire = stream.readline(64 * 1024 * 1024 + 1)
            assert wire.endswith(b'\n'), ('incomplete JSON reply', cmd, wire[:200])
            reply = json.loads(wire)
        assert reply.get('ok') is ok, (cmd, reply)
        return reply.get('result', {}) if ok else reply

    def persistence(self):
        state = self.rpc('version')['persistence']
        assert state['configured'] is True, state
        assert isinstance(state['pending'], bool), state
        assert isinstance(state['error'], str), state
        assert isinstance(state['generation'], int), state
        assert isinstance(state['persistedGeneration'], int), state
        assert 0 <= state['persistedGeneration'] <= state['generation'], state
        return state

    def sessions(self):
        return [session for window in [self.rpc('tree')['tree']]
                for workspace in window['workspaces'] for session in workspace['sessions']]

    def prove_terminal(self, sid, suffix):
        marker = 'PERSISTENCE_' + suffix
        command = (f'echo {marker}\r\n' if os.name == 'nt'
                   else f"printf 'PERSISTENCE_%s\\n' {suffix}\n")
        self.rpc('session.type', {'text': command}, sid)
        eventually(lambda: re.search(r'(?m)^' + re.escape(marker) + r'\s*$',
                                     self.rpc('session.text', {}, sid)['text']),
                   f'existing PTY output {marker}')

    def shutdown(self):
        self.rpc('shellstead.shutdown')
        self.process.wait(timeout=8)
        assert self.process.returncode == 0, ('shutdown failed', self.process.returncode)

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=5)
                raise AssertionError('daemon cleanup exceeded eight seconds')
        if self.process.stdout:
            self.process.stdout.close()
        self.log.close()


def valid_layout(root):
    return {'version': 1, 'restoreMode': 'layout', 'windows': [{
        'name': 'restore-fixture', 'workspaces': [{'name': 'work', 'sessions': [
            {'id': f'saved-{index}', 'parent': '', 'name': name, 'cwd': str(root),
             'command': '', 'split': False, 'scratch': False}
            for index, name in enumerate(('keep-first', 'keep-second', 'keep-third'))
        ]}]}]}


def session_records(layout):
    return [session for window in layout['windows'] for workspace in window['workspaces']
            for session in workspace['sessions']]


def rejects_without_rewriting(opts, root, label, original, diagnostic):
    layout = root / 'layout.json'
    layout.write_bytes(original)
    process = subprocess.Popen(daemon_command(opts, root), stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True, encoding='utf8')
    try:
        stdout, stderr = process.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        process.terminate()
        try:
            stdout, stderr = process.communicate(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            stdout, stderr = process.communicate(timeout=5)
        raise AssertionError((label, 'startup did not reject layout', stdout, stderr))
    assert process.returncode == 1, (label, process.returncode, stdout, stderr)
    assert not stdout.strip(), (label, 'failed restore advertised readiness', stdout)
    # Requiring the intended diagnostic prevents a network sandbox failure from
    # masquerading as preservation or validation coverage.
    assert re.search(diagnostic, stderr, re.IGNORECASE), (label, stderr)
    assert 'bind/listen failed' not in stderr, (label, stderr)
    assert layout.read_bytes() == original, (label, 'failed restore rewrote original bytes', stderr)


def test_failed_restore(opts):
    with tempfile.TemporaryDirectory(prefix='ss-restore-') as directory:
        root = Path(directory)
        saved = valid_layout(root)
        keep_dir = root / 'keep'
        keep_dir.mkdir()
        session_records(saved)[0]['cwd'] = str(keep_dir)
        session_records(saved)[1]['cwd'] = str(root / 'does-not-exist')
        original = (json.dumps(saved, indent=2) + '\n').encode('utf8')
        (root / 'layout.json').write_bytes(original)
        fallback_host = Daemon(opts, root)
        try:
            restored = fallback_host.sessions()
            assert len(restored) == 3, restored
            assert Path(restored[0]['cwd']).resolve() == keep_dir.resolve(), restored[0]
            assert Path(restored[1]['cwd']).resolve() == root.resolve(), restored[1]
            assert Path(restored[2]['cwd']).resolve() == root.resolve(), restored[2]
        finally:
            fallback_host.stop()

        cases = [('malformed JSON', b'{"version": 1, "windows": [',
                  r'parse|json|layout')]
        invalid = valid_layout(root)
        invalid['version'] = 99
        cases.append(('unsupported version', invalid, r'version|layout'))
        invalid = valid_layout(root)
        invalid['windows'] = {}
        cases.append(('wrong windows type', invalid, r'windows|layout'))
        invalid = valid_layout(root)
        session_records(invalid)[1]['id'] = session_records(invalid)[0]['id']
        cases.append(('duplicate session ID', invalid, r'duplicate|id'))
        invalid = valid_layout(root)
        session_records(invalid)[1]['parent'] = 'missing-parent'
        cases.append(('dangling parent', invalid, r'parent'))
        invalid = valid_layout(root)
        session_records(invalid)[1]['split'] = 'yes'
        cases.append(('wrong split type', invalid, r'split|boolean|type'))
        for label, saved, diagnostic in cases:
            original = saved if isinstance(saved, bytes) else (json.dumps(saved) + '\n').encode('utf8')
            rejects_without_rewriting(opts, root, label, original, diagnostic)
    print('PASS: failed restore and malformed layouts preserve original bytes')


def wait_for_saved(host, layout, name):
    def saved_latest():
        state = host.persistence()
        if state['pending'] or state['error'] or state['generation'] != state['persistedGeneration']:
            return False
        if not layout.is_file():
            return False
        saved = json.loads(layout.read_text(encoding='utf8'))
        return state if session_records(saved)[0]['name'] == name else False
    return eventually(saved_latest, f'latest saved generation named {name}')


def test_write_recovery(opts):
    with tempfile.TemporaryDirectory(prefix='ss-persist-') as directory:
        root = Path(directory)
        layout = root / 'layout.json'
        host = Daemon(opts, root)
        try:
            sid = host.sessions()[0]['id']
            # Readiness alone does not imply the first asynchronous save finished.
            host.rpc('restore.capture')
            baseline = host.persistence()
            assert not baseline['error'] and not baseline['pending'], baseline
            assert baseline['persistedGeneration'] == baseline['generation'], baseline
            assert layout.is_file(), 'capture acknowledged before its write completed'
            cli_args = [str(Path(opts.cli).resolve()), 'version', '--socket', host.endpoint, '--json']
            if opts.tcp_only:
                cli_args += ['--token-file', str(root / 'shellstead.token')]
            cli = subprocess.run(cli_args, capture_output=True, text=True, encoding='utf8', timeout=10)
            assert cli.returncode == 0 and json.loads(cli.stdout)['ok'], (cli.returncode, cli.stdout, cli.stderr)

            # Only disposable fixture data is replaced. Unit fault tests separately
            # establish that a failed atomic replacement preserves a good file.
            layout.unlink()
            layout.mkdir()
            host.rpc('session.rename', {'name': 'pending-first'}, sid)
            failure = eventually(lambda: state if (state := host.persistence())['error'] else False,
                                 'persistence failure diagnostic')
            assert failure['pending'], failure
            assert failure['generation'] > failure['persistedGeneration'], failure
            host.prove_terminal(sid, 'alive_during_failure')
            for name in ('pending-second', 'pending-third', 'latest-after-repair'):
                host.rpc('session.rename', {'name': name}, sid)
            capture = host.rpc('restore.capture', ok=False)
            assert capture.get('error'), capture
            failed_latest = host.persistence()
            assert failed_latest['pending'] and failed_latest['error'], failed_latest
            assert failed_latest['generation'] > baseline['generation'], failed_latest

            layout.rmdir()
            recovered = wait_for_saved(host, layout, 'latest-after-repair')
            assert recovered['persistedGeneration'] >= failed_latest['generation'], (failed_latest, recovered)
            host.prove_terminal(sid, 'alive_after_recovery')

            # Clear acknowledgement is a fence against older queued/retrying saves.
            host.rpc('session.rename', {'name': 'before-clear'}, sid)
            host.rpc('restore.clear')
            assert not layout.exists(), 'clear acknowledged before removing the layout'
            cleared = host.persistence()
            assert not cleared['pending'] and not cleared['error'], cleared
            # Observe multiple ticks without any mutation. The acknowledged clear
            # must remain absent; a subsequent actual mutation resumes persistence.
            until = time.monotonic() + .3
            while time.monotonic() < until:
                host.rpc('version')
                assert not layout.exists(), 'a stale save recreated the cleared layout'
                time.sleep(.02)
            host.rpc('session.rename', {'name': 'after-clear'}, sid)
            host.rpc('restore.capture')
            wait_for_saved(host, layout, 'after-clear')

            # Shutdown must finish even when the final save is unavailable.
            layout.unlink()
            layout.mkdir()
            host.rpc('session.rename', {'name': 'unsaved-at-shutdown'}, sid)
            host.rpc('restore.capture', ok=False)
            host.shutdown()
            assert layout.is_dir(), 'failed shutdown save damaged the destination'
        except BaseException:
            host.report()
            raise
        finally:
            host.stop()
    print('PASS: recoverable writes, latest-generation retry, capture/clear fences and shutdown')


def run(opts):
    test_failed_restore(opts)
    test_write_recovery(opts)
    print('PASS: persistence transport=' + ('authenticated TCP' if opts.tcp_only else 'AF_UNIX'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--tcp-only', action='store_true')
    run(parser.parse_args())
