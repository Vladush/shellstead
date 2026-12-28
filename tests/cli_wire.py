"""Check CLI request serialization independently of our host."""
import argparse
import json
import os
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
    # A relative --cwd means the directory of the caller. The CLI sends it absolute,
    # because the daemon would resolve it against its own working directory.
    (['session', 'new', '--cwd', '.'], {'cmd':'session.new','target':'active','args':{'cwd':os.getcwd()}}),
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
    # ---- inter-agent messaging (msg domain) ----
    (['msg', 'send', 'hello', '--target', 'abc'],
     {'cmd': 'msg.send', 'target': 'abc', 'args': {'text': 'hello'}}),
    (['msg', 'send', '--text', 'alias', '--target', 'abc'],
     {'cmd': 'msg.send', 'target': 'abc', 'args': {'text': 'alias'}}),
    (['msg', 'broadcast', '--text', 'alias'],
     {'cmd': 'msg.broadcast', 'args': {'text': 'alias'}}),
    (['msg', 'send', '--stdin', '--target', 'abc', '--pane-id', 'p1', '--reply-to', 'm0'],
     {'cmd': 'msg.send', 'target': 'abc', 'args': {'text': 'piped', 'paneID': 'p1', 'replyTo': 'm0'}}),
    (['msg', 'broadcast', 'all-hands', '--scope', 'workspace'],
     {'cmd': 'msg.broadcast', 'args': {'text': 'all-hands', 'scope': 'workspace'}}),
    (['msg', 'broadcast', 'all-hands', '--targets', 'a', 'b', '--exclude-sender'],
     {'cmd': 'msg.broadcast', 'args': {'text': 'all-hands', 'targets': ['a', 'b'], 'excludeSender': True}}),
    (['msg', 'broadcast', 'all-hands', '--targets', 'a', '--include-sender'],
     {'cmd': 'msg.broadcast', 'args': {'text': 'all-hands', 'targets': ['a'], 'excludeSender': False}}),
    (['msg', 'read', '--target', 'abc', '--pane-id', 'p1', '--limit', '10', '--ack'],
     {'cmd': 'msg.read', 'target': 'abc', 'args': {'paneID': 'p1', 'limit': 10, 'ack': True}}),
    (['msg', 'read', '--target', 'abc', '--from', 'sender1', '--reply-to', 'm1'],
     {'cmd': 'msg.read', 'target': 'abc', 'args': {'fromSession': 'sender1', 'replyTo': 'm1'}}),
    (['msg', 'ack', 'm1', 'm2', '--target', 'abc', '--pane-id', 'p1'],
     {'cmd': 'msg.ack', 'target': 'abc', 'args': {'paneID': 'p1', 'ids': ['m1', 'm2']}}),
    (['msg', 'wait', '--target', 'abc', '--pane-id', 'p1', '--timeout-ms', '250', '--ack'],
     {'cmd': 'msg.wait', 'target': 'abc', 'args': {'paneID': 'p1', 'timeoutMs': 250, 'ack': True}}),
    (['msg', 'wait', '--target', 'abc', '--reply-to', 'm1', '--from', 'sender1', '--limit', '2'],
     {'cmd': 'msg.wait', 'target': 'abc', 'args': {'replyTo': 'm1', 'fromSession': 'sender1', 'limit': 2}}),
    # ---- session wait ----
    (['session', 'wait', 'completed', '--target', 'abc', '--timeout-ms', '300'],
     {'cmd': 'session.wait', 'target': 'abc', 'args': {'status': 'completed', 'timeoutMs': 300}}),
]

# Inter-agent defaults depend on the Shellstead environment: strip it so the host
# running the suite cannot leak a caller session/pane into serialization.
base_env = {key: value for key, value in os.environ.items() if not key.startswith('SHELLSTEAD_')}
stdin_for = {
    ('msg', 'send', '--stdin', '--target', 'abc', '--pane-id', 'p1', '--reply-to', 'm0'): 'piped',
}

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
        result = subprocess.run(command, capture_output=True, text=True, timeout=5, env=base_env,
                                input=stdin_for.get(tuple(arguments)))
        worker.join(timeout=5)
        assert not worker.is_alive()
        assert received == [expected], (arguments, received, expected, result.stderr)
        assert result.returncode != 0 and json.loads(result.stdout)['ok'] is False
print(f'PASS: {len(cases)} CLI request serializations and JSON failure exit status')
