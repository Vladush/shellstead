"""Actual GUI auto-launches a detached daemon, then reconnects after GUI exit."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
from mux_integration import eventually

p=argparse.ArgumentParser();p.add_argument('--app',required=True);p.add_argument('--cli',required=True)
p.add_argument('--tcp-only',action='store_true');p.add_argument('--output',required=True);a=p.parse_args()
out=Path(a.output).resolve();out.mkdir(parents=True,exist_ok=True)
with tempfile.TemporaryDirectory(prefix='agx-launch-') as d:
    socket=str(Path(d)/'shellstead.sock');token=Path(d)/'shellstead.token';ready=Path(socket+'.ready.json')
    endpoint=None
    def cli(*arguments):
        cmd=[str(Path(a.cli).resolve()),*arguments,'--socket',endpoint,'--json']
        if a.tcp_only:cmd+=['--token-file',str(token)]
        r=subprocess.run(cmd,capture_output=True,text=True,timeout=8)
        assert r.returncode==0,(r.stdout,r.stderr);return json.loads(r.stdout)['result']
    try:
        for i in range(2):
            cmd=[str(Path(a.app).resolve()),'--socket',socket,'--quit-after','900','--screenshot',str(out/f'launcher-{i}.png')]
            if a.tcp_only:cmd+=['--tcp-only']
            r=subprocess.run(cmd,capture_output=True,text=True,timeout=18)
            (out/f'launcher-{i}.log').write_text(r.stdout+r.stderr)
            assert r.returncode==0,(r.returncode,r.stderr)
            assert ready.exists(),Path(socket+'.log').read_text()
            endpoint=json.loads(ready.read_text())['socket']
            sessions=cli('tree')['tree']['workspaces'][0]['sessions']
            if i==0:
                sid=sessions[0]['id']
                if os.name!='nt':
                    cli('session','type',"AUTO_RESTORE=alive; printf 'AUTO_PID=%s\\n' \"$$\"\n")
                    pid=eventually(lambda:re.search(r'(?m)^AUTO_PID=(\d+)\s*$',cli('session','text')['text'])).group(1)
            else:
                assert sessions[0]['id']==sid
                if os.name!='nt':
                    cli('session','type',"printf 'AUTO=%s PID=%s\\n' \"$AUTO_RESTORE\" \"$$\"\n")
                    eventually(lambda:re.search(r'(?m)^AUTO=alive PID='+pid+r'\s*$',cli('session','text')['text']))
        print('PASS: actual GUI auto-launch and reattach preserve the detached daemon and shell')
    finally:
        if endpoint:
            try:cli('daemon','stop')
            except Exception:pass
