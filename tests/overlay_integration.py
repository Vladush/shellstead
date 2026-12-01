"""B6 regression through complete daemon replies, including followed-file recovery."""
import argparse
from pathlib import Path
import tempfile

from persistence_integration import Daemon, eventually


def run(opts):
    with tempfile.TemporaryDirectory(prefix='ss-overlay-') as directory:
        root = Path(directory)
        daemon = Daemon(opts, root)
        try:
            sid = daemon.sessions()[0]['id']
            pane = daemon.sessions()[0]['surfaces'][0]['paneID']
            client = daemon.rpc('shellstead.attach')['client']
            path = root / 'follow.log'

            def snapshot():
                return daemon.rpc('shellstead.snapshot', {
                    'client': client, 'frames': [{'id': pane}]})

            def content(tree):
                return tree['workspaces'][0]['sessions'][0]['overlays'][0]['content']

            def expect(expected):
                # Refresh the viewer lease as well as checking both wire paths.
                view = snapshot()
                return (content(view['tree']) == expected and
                        content(daemon.rpc('tree')['tree']) == expected)

            original = ('€' * 349526).encode('utf8')
            assert len(original) == 1048578
            path.write_bytes(original)
            daemon.rpc('session.overlay.open', {'file': str(path), 'follow': True}, sid)
            assert expect(original[3:].decode('utf8'))
            assert snapshot()['frames'][0]['full'] is True
            assert daemon.rpc('version')['app'] == 'shellstead'

            path.write_bytes(b'bad\xff\npartial\xf0\x9f')
            eventually(lambda: expect('bad�\npartial��'), 'malformed and incomplete UTF-8 replacement')
            path.write_text('short\n', encoding='utf8', newline='\n')
            eventually(lambda: expect('short\n'), 'file shrink recovery')
            path.rename(root / 'rotated.log')
            path.write_text('rotated €\n', encoding='utf8', newline='\n')
            eventually(lambda: expect('rotated €\n'), 'rotated file recovery')
            path.unlink()
            eventually(lambda: expect('overlay file cannot be opened'), 'missing-file diagnostic')
            path.write_text('returned\n', encoding='utf8', newline='\n')
            eventually(lambda: expect('returned\n'), 'recreated file recovery')
            daemon.rpc('session.overlay.close', {}, sid)

            path.write_text('\nlast\n', encoding='utf8', newline='\n')
            daemon.rpc('session.overlay.open', {
                'file': str(path), 'format': 'markdown', 'tail': 1}, sid)
            assert expect('last\n')
            daemon.rpc('session.overlay.close', {}, sid)
            assert not daemon.sessions()[0]['overlays']
            daemon.prove_terminal(sid, 'AFTER_OVERLAY')
            daemon.shutdown()
        except BaseException:
            daemon.report()
            raise
        finally:
            daemon.stop()
    print('PASS: UTF-8 tree/snapshot replies, file-follow recovery, line tails and PTY survival')
    print('PASS: overlay transport=' + ('TCP' if opts.tcp_only else 'AF_UNIX'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--tcp-only', action='store_true')
    run(parser.parse_args())
