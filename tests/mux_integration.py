"""Real daemon/CLI/PTYS: multiple surfaces, interactive futures, live VT ownership."""
import argparse
import json
import os
from pathlib import Path
import queue
import re
import shlex
import socket
import subprocess
import sys
import tempfile
import threading
import time


def eventually(fn, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = fn()
        if value:
            return value
        time.sleep(.035)
    raise AssertionError('condition timed out')


class Host:
    def __init__(self, binary, cli, directory, tcp_only, restore='layout'):
        self.root = Path(directory)
        self.cli = str(Path(cli).resolve())
        self.token_path = self.root / 'shellstead.token'
        self.log = (self.root / 'daemon.log').open('a+', encoding='utf8')
        self.process = subprocess.Popen([str(Path(binary).resolve()), '--socket', str(self.root/'shellstead.sock'),
            '--tcp-port', '0', '--token-file', str(self.token_path), '--layout-file', str(self.root/'layout.json'),
            '--restore-mode', restore, '--cwd', str(self.root), *(['--tcp-only'] if tcp_only else []),
            '--', *([os.environ.get('COMSPEC','cmd.exe'), '/D', '/Q'] if os.name == 'nt' else ['/bin/sh','-i'])],
            stdout=subprocess.PIPE, stderr=self.log, text=True, encoding='utf8')
        q = queue.Queue()
        threading.Thread(target=lambda: q.put(self.process.stdout.readline()), daemon=True).start()
        try:
            line = q.get(timeout=15)
            assert line, 'daemon exited before readiness'
            ready = json.loads(line)
            self.port = ready['tcp_port']
            self.token = self.token_path.read_text().strip()
            self.endpoint = ready['socket']
            self.auth = ['--socket', self.endpoint]
            if tcp_only:
                self.auth += ['--token-file', str(self.token_path)]
        except BaseException:
            self.stop(); print((self.root/'daemon.log').read_text(), file=sys.stderr); raise

    def connect(self, cmd, args=None, target=None):
        request = {'cmd': cmd, 'token': self.token}
        if args is not None:
            request['args'] = args
        if target is not None:
            request['target'] = target
        c = socket.create_connection(('127.0.0.1', self.port), timeout=10)
        c.sendall(json.dumps(request).encode() + b'\n')
        return c

    def rpc(self, cmd, args=None, target=None, ok=True):
        with self.connect(cmd, args, target) as c:
            result = json.loads(c.makefile('rb').readline())
        assert result['ok'] == ok, (cmd, result)
        return result.get('result', {}) if ok else result

    def command(self, *args, expected=0, stdin=None):
        p = subprocess.run([self.cli, *args, *self.auth, '--json'], input=stdin, capture_output=True,
                           text=True, encoding='utf8', timeout=15)
        assert p.returncode == expected, (args, p.returncode, p.stdout, p.stderr)
        return json.loads(p.stdout)

    def cli_start(self, *args):
        return subprocess.Popen([self.cli, *args, *self.auth, '--json'], stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, stdin=subprocess.PIPE, text=True, encoding='utf8')

    def sessions(self):
        return [s for ws in self.rpc('tree')['tree']['workspaces'] for s in ws['sessions']]

    def text(self, target='active', pane=None):
        return self.rpc('session.text', {'pane': pane} if pane else {}, target)['text']

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(6)
            except subprocess.TimeoutExpired:
                self.process.kill(); self.process.wait(); raise
        if self.process.stdout: self.process.stdout.close()
        self.log.close()


def wheel_routing(host):
    """End-to-end daemon routing for Amended Approach A (POSIX VT fixtures)."""
    if os.name == 'nt':
        return  # Windows ConPTY SGR passthrough is a documented manual gate.
    def child(code, name):
        sid = host.command('session', 'new', '--command',
                           shlex.join([sys.executable, '-u', '-c', code]), '--name', name)['result']['id']
        eventually(lambda: 'READY' in host.text(sid))
        pane = next(s for s in host.sessions() if s['id'] == sid)['surfaces'][0]['paneID']
        return sid, pane
    def hex_for(sid):
        return eventually(lambda: (lambda m: m.group(1) if m else None)(
            re.search(r'WHEEL=([0-9a-f]+)', host.text(sid))))
    mouse_code = ("import os,tty;tty.setraw(0);"
                  "os.write(1,b'\\x1b[?1049h\\x1b[?1000h\\x1b[?1006hREADY');"
                  "d=os.read(0,64);os.write(1,b'\\r\\nWHEEL='+d.hex().encode()+b'\\r\\n');os.read(0,1)")
    # SGR mouse tracking: wheel-up is button 64 (negative rows).
    msid, mpane = child(mouse_code, 'wheel-mouse')
    routed = host.rpc('shellstead.wheel', {'rows': -1, 'x': 0, 'y': 0, 'cellWidth': 8, 'cellHeight': 18}, mpane)
    assert routed['route'] == 'mouse' and routed['rows'] == -1, routed
    assert hex_for(msid).startswith('1b5b3c3634'), hex_for(msid)  # ESC [ < 6 4
    host.command('session', 'close', '--target', msid)
    # Alternate screen + 1007 (default on): up is ESC [ A; DECCKM gives ESC O A.
    normal_code = ("import os,tty;tty.setraw(0);os.write(1,b'\\x1b[?1049hREADY');"
                   "d=os.read(0,8);os.write(1,b'\\r\\nWHEEL='+d.hex().encode()+b'\\r\\n');os.read(0,1)")
    nsid, npane = child(normal_code, 'wheel-alt')
    routed = host.rpc('shellstead.wheel', {'rows': -1}, npane)
    assert routed['route'] == 'alt_scroll', routed
    assert '1b5b41' in hex_for(nsid), hex_for(nsid)  # ESC [ A
    host.command('session', 'close', '--target', nsid)
    app_code = ("import os,tty;tty.setraw(0);os.write(1,b'\\x1b[?1049h\\x1b[?1hREADY');"
                "d=os.read(0,8);os.write(1,b'\\r\\nWHEEL='+d.hex().encode()+b'\\r\\n');os.read(0,1)")
    asid, apane = child(app_code, 'wheel-decckm')
    routed = host.rpc('shellstead.wheel', {'rows': -1}, apane)
    assert routed['route'] == 'alt_scroll', routed
    assert '1b4f41' in hex_for(asid), hex_for(asid)  # ESC O A
    host.command('session', 'close', '--target', asid)
    # Shift+wheel forces viewport even while mouse tracking is active: no app bytes.
    ssid, spane = child(mouse_code, 'wheel-shift')
    routed = host.rpc('shellstead.wheel', {'rows': -1, 'mods': 1, 'x': 0, 'y': 0,
                                           'cellWidth': 8, 'cellHeight': 18}, spane)
    assert routed['route'] == 'viewport', routed
    time.sleep(.15)
    assert 'WHEEL=' not in host.text(ssid), 'Shift override must not deliver mouse input'
    host.command('session', 'close', '--target', ssid)
    # Missing geometry under mouse tracking is a domain error.
    gsid, gpane = child(mouse_code, 'wheel-geometry')
    missing = host.rpc('shellstead.wheel', {'rows': -1}, gpane, ok=False)
    assert missing.get('code') == 'geometry_required', missing
    host.command('session', 'close', '--target', gsid)
    # Modifiers on alt-scroll must not change the plain arrow bytes.
    modsid, modpane = child(normal_code, 'wheel-alt-mods')
    routed = host.rpc('shellstead.wheel', {'rows': -1, 'mods': 2}, modpane)
    assert routed['route'] == 'alt_scroll', routed
    assert '1b5b41' in hex_for(modsid), hex_for(modsid)  # Ctrl+wheel must stay ESC [ A
    host.command('session', 'close', '--target', modsid)
    # Concurrent close/resize safety: record real routes; do not swallow errors.
    csid, cpane = child(mouse_code, 'wheel-race')
    pre = host.rpc('shellstead.wheel', {'rows': -1, 'x': 0, 'y': 0, 'cellWidth': 8, 'cellHeight': 18}, cpane)
    assert pre['route'] == 'mouse', pre
    results, unexpected = [], []
    def wheel_raw(args):
        with host.connect('shellstead.wheel', args, cpane) as connection:
            return json.loads(connection.makefile('rb').readline())
    def hammer():
        for index in range(24):
            try:
                results.append(wheel_raw({'rows': -1 if index % 2 == 0 else 1,
                                          'x': 0, 'y': 0, 'cellWidth': 8, 'cellHeight': 18}))
            except Exception as error:
                unexpected.append(repr(error))
    worker = threading.Thread(target=hammer)
    worker.start()
    host.rpc('shellstead.resize', {'cols': 100, 'rows': 30}, cpane)
    host.command('session', 'close', '--target', csid)
    worker.join(timeout=5)
    assert not worker.is_alive(), 'wheel burst did not finish during pane close'
    assert not unexpected, unexpected
    successes = [reply for reply in results if reply.get('ok')]
    failures = [reply for reply in results if not reply.get('ok')]
    assert successes, results
    assert all(reply.get('code') == 'pane_unavailable' for reply in failures), failures
    after = wheel_raw({'rows': -1, 'x': 0, 'y': 0, 'cellWidth': 8, 'cellHeight': 18})
    assert after.get('ok') is False and after.get('code') == 'pane_unavailable', after
    assert host.rpc('tree'), 'daemon must stay responsive after concurrent wheel/close'
    # Missing panes carry the stable pane_unavailable code.
    absent = host.rpc('shellstead.wheel', {'rows': -1}, 'no-such-pane', ok=False)
    assert absent.get('code') == 'pane_unavailable', absent
    # Exited pane: viewport scroll stays available (scrollback review).
    esid = host.command('session', 'new', '--command', 'exit 0', '--name', 'wheel-exited',
                        '--no-select')['result']['id']
    def surface_exited(session_id):
        node = next((s for s in host.sessions() if s['id'] == session_id), None)
        return bool(node and node['surfaces'] and node['surfaces'][0]['exited'])
    eventually(lambda: surface_exited(esid))
    epane = next(s for s in host.sessions() if s['id'] == esid)['surfaces'][0]['paneID']
    exited_view = host.rpc('shellstead.wheel', {'rows': -1}, epane)
    assert exited_view['route'] == 'viewport' and exited_view['rows'] == -1, exited_view
    host.command('session', 'close', '--target', esid)
    # Exited pane with retained mouse tracking: PTY-write routes are pane_unavailable.
    track_exit = ("import os,tty,time;tty.setraw(0);"
                  "os.write(1,b'\\x1b[?1049h\\x1b[?1000h\\x1b[?1006hREADY');time.sleep(0.2)")
    tsid, tpane = child(track_exit, 'wheel-exited-tracking')
    eventually(lambda: surface_exited(tsid))
    exited_mouse = host.rpc('shellstead.wheel', {'rows': -1, 'x': 0, 'y': 0,
                                                 'cellWidth': 8, 'cellHeight': 18}, tpane, ok=False)
    assert exited_mouse.get('code') == 'pane_unavailable', exited_mouse
    host.command('session', 'close', '--target', tsid)
    print('PASS: shellstead.wheel daemon routing (SGR, alt+1007/DECCKM, modifiers, Shift, '
          'geometry, exited/missing pane, race)')


def run(opts):
    with tempfile.TemporaryDirectory(prefix='shellstead-mux-', ignore_cleanup_errors=True) as d:
        host = Host(opts.daemon, opts.cli, d, opts.tcp_only)
        children = []
        try:
            sid = host.sessions()[0]['id']
            eol = '\r\n' if os.name == 'nt' else '\n'
            anchor = host.command('events','read')['result']['events']
            host.command('session','type','echo mux_ready' + eol)
            eventually(lambda: re.search(r'(?m)^mux_ready\s*$', host.text()))
            if os.name != 'nt':
                checks = ' && '.join('[ -n "$SHELLSTEAD_'+k+'" ]'
                    for k in ('SOCKET','SESSION_ID','PANE_ID','TOKEN_FILE'))
                host.command('session','type',checks+" && printf 'ENV_%s\\n' OK\n")
                eventually(lambda: re.search(r'(?m)^ENV_OK\s*$', host.text()))
            viewer = host.rpc('shellstead.attach')
            client = viewer['client']
            def snapshot(frames=()):
                return host.rpc('shellstead.snapshot', {'client':client,'frames':list(frames)})
            pane = host.sessions()[0]['surfaces'][0]['paneID']
            first = snapshot([{'id':pane}])['frames'][0]
            assert len(first['lines']) == first['rows'] and first['full']
            assert 'mux_ready' in ''.join(c[0] for row in first['lines'] for c in row['cells'])
            rev = first['revision']
            def unchanged_frame():
                nonlocal rev
                delta = snapshot([{'id': pane, 'since': rev}])['frames'][0]
                if delta['revision'] != rev:
                    rev = delta['revision']
                    return None
                return delta
            unchanged = eventually(unchanged_frame)
            assert not unchanged['full'] and unchanged['lines'] == []
            # A second viewer always gets its own complete frame.
            other = host.rpc('shellstead.attach')['client']
            assert host.rpc('shellstead.snapshot',{'client':other,'frames':[{'id':pane}]})['frames'][0]['full']
            host.rpc('shellstead.detach',target=other)
            host.command('session','split','on','--axis','horizontal')
            host.command('session','type','echo split_ready' + eol,'--pane','right')
            eventually(lambda: re.search(r'(?m)^split_ready\s*$',host.text(pane='right')))
            assert not re.search(r'(?m)^split_ready\s*$',host.text(pane='left'))
            host.command('session','scratch','on')
            host.command('session','type','echo scratch_ready' + eol)
            eventually(lambda: re.search(r'(?m)^scratch_ready\s*$',host.text()))
            scratch_id = next(p['paneID'] for p in host.sessions()[0]['surfaces'] if p['kind']=='scratch')
            host.command('session','scratch','off'); host.command('session','scratch','on')
            assert next(p['paneID'] for p in host.sessions()[0]['surfaces'] if p['kind']=='scratch') == scratch_id
            host.command('session','scratch','off'); host.command('session','focus','left')
            child = host.command('session','companion','new','--name','logs','--no-select')['result']['id']
            assert host.sessions()[0]['companions'][0]['id'] == child
            host.command('session','status','blocked','--target',child)
            assert host.sessions()[0]['companions'][0]['status'] == 'blocked'
            ws = host.command('workspace','new','work')['result']['id']
            new = host.command('session','new','--name','build','--workspace',ws,'--no-select')['result']['id']
            assert len(host.sessions()) == 2
            host.command('quick','on'); host.command('quick','type','echo quick_ready' + eol)
            eventually(lambda: re.search(r'(?m)^quick_ready\s*$',host.command('quick','text')['result']['text']))
            quick_id = snapshot()['quickPane']; host.command('quick','off'); host.command('quick','on')
            assert snapshot()['quickPane'] == quick_id
            host.command('quick','off')
            # Overlay exit code is forwarded; the underlying shell and screen survive.
            before = host.text(pane='left')
            overlay = 'exit /b 7' if os.name == 'nt' else 'exit 7'
            result = host.command('overlay',overlay,expected=7)
            assert result['result']['overlay']['exitCode']==7 and host.text(pane='left')==before
            long_command = 'ping -n 20 127.0.0.1 > nul' if os.name=='nt' else 'sleep 20'
            opened = host.command('session','overlay','open',long_command)['result']
            wait = host.connect('shellstead.wait',target=opened['jobID'])
            time.sleep(.1); assert host.rpc('tree') # normal requests remain responsive
            wait.close()
            eventually(lambda: host.rpc('shellstead.overlay.result',target=opened['jobID'])['overlay']['result']=='cancelled')
            assert not host.sessions()[0]['overlay']
            # Actual CLI blocks for ask and pick. Only an attached viewer may answer.
            ask = host.cli_start('ask','Continue?','--input','line','--button','go=Continue'); children.append(ask)
            job = eventually(lambda: snapshot()['dialogs'])[0]
            assert ask.poll() is None
            host.rpc('shellstead.answer',{'client':'invalid','id':'go'},job['id'],ok=False)
            host.rpc('shellstead.answer',{'client':client,'id':'go','text':'typed answer'},job['id'])
            out,err=ask.communicate(timeout=5); assert ask.returncode==0,(out,err)
            assert json.loads(out)['result']['ask']['text']=='typed answer'
            pick=host.cli_start('pick','--prompt','Choose'); children.append(pick)
            pick.stdin.write('alpha\nbeta\n');pick.stdin.close();pick.stdin=None
            job=eventually(lambda:snapshot()['dialogs'])[0]
            host.rpc('shellstead.answer',{'client':client,'id':'beta'},job['id'])
            out,err=pick.communicate(timeout=5);assert pick.returncode==0,(out,err)
            assert json.loads(out)['result']['pick']['id']=='beta'
            cancel=host.cli_start('ask','Cancel me');children.append(cancel)
            job=eventually(lambda:snapshot()['dialogs'])[0]
            time.sleep(.1);cancel.terminate();cancel.wait(timeout=5)
            eventually(lambda:host.rpc('ask.result',target=job['id'])['ask']['result']=='cancelled')
            # Disconnecting the last viewer cancels a pending nonblocking prompt.
            opened=host.command('ask','Unattended','--no-block')['result']['id']
            host.rpc('shellstead.detach',target=client)
            eventually(lambda:host.rpc('ask.result',target=opened)['ask']['result']=='cancelled')
            # Live state after all viewers disconnect; prove shell-local variable + PID.
            if os.name!='nt':
                host.command('session','type',"SURVIVOR=retained; printf 'PID=%s\\n' \"$$\"\n",'--pane','left')
                baseline=eventually(lambda: re.search(r'(?m)^PID=(\d+)\s*$',host.text(pane='left'))).group(1)
                client=host.rpc('shellstead.attach')['client']
                host.command('session','type',"printf 'RESTORED=%s PID=%s\\n' \"$SURVIVOR\" \"$$\"\n",'--pane','left')
                eventually(lambda:re.search(r'(?m)^RESTORED=retained PID='+baseline+r'\s*$',host.text(pane='left')))
                # Damage updates preserve true color, wide graphemes and cursor position.
                host.rpc('shellstead.resize',{'cols':80,'rows':24},pane)
                host.command('session','type',"printf '\\033[2J\\033[H\\033[38;2;12;34;56m界é\\033[0m'\n",'--pane','left')
                eventually(lambda:host.text(pane='left').startswith('界é'))
                frame=snapshot([{'id':pane}])['frames'][0]
                cells=frame['lines'][0]['cells'];assert cells[0][:2]==['界',0x0c2238],cells[:4]
                assert cells[0][4]==1 and cells[1][4]==2 and cells[2][0]=='é'
                # Child in raw mode records application-cursor + bracketed paste bytes.
                code="import os,tty;tty.setraw(0);os.write(1,b'\\x1b[?1h\\x1b[?2004hREADY');data=b''\nwhile len(data)<19:data+=os.read(0,19-len(data))\nos.write(1,b'\\r\\nHEX='+data.hex().encode()+b'\\r\\n')"
                cmd=shlex.join([sys.executable,'-u','-c',code])
                key_sid=host.command('session','new','--command',cmd,'--name','keyboard')['result']['id']
                eventually(lambda:'READY' in host.text(key_sid))
                key_pane=next(s for s in host.sessions() if s['id']==key_sid)['surfaces'][0]['paneID']
                host.rpc('shellstead.key',{'key':'Up'},key_pane)
                host.rpc('shellstead.paste',{'text':'x\nyz'},key_pane)
                eventually(lambda:'HEX=1b4f411b5b3230307e780a797a1b5b3230317e' in host.text(key_sid))
                host.command('session','close','--target',key_sid)
                # A single-line paste must not emit bracketed framing even when
                # the foreground program reports mode 2004.
                plain_code="import os,tty;tty.setraw(0);os.write(1,b'\\x1b[?2004hREADY');data=b''\nwhile len(data)<3:data+=os.read(0,3-len(data))\nos.write(1,b'\\r\\nPLAIN='+data.hex().encode()+b'\\r\\n')"
                plain_sid=host.command('session','new','--command',shlex.join([sys.executable,'-u','-c',plain_code]),'--name','paste-plain')['result']['id']
                eventually(lambda:'READY' in host.text(plain_sid))
                plain_pane=next(s for s in host.sessions() if s['id']==plain_sid)['surfaces'][0]['paneID']
                host.rpc('shellstead.paste',{'text':'abc'},plain_pane)
                eventually(lambda:'PLAIN=616263' in host.text(plain_sid))
                host.command('session','close','--target',plain_sid)
            else:
                client=host.rpc('shellstead.attach')['client']
            wheel_routing(host)
            host.command('session','select','--target',sid)
            events=host.command('events','read','--run',anchor['run'],'--after',str(anchor['next']))['result']['events']
            again=host.command('events','read','--run',anchor['run'],'--after',str(anchor['next']))['result']['events']
            # A coalesced tree event can arrive between independent reads.
            # Already-published events remain immutable for either reader.
            assert events['run']==again['run'] and events['next']<=again['next']
            assert again['items'][:len(events['items'])]==events['items']
            assert any(e['kind']=='status' for e in events['items'])
            # Explicit session IDs route across windows; Quick Terminal is presented in one window.
            second=host.rpc('window.new')['id']
            second_view=host.rpc('shellstead.attach',{'window':second})['client']
            second_sid=host.rpc('tree',{'window':second})['tree']['workspaces'][0]['sessions'][0]['id']
            host.command('session','status','blocked','--target',second_sid)
            assert host.rpc('tree',{'window':second})['tree']['workspaces'][0]['sessions'][0]['status']=='blocked'
            host.rpc('quick',{'mode':'show','window':second})
            assert not snapshot()['quickVisible']
            assert host.rpc('shellstead.snapshot',{'window':second,'client':second_view})['quickVisible']
            host.rpc('quick',{'mode':'hide'});host.rpc('shellstead.detach',target=second_view)
            # Parent close also cancels companion overlays and fixes selection.
            host.command('session','select','--target',child)
            job=host.command('session','overlay','open',long_command)['result']['jobID']
            host.command('session','close','--target',sid)
            assert host.rpc('shellstead.overlay.result',target=job)['overlay']['result']=='cancelled'
            assert len(host.sessions())==1 and host.sessions()[0]['id']==new and host.sessions()[0]['active']
            # Quick Phase 1/2: daemon-wide prefs, activation token, close, promotion.
            prefs = host.rpc('quick.prefs', {'widthPercent': 55, 'pinned': True})['quick']
            assert prefs['widthPercent'] == 55 and prefs['pinned'] is True and prefs['heightPercent'] == 48
            assert host.rpc('quick.prefs', {'heightPercent': 10}, ok=False)['error']
            assert host.rpc('quick.prefs', {'hotkey': 'bad\tkey'}, ok=False)['error']
            assert host.rpc('quick.prefs', {})['quick']['heightPercent'] == 48
            def prefs_persisted():
                try:
                    return json.loads((Path(d)/'layout.json').read_text(encoding='utf8'))['quick']['widthPercent'] == 55
                except (PermissionError, FileNotFoundError, json.JSONDecodeError, KeyError):
                    return False
            eventually(prefs_persisted)
            first_window = host.rpc('window.list')['selected']
            assert next(w for w in host.rpc('window.list')['windows'] if w['id'] == first_window)['clients'] >= 1
            host.rpc('quick', {'mode': 'show', 'window': first_window, 'activationToken': 'itok-1'})
            qsnap = host.rpc('shellstead.snapshot', {'client': client, 'window': first_window})
            assert qsnap['quickVisible'] and qsnap['quickActivationToken'] == 'itok-1' and qsnap['quickActivationSeq'] >= 1
            assert qsnap['quickPrefs']['widthPercent'] == 55 and qsnap['quickStatus'] == 'idle'
            quick_pane = qsnap['quickPane']; assert quick_pane
            host.rpc('quick.type', {'text': 'echo promote_marker' + eol})
            eventually(lambda: 'promote_marker' in host.rpc('quick.text')['text'])
            promoted = host.command('quick','promote','--name','promoted','--no-select','--window',first_window)['result']
            assert promoted['paneID'] == quick_pane
            assert host.rpc('shellstead.snapshot', {'client': client, 'window': first_window})['quickPane'] == ''
            node = next(s for s in host.sessions() if s['id'] == promoted['id'])
            assert node['name'] == 'promoted' and not node['active']
            assert node['surfaces'][0]['paneID'] == quick_pane and node['surfaces'][0]['role'] == 'left'
            eventually(lambda: 'promote_marker' in host.rpc('session.text', {}, promoted['id'])['text'])
            if os.name != 'nt':
                # The promoted shell keeps the session id it was spawned with.
                host.rpc('session.type', {'text': "printf 'PROMOTED_SID=%s\\n' \"$SHELLSTEAD_SESSION_ID\"\n", 'pane': 'quick'}, promoted['id'])
                eventually(lambda: re.search(r'(?m)^PROMOTED_SID=' + promoted['id'] + r'\s*$',
                    host.rpc('session.text', {'pane': 'left'}, promoted['id'])['text']))
            host.rpc('session.type', {'text': 'echo promoted_quick' + eol, 'pane': 'quick'}, promoted['id'])
            eventually(lambda: re.search(r'(?m)^promoted_quick\s*$',
                host.rpc('session.text', {'pane': 'left'}, promoted['id'])['text']))
            host.command('quick','close','--window',first_window)
            host.command('quick','close','--window',first_window)
            assert host.rpc('quick.text', ok=False)['error'] == 'quick terminal has not been opened'
            def layout_saved():
                try:
                    saved = json.loads((Path(d) / 'layout.json').read_text(encoding='utf8'))
                except (PermissionError, FileNotFoundError, json.JSONDecodeError):
                    return False
                return saved['windows'][0]['workspaces'][1]['sessions'][0]['name'] == 'build'
            eventually(layout_saved)
            if os.name!='nt':
                startup="printf 'started\\n' >> starts.txt; exec /bin/sh -i"
                host.command('session','new','--name','startup','--command',startup,'--no-select')
                eventually(lambda:(Path(d)/'starts.txt').exists())
            host.command('daemon','stop');host.process.wait(timeout=8)
            assert host.process.returncode==0
            host.stop()
            # Daemon restart restores the saved tree with fresh shell IDs (Mode 1).
            restored=Host(opts.daemon,opts.cli,d,opts.tcp_only)
            try:
                assert restored.sessions()[0]['name']=='build' and restored.sessions()[0]['id']!=new
                assert restored.rpc('quick.prefs', {})['quick']['widthPercent']==55
                restored.command('session','type','echo layout_restored' + eol)
                eventually(lambda:re.search(r'(?m)^layout_restored\s*$',restored.text()))
                if os.name!='nt': assert (Path(d)/'starts.txt').read_text().splitlines()==['started']
            finally:restored.stop()
            if os.name!='nt':
                commands=Host(opts.daemon,opts.cli,d,opts.tcp_only,'commands')
                try:eventually(lambda:len((Path(d)/'starts.txt').read_text().splitlines())==2)
                finally:commands.stop()
            print('PASS: panes, frames, modal completion/cancellation, live shell, layout restore, events')
        finally:
            for child in children:
                if child.poll() is None:child.kill();child.wait()
                for stream in (child.stdin, child.stdout, child.stderr):
                    if stream and not stream.closed: stream.close()
            host.stop()

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--daemon',required=True);parser.add_argument('--cli',required=True);parser.add_argument('--tcp-only',action='store_true')
    run(parser.parse_args())
