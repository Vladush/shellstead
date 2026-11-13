"""Linux mixed-workload stress with quiescent process/FD/thread accounting.

Uses only temporary synthetic data. RSS is measured, not treated as a precise
leak detector: allocators and bounded history can retain high-water storage.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import platform
import statistics
import sys
import tempfile
import threading
import time

from lifecycle_integration import OwnedProcess, process_state
from persistence_integration import Daemon, eventually, session_records
from wait_integration import Pending


def descendants(pid):
    found, todo = set(), [pid]
    while todo:
        parent = todo.pop()
        # Spawn occurs on worker threads, whose children are not necessarily
        # listed in the main thread's /proc entry.
        for path in Path(f'/proc/{parent}/task').glob('*/children'):
            try:
                children = map(int, path.read_text().split())
                for child in children:
                    if child not in found:
                        found.add(child)
                        todo.append(child)
            except (FileNotFoundError, ProcessLookupError):
                pass
    return found


def resources(daemon, owned):
    pid = daemon.process.pid
    live = set()
    for child in descendants(pid):
        state = process_state(child)
        if state and state[0] not in ('Z', 'X'):
            identity = (child, state[1])
            live.add(identity)
            if identity not in owned:
                owned[identity] = OwnedProcess({'pid': child, 'start': state[1]})
    status = dict(line.split(':', 1) for line in Path(f'/proc/{pid}/status').read_text().splitlines())
    return {'fds': len(list(Path(f'/proc/{pid}/fd').iterdir())),
            'threads': len(list(Path(f'/proc/{pid}/task').iterdir())),
            'children': len(live), 'rss_kib': int(status['VmRSS'].split()[0])}, live


def distribution(values):
    ordered = sorted(values)
    return {'samples': len(values), 'median_ms': statistics.median(values),
            'p95_ms': ordered[int(.95 * (len(ordered) - 1))], 'max_ms': max(values)}


def run(opts):
    started = time.monotonic()
    report = {'recorded_at': datetime.now(timezone.utc).isoformat(),
              'platform': platform.platform(), 'transport': 'TCP' if opts.tcp_only else 'AF_UNIX',
              'rounds': opts.rounds, 'workers': opts.workers,
              'daemon_sha256': hashlib.sha256(Path(opts.daemon).read_bytes()).hexdigest(),
              'test_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'method': 'One warmup round, concurrent independent workspace lifecycles, '
                        'metadata/frame polling, mixed deferred waits and capture/clear. '
                        'Exact quiescent FD/thread/child baseline after each round; '
                        'RSS observations are not allocator or sanitizer leak diagnoses.',
              'result': 'running', 'samples': []}

    def checkpoint():
        report['elapsed_seconds'] = time.monotonic() - started
        report['completed_rounds'] = len(report['samples'])
        if opts.output:
            opts.output.parent.mkdir(parents=True, exist_ok=True)
            temporary = opts.output.with_suffix(opts.output.suffix + '.tmp')
            temporary.write_text(json.dumps(report, indent=2) + '\n')
            temporary.replace(opts.output)

    checkpoint()
    with tempfile.TemporaryDirectory(prefix='ss-stress-') as directory:
        root = Path(directory)
        daemon = Daemon(opts, root)
        owned, connections = {}, []
        stop = threading.Event()
        observer = None
        failures, control_ms, snapshot_ms = [], [], []
        try:
            anchor = daemon.sessions()[0]
            sid, pane = anchor['id'], anchor['surfaces'][0]['paneID']
            client = daemon.rpc('shellstead.attach')['client']
            daemon.rpc('quick', {'mode': 'show'})
            daemon.rpc('quick', {'mode': 'hide'})

            def pending(command, args=None, target=None):
                value = Pending(daemon, command, args, target)
                # Called on the coordinator, never on competing workers.
                connections.append(value)
                return value

            def observe():
                revision = frame_revision = 0
                try:
                    while not stop.is_set():
                        began = time.perf_counter()
                        daemon.rpc('version')
                        control_ms.append(1000 * (time.perf_counter() - began))
                        began = time.perf_counter()
                        view = daemon.rpc('shellstead.snapshot', {'client': client,
                            'sinceRevision': revision, 'frames': [{'id': pane, 'since': frame_revision}]})
                        snapshot_ms.append(1000 * (time.perf_counter() - began))
                        revision = view['revision']
                        for frame in view['frames']:
                            frame_revision = frame['revision']
                        stop.wait(.01)
                except BaseException as error:
                    failures.append(error)

            def setup(index):
                workspace = daemon.rpc('workspace.new', {'name': f'stress-{index}'})['id']
                session = daemon.rpc('session.new', {'workspace': workspace, 'noSelect': True})['id']
                daemon.rpc('session.split', {'mode': 'on'}, session)
                daemon.rpc('session.scratch', {'mode': 'on'}, session)
                path = root / f'follow-{index}.txt'
                path.write_text('initial UTF-8: λ\n', encoding='utf8')
                # The daemon admits four interactive jobs globally. Split the
                # four slots between process overlays and followed files.
                overlay_args = ({'pane': 'left', 'command': 'sleep 60'} if index % 2 == 0
                                else {'pane': 'right', 'file': str(path), 'follow': True})
                job = daemon.rpc('session.overlay.open', overlay_args, session)['jobID']
                daemon.rpc('session.type', {'text': "printf 'STRESS_%s\\n' ready\n"}, session)
                return workspace, session, job, path

            def finish(item):
                index, (workspace, session, _, _) = item
                # Exercise both explicit pane retirement and whole-owner close.
                if index % 2:
                    daemon.rpc('session.scratch', {'mode': 'off'}, session)
                    daemon.rpc('session.split.close', target=session)
                    daemon.rpc('session.close', target=session)
                daemon.rpc('workspace.close', target=workspace)

            def persistence_race(index):
                connection = Pending(daemon, 'restore.capture' if index % 2 else 'restore.clear')
                try:
                    with connection.socket.makefile('rb') as stream:
                        wire = stream.readline(64 * 1024 * 1024 + 1)
                    assert wire.endswith(b'\n'), 'incomplete persistence reply'
                    reply = json.loads(wire)
                    assert reply['ok'] or reply.get('error') == 'layout operation superseded by clear', reply
                finally:
                    connection.close()

            def idle():
                status = daemon.rpc('version')
                return (status['transport']['deferred'] == 0 and
                        status['lifecycle']['outstanding'] == 0 and
                        all(status[key]['outstanding'] == 0 for key in
                            ('fileReads', 'fileOperations', 'paneOperations', 'creations')))

            baseline = baseline_children = None
            with ThreadPoolExecutor(max_workers=opts.workers) as pool:
                for round_index in range(opts.rounds + 1):
                    stop.clear()
                    observer = threading.Thread(target=observe, name='stress-observer')
                    observer.start()
                    fixtures = list(pool.map(setup, range(opts.workers)))
                    waits = [(pending('session.wait', {'status': 'completed'}, session),
                              pending('session.wait', {'status': 'blocked'}, session),
                              pending('shellstead.wait', target=job) if index % 2 == 0 else None)
                             for index, (_, session, job, _) in enumerate(fixtures)]
                    expected_waits = 2 * opts.workers + (opts.workers + 1) // 2
                    def waits_admitted():
                        count = daemon.rpc('version')['transport']['deferred']
                        return count >= expected_waits

                    try:
                        eventually(waits_admitted, 'mixed wait admission')
                    except AssertionError:
                        print('admission diagnostics:', daemon.rpc('version')['transport'],
                              [(session['id'], session.get('status')) for session in daemon.sessions()],
                              file=sys.stderr)
                        raise
                    peak, _ = resources(daemon, owned)
                    for _, _, _, path in fixtures:
                        path.write_text('changed UTF-8: λ😀\n', encoding='utf8')
                    file_jobs = {job for index, (_, _, job, _) in enumerate(fixtures) if index % 2}

                    def followed_files_updated():
                        updated = {overlay['id'] for session in daemon.sessions()
                                   for overlay in session['overlays']
                                   if overlay.get('content') == 'changed UTF-8: λ😀\n'}
                        return file_jobs <= updated

                    eventually(followed_files_updated, 'followed content refreshed under load')
                    for (_, session, job, _), (complete, disconnected, overlay) in zip(fixtures, waits):
                        disconnected.close()
                        if overlay is not None:
                            overlay.close()  # disconnect cancels and retires the process overlay
                        else:
                            daemon.rpc('shellstead.cancel', target=job)
                        daemon.rpc('session.status', {'status': 'completed'}, session)
                        complete.read()
                        complete.close()
                    list(pool.map(persistence_race, range(opts.workers)))
                    list(pool.map(finish, enumerate(fixtures)))
                    stop.set()
                    observer.join(timeout=10)
                    assert not observer.is_alive(), 'snapshot observer did not stop'
                    assert not failures, failures
                    eventually(idle, 'all asynchronous queues drained')
                    daemon.rpc('restore.clear')
                    assert not (root / 'layout.json').exists(), 'clear acknowledged before removal'
                    daemon.rpc('session.rename', {'name': f'anchor-{round_index}'}, sid)
                    daemon.rpc('restore.capture')
                    saved = session_records(json.loads((root / 'layout.json').read_text()))
                    assert len(saved) == 1 and saved[0]['name'] == f'anchor-{round_index}', saved

                    # RPC workers close their socket just after sending the reply.
                    # Sample only after they settle; no observer runs here.
                    if baseline is None:
                        time.sleep(.1)
                        baseline, baseline_children = resources(daemon, owned)
                        report['baseline'] = baseline
                    else:
                        latest = None

                        def returned_to_baseline():
                            nonlocal latest
                            latest, children = resources(daemon, owned)
                            return (children == baseline_children and
                                    all(latest[key] == baseline[key] for key in ('fds', 'threads', 'children')) and
                                    not any(process.alive() for identity, process in owned.items()
                                            if identity not in baseline_children))

                        eventually(returned_to_baseline, 'exact quiescent resource baseline')
                        report['samples'].append({'round': round_index, 'active': peak, 'quiescent': latest})
                    # Keep the test's own socket/identity bookkeeping bounded too.
                    connections.clear()
                    for identity in list(owned):
                        if not owned[identity].alive():
                            owned.pop(identity).close()
                    if round_index % 10 == 0:
                        checkpoint()
                    print(f'PASS: {report["transport"]} stress round {round_index}/{opts.rounds}', flush=True)

            # Shutdown with live process/file overlays and deferred waiters.
            fixtures = [setup(0), setup(1)]
            _, session, job, _ = fixtures[0]
            pending('session.wait', {'status': 'blocked'}, session)
            pending('shellstead.wait', target=job)
            eventually(lambda: daemon.rpc('version')['transport']['deferred'] == 2, 'shutdown waiters')
            resources(daemon, owned)
            began = time.perf_counter()
            daemon.shutdown()
            report['shutdown_ms'] = 1000 * (time.perf_counter() - began)
            eventually(lambda: not any(process.alive() for process in owned.values()), 'all owned children stopped')
            report['control'] = distribution(control_ms)
            report['snapshot'] = distribution(snapshot_ms)
            report['result'] = 'passed'
        except BaseException as error:
            report['result'] = 'failed'
            report['error'] = f'{type(error).__name__}: {error}'
            checkpoint()
            daemon.report()
            raise
        finally:
            stop.set()
            if observer is not None:
                observer.join(timeout=10)
            for connection in connections:
                connection.close()
            try:
                daemon.stop()
            finally:
                for process in owned.values():
                    process.kill()
                    process.close()
    checkpoint()
    print('PASS: mixed workloads, persistence fences, exact resource recovery and owned-child shutdown')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--tcp-only', action='store_true')
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--workers', type=int, default=4)
    parser.add_argument('--output', type=Path)
    options = parser.parse_args()
    if not sys.platform.startswith('linux'):
        print('SKIP: Linux /proc resource accounting required')
        sys.exit(77)
    if not 1 <= options.rounds <= 1000 or not 2 <= options.workers <= 4:
        parser.error('rounds must be 1..1000; workers must be 2..4 (four global interactive slots)')
    run(options)
