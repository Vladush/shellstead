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
with tempfile.TemporaryDirectory(prefix='shellstead-launch-') as d:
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
            assert 'App info not found' not in r.stderr and 'Could not register app ID' not in r.stderr,r.stderr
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
        # Closing a logical window closes its native viewer and Quick window.
        second=cli('window','new')['id']
        viewer=subprocess.Popen([str(Path(a.app).resolve()),'--socket',endpoint,'--window',second,'--no-start',
                                 *(['--token-file',str(token)] if a.tcp_only else [])],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        try:
            def attached():
                cmd=[str(Path(a.cli).resolve()),'rpc','window.resize','--target',second,'--args','{"width":1000,"height":700}',
                     '--socket',endpoint,'--json',*(['--token-file',str(token)] if a.tcp_only else [])]
                return subprocess.run(cmd,capture_output=True,timeout=5).returncode==0
            eventually(attached)
            cli('rpc','quick','--args',json.dumps({'window':second,'mode':'on'}))
            cli('rpc','window.select','--target',second)
            cli('rpc','window.close','--target',second)
            viewer_out,viewer_err=viewer.communicate(timeout=8)
            (out/'viewer.log').write_text(viewer_out+viewer_err)
            assert viewer.returncode==0,(viewer.returncode,viewer_err)
            assert 'App info not found' not in viewer_err and 'Could not register app ID' not in viewer_err,viewer_err
            assert cli('tree')['tree']['workspaces'][0]['sessions'][0]['id']==sid
        finally:
            if viewer.poll() is None:viewer.kill();viewer.wait()
        print('PASS: actual GUI auto-launch and reattach preserve the detached daemon and shell')
    finally:
        if endpoint:
            try:cli('daemon','stop')
            except Exception:pass
