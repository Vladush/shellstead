"""Check CLI request serialization independently of our host."""
import argparse
import json
import socket
import subprocess
import threading

parser = argparse.ArgumentParser()
parser.add_argument('--cli', required=True)
args = parser.parse_args()
cases = [
    (['ask', 'Review?'], {'cmd':'ask.open','args':{'title':'Review?','block':True}}),
    (['tree'], {'cmd': 'tree'}),
    (['workspace', 'new', 'work'], {'cmd':'workspace.new','args':{'name':'work'}}),
    (['session', 'split', 'on', '--axis', 'horizontal'], {'cmd':'session.split','target':'active','args':{'mode':'on','axis':'horizontal'}}),
    (['session', 'overlay', 'open', 'echo done'], {'cmd':'session.overlay.open','target':'active','args':{'command':'echo done'}}),
    (['quick', 'show'], {'cmd':'quick','args':{'mode':'show'}}),
    (['ask', 'Review?', '--no-block', '--button', 'go=Continue'], {'cmd':'ask.open','args':{'title':'Review?','buttons':[{'id':'go','label':'Continue'}]}}),
    (['session', 'type', 'echo hello\n'], {'cmd': 'session.type', 'target': 'active', 'args': {'text': 'echo hello\n', 'select': False}}),
    (['session', 'text'], {'cmd': 'session.text', 'target': 'active'}),
    (['session', 'text', '--all', '--target', 'abc'], {'cmd': 'session.text', 'target': 'abc', 'args': {'all': True}}),
    (['session', 'text', '--lines', '5', '--pane', 'left'], {'cmd': 'session.text', 'target': 'active', 'args': {'lines': 5, 'pane': 'left'}}),
    (['session', 'status', 'blocked'], {'cmd': 'session.status', 'target': 'active', 'args': {'status': 'blocked'}}),
    (['events', 'read'], {'cmd': 'events.read'}),
    (['events', 'read', '--run', 'fb794924-269c-463a-81dc-9e59772c5a66', '--after', '12', '--limit', '3'],
     {'cmd': 'events.read', 'args': {'run': 'fb794924-269c-463a-81dc-9e59772c5a66', 'after': '12', 'limit': 3}}),
]

for arguments, expected in cases:
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0)); listener.listen(1); listener.settimeout(5)
        received = []
        def serve():
            with listener.accept()[0] as connection:
                connection.settimeout(5)
                received.append(json.loads(connection.makefile('rb').readline()))
                # JSON errors must be printed intact AND result in a failing process exit.
                connection.sendall(b'{"ok":false,"error":"fixture rejection"}\n')
        worker = threading.Thread(target=serve)
        worker.start()
        command = [args.cli, *arguments, '--socket', f'tcp://127.0.0.1:{listener.getsockname()[1]}', '--json']
        result = subprocess.run(command, capture_output=True, text=True, timeout=5)
        worker.join(timeout=5)
        assert not worker.is_alive()
        assert received == [expected], (arguments, received, expected, result.stderr)
        assert result.returncode != 0 and json.loads(result.stdout)['ok'] is False
print(f'PASS: {len(cases)} CLI request serializations and JSON failure exit status')
