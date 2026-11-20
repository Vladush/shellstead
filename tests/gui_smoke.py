"""Run a real Qt/QRhi GUI twice against the same daemon. Requires a graphical session."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from mux_integration import Host,eventually

p=argparse.ArgumentParser();p.add_argument('--daemon',required=True);p.add_argument('--cli',required=True)
p.add_argument('--driver',required=True);p.add_argument('--tcp-only',action='store_true');p.add_argument('--output',required=True)
p.add_argument('--webengine',choices=('auto','on','off'),default='auto')
a=p.parse_args();out=Path(a.output).resolve();out.mkdir(parents=True,exist_ok=True)
with tempfile.TemporaryDirectory(prefix='shellstead-gui-') as d:
    host=Host(a.daemon,a.cli,d,a.tcp_only)
    web_server=None; gui_env=os.environ.copy()
    try:
        disabled_values={'0','off','false','no','none','disable','disabled'}
        plugin_present=(Path(a.driver).resolve().parent/'webengine').is_dir()
        env_override=gui_env.get('SHELLSTEAD_WEBENGINE_PLUGIN','').strip().lower()
        if a.webengine=='off':
            gui_env['SHELLSTEAD_WEBENGINE_PLUGIN']='0'
            gui_env.pop('SHELLSTEAD_REQUIRE_WEBENGINE',None)
            want_web_server=False
        elif a.webengine=='on':
            gui_env['SHELLSTEAD_REQUIRE_WEBENGINE']='1'
            want_web_server=True
        else:
            want_web_server=(plugin_present or bool(env_override)) and env_override not in disabled_values
        if want_web_server:
            class Page(BaseHTTPRequestHandler):
                def do_GET(self):
                    body=b'<html><head><title>Shellstead URL</title></head><body>URL overlay loaded</body></html>'
                    self.send_response(200);self.send_header('Content-Type','text/html');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
                def log_message(self,*args):pass
            web_server=ThreadingHTTPServer(('127.0.0.1',0),Page)
            threading.Thread(target=web_server.serve_forever,daemon=True).start()
            gui_env['SHELLSTEAD_TEST_URL']=f'http://127.0.0.1:{web_server.server_port}/'
        sid=host.sessions()[0]['id']
        # Populate the live dashboard and companion hierarchy before exercising QML.
        host.command('session','rename','work / shell')
        host.command('session','companion','new','--name','watcher','--no-select')
        for i in range(8):
            other=host.command('session','new','--name',f'agent {i+1}','--no-select')['result']['id']
            host.command('session','status',['active','blocked','completed','idle'][i%4],'--target',other)
            host.command('session','type',f'echo dashboard_{i+1}\n','--target',other)
        if os.name!='nt':
            host.command('session','type',"SURVIVOR=gui_restart; printf 'GUI_PID=%s\\n' \"$$\"\n")
            pid=eventually(lambda:re.search(r'(?m)^GUI_PID=(\d+)\s*$',host.text())).group(1)
        def gui(mode):
            result=subprocess.run([str(Path(a.driver).resolve()),host.endpoint,str(host.token_path),str(out/mode),mode],
                                  capture_output=True,text=True,timeout=60,env=gui_env)
            (out/(mode+'.log')).write_text(result.stdout+result.stderr)
            assert result.returncode==0,(result.returncode,result.stdout,result.stderr)
            assert 'QML' not in result.stderr and 'Cannot assign' not in result.stderr,result.stderr
            print(result.stdout.strip())
        gui('exercise')
        assert host.process.poll() is None
        # No GUI is alive now, but the daemon owns both shell and VT screen.
        host.command('session','type','echo output_while_gui_closed\n','--pane','left')
        eventually(lambda:re.search(r'(?m)^output_while_gui_closed\s*$',host.text(pane='left')))
        gui('reconnect')
        assert host.sessions()[0]['id']==sid
        if os.name!='nt':
            host.command('session','type',"printf 'LIVE=%s PID=%s\\n' \"$SURVIVOR\" \"$$\"\n",'--pane','left')
            eventually(lambda:re.search(r'(?m)^LIVE=gui_restart PID='+pid+r'\s*$',host.text(pane='left')))
        print('PASS: GUI restart preserves session ID, shell PID/variables and output produced while disconnected')
    finally:
        if web_server:web_server.shutdown();web_server.server_close()
        host.stop()

with tempfile.TemporaryDirectory(prefix='shellstead-gui-layout-') as layout_dir:
    host=Host(a.daemon,a.cli,layout_dir,a.tcp_only)
    try:
        ws_ops=host.command('workspace','new','ops')['result']['id']
        ops_root=host.command('session','new','--workspace',ws_ops,'--name','ops-root')['result']['id']
        host.command('session','companion','new','--name','watcher','--no-select','--target',ops_root)
        host.command('session','companion','new','--name','metrics','--no-select','--target',ops_root)
        ws_tail=host.command('workspace','new','tail')['result']['id']
        host.command('session','new','--workspace',ws_tail,'--name','trailing-shell')
        def run_layout_gui(mode, label):
            result=subprocess.run([str(Path(a.driver).resolve()),host.endpoint,str(host.token_path),str(out/label),mode],
                                  capture_output=True,text=True,timeout=60,env=gui_env)
            (out/(label+'.log')).write_text(result.stdout+result.stderr)
            assert result.returncode==0,(label,result.returncode,result.stdout,result.stderr)
            assert 'QML' not in result.stderr and 'Cannot assign' not in result.stderr,result.stderr
            print(result.stdout.strip())
        run_layout_gui('persist-setup','persist-setup')
        run_layout_gui('persist-verify','persist-reconnect')
        # Restart the daemon from scratch to verify full layout restoration across regenerated UUIDs.
        host.stop()
        host=Host(a.daemon,a.cli,layout_dir,a.tcp_only)
        run_layout_gui('persist-verify','persist-restart')
        print('PASS: full GUI and workspace layout persists across both live reconnect and full daemon restart')
    finally:
        host.stop()
