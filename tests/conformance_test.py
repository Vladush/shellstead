#!/usr/bin/env python3
"""Registry-driven argument checks and real daemon lifecycle/state conformance."""
import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import re
import shlex
import socket
import statistics
import sys
import tempfile
import time
from jsonschema import Draft202012Validator
from mux_integration import Host, eventually

ROOT = Path(__file__).resolve().parent.parent
COMMANDS = json.loads((ROOT/'protocol/commands.json').read_text())['commands']


def validate_qml_commands():
    command_re = re.compile(r'controller\.command\(\s*"([^"]+)"\s*,\s*\{([^}]*)\}')
    arg_re = re.compile(r'(?:^|,)\s*(\w+)\s*:\s*([^,}]+)')
    literal_re = re.compile(r'^"([^"]*)"$')
    for qml in sorted((ROOT / 'src/gui/qml').glob('*.qml')):
        for line_no, line in enumerate(qml.read_text(encoding='utf-8').splitlines(), 1):
            for match in command_re.finditer(line):
                cmd, body = match.group(1), match.group(2)
                assert cmd in COMMANDS, f'{qml}:{line_no}: unknown QML command {cmd!r}'
                args_schema = COMMANDS[cmd].get('args', {})
                for arg_match in arg_re.finditer(body):
                    key, raw_value = arg_match.group(1), arg_match.group(2).strip()
                    assert key in args_schema, f'{qml}:{line_no}: unknown arg {key!r} for {cmd!r}'
                    value_match = literal_re.match(raw_value)
                    if value_match and 'enum' in args_schema[key]:
                        value = value_match.group(1)
                        allowed = args_schema[key]['enum']
                        assert value in allowed, (
                            f'{qml}:{line_no}: invalid {cmd} {key}={value!r}; expected one of {allowed}'
                        )


def run(opts):
    validate_qml_commands()
    covered = set()
    with tempfile.TemporaryDirectory(prefix='shellstead-conformance-') as directory:
        host = Host(opts.daemon, opts.cli, directory, opts.tcp_only)
        def call(cmd, args=None, target=None, ok=True):
            result = host.rpc(cmd, args, target, ok)
            if ok: Draft202012Validator(COMMANDS[cmd]['result']).validate(result)
            covered.add(cmd)
            return result
        def complete(connection):
            with connection, connection.makefile('rb') as stream:
                result = json.loads(stream.readline())
            assert result['ok'], result
            return result['result']
        try:
            sid = host.sessions()[0]['id']; pane_id = host.sessions()[0]['surfaces'][0]['paneID']
            for cmd, spec in COMMANDS.items():
                rejected = host.rpc(cmd, {'__unexpected': 1}, 'active', ok=False)
                assert rejected.get('code') == -32602, (cmd, rejected)
                for key in spec['args']:
                    rejected = host.rpc(cmd, {key: None}, 'active', ok=False)
                    assert rejected.get('code') == -32602, (cmd, key, rejected)
            assert host.rpc('unknown.command', ok=False)['code'] == -32601
            assert host.rpc('tree', target=42, ok=False)['code'] == -32602
            assert host.rpc('session.text', {'all':True,'lines':3},sid,ok=False)['code']==-32602
            assert host.rpc('session.new', {'env':{'IGNORED':'1'}},ok=False)['code']==-32602
            assert host.rpc('pick.open', {'items':[{'id':'x','label':42}]},ok=False)['code']==-32602
            assert host.rpc('session.status', {'status':'active','color':'bad'},sid,ok=False)['code']==-32602
            version = call('version'); assert version['app']=='shellstead' and version['protocol']==1
            assert host.command('workspace','list')['ok']
            assert host.command('session','flag','--value=false','--target',sid)['ok']
            call('tree'); call('window.list'); call('workspace.list'); call('session.list')
            anchor = call('events.read')['events']
            call('session.rename',{'name':'renamed'},sid)
            call('session.select',{},sid)
            call('session.split',{'mode':'on','axis':'horizontal'},sid)
            surfaces = host.sessions()[0]['surfaces']
            assert {p['position'] for p in surfaces} == {'top', 'bottom'}, surfaces
            right = surfaces[1]['paneID']
            call('session.focus',{'pane':'bottom'},sid)
            call('session.text',{'pane':'top'},sid)
            call('session.resize',{'splitRatio':.4},sid)
            call('session.scratch',{'mode':'show'},sid)
            assert host.sessions()[0]['scratch'] is True
            call('session.split',{'mode':'on','axis':'vertical'},sid)
            assert host.sessions()[0]['split'] is True and host.sessions()[0]['scratch'] is False
            surfaces = host.sessions()[0]['surfaces']
            assert {p['position'] for p in surfaces if p['role'] != 'scratch'} == {'left', 'right'}, surfaces
            call('session.scratch',{'mode':'show'},sid)
            call('session.go',{'pane':'left'},sid)
            call('session.type',{'text':'echo probe_ok\r\n' if os.name=='nt' else 'printf "probe_%s\\n" "ok"\n','pane':'left'},sid)
            eventually(lambda:'probe_ok' in host.text(sid,'left'))
            text_probe = call('session.text',{'lines':10,'pane':'left'},sid)
            assert text_probe['status'] == text_probe['paneStatus']
            call('session.status',{'status':'active','pane':'left'},sid)
            guarded = host.rpc('session.type',{'text':'echo guard_should_not_run\n','pane':'left','guardActive':True},sid,ok=False)
            assert guarded.get('code')=='pane_busy', guarded
            call('session.status',{'status':'idle','pane':'left'},sid)
            assert call('session.search',{'query':'probe_ok','pane':'left'},sid)['matches']
            for cmd,args in [('session.flag',{'value':True}),('session.tint',{'color':'#123abc'}),('session.context',{'text':'repo'}),('session.info',{'text':'task'})]: call(cmd,args,sid)
            for verb in ('open','update','close'): call('session.hud.'+verb,{} if verb=='close' else {'text':verb},sid)
            wait = host.connect('session.wait',{'status':'completed','timeoutMs':3000},sid)
            # A pending waiter must not block ordinary control traffic.
            began=time.monotonic();call('window.list');assert time.monotonic()-began<2
            call('session.status',{'status':'completed','pane':'left','color':'#123456'},sid)
            assert host.sessions()[0]['statusColor']=='#123456'
            complete(wait);covered.add('session.wait')
            call('session.wait',{'status':'completed'},sid)
            waiting=host.connect('session.wait',{'status':'blocked','timeoutMs':3000},sid);waiting.close()
            timed_wait=host.rpc('session.wait',{'status':'blocked','timeoutMs':25},sid,ok=False)
            assert timed_wait.get('code')=='timeout', timed_wait
            message=call('msg.send',{'text':'hello','paneID':right,'fromSession':sid,'fromPane':pane_id},sid)
            inbox=call('msg.read',{'paneID':right},sid)['messages'];assert inbox[0]['id']==message['id']
            call('msg.ack',{'paneID':right,'ids':[message['id']]},sid)
            assert not call('msg.read',{'paneID':right},sid)['messages']
            message2=call('msg.send',{'text':'hello-ack-1','paneID':right,'fromSession':sid,'fromPane':pane_id},sid)
            message3=call('msg.send',{'text':'hello-ack-2','paneID':right,'fromSession':sid,'fromPane':pane_id},sid)
            popped=call('msg.read',{'paneID':right,'limit':1,'ack':True},sid)
            assert [m['id'] for m in popped['messages']]==[message2['id']] and popped['acknowledged']==1
            popped2=call('msg.read',{'paneID':right,'ack':True},sid)
            assert [m['id'] for m in popped2['messages']]==[message3['id']] and popped2['acknowledged']==1
            empty_ack=call('msg.read',{'paneID':right,'ack':True},sid)
            assert empty_ack['messages']==[] and empty_ack['acknowledged']==0
            # msg.broadcast: explicit targets, sender exclusion, unknown target, unread metadata.
            bc=call('msg.broadcast',{'text':'broadcast-one','targets':[sid],'pane':'right','fromSession':sid,'fromPane':pane_id,'excludeSender':False},sid)
            assert bc['count']==1 and bc['delivered'][0]['session']==sid and bc['delivered'][0]['paneID']==right and bc['skipped']==[], bc
            node=next(item for item in host.sessions() if item['id']==sid)
            assert node['unreadMessages']>=1
            assert next(s for s in node['surfaces'] if s['paneID']==right)['unreadMessages']==1
            read=call('msg.read',{'paneID':right,'ack':True},sid)
            assert [m['id'] for m in read['messages']]==[bc['delivered'][0]['id']] and read['remaining']==0
            excluded=call('msg.broadcast',{'text':'broadcast-skip','targets':[sid],'pane':'right','fromSession':sid},sid)
            assert excluded['count']==0 and excluded['skipped']==[{'session':sid,'reason':'sender'}], excluded
            missing=call('msg.broadcast',{'text':'broadcast-missing','targets':['missing-session'],'fromSession':sid,'excludeSender':False},sid)
            assert missing['count']==0 and missing['skipped'][0]['reason']=='session_not_found', missing
            scoped=call('msg.broadcast',{'text':'broadcast-workspace','pane':'right','fromSession':sid,'excludeSender':False},sid)
            assert scoped['count']>=1 and any(d['session']==sid for d in scoped['delivered']), scoped
            call('msg.read',{'paneID':right,'ack':True},sid)
            # msg.read fromSession/replyTo filters, timestamps, and per-pane capacity.
            filtered_a=call('msg.send',{'text':'filter-a','paneID':right,'fromSession':'session-a','fromPane':'left'},sid)
            filtered_b=call('msg.send',{'text':'filter-b','paneID':right,'fromSession':'session-b','fromPane':'left','replyTo':filtered_a['id']},sid)
            assert isinstance(filtered_a['ts'],int) and filtered_a['ts']>0
            by_sender=call('msg.read',{'paneID':right,'fromSession':'session-a'},sid)
            assert [m['id'] for m in by_sender['messages']]==[filtered_a['id']] and by_sender['remaining']==2
            by_reply=call('msg.read',{'paneID':right,'replyTo':filtered_a['id']},sid)
            assert [m['id'] for m in by_reply['messages']]==[filtered_b['id']]
            drained=call('msg.read',{'paneID':right,'ack':True,'limit':1000},sid)
            assert len(drained['messages'])==2 and drained['remaining']==0
            for i in range(256): call('msg.send',{'text':f'cap-{i}','paneID':right},sid)
            overflow=host.rpc('msg.send',{'text':'cap-overflow','paneID':right},sid,ok=False)
            assert overflow.get('code')=='inbox_full', overflow
            capped=call('msg.read',{'paneID':right,'ack':True,'limit':1000},sid)
            assert len(capped['messages'])==256 and capped['remaining']==0
            # Blocking msg.wait + replyTo correlation + fromSession filter + timeout.
            correlated_id = message['id']
            wait_msg = host.connect('msg.wait',{'paneID':right,'replyTo':correlated_id,'ack':True,'timeoutMs':3000},sid)
            noise = call('msg.send',{'text':'unrelated','paneID':right,'fromSession':sid,'fromPane':pane_id},sid)
            corr = call('msg.send',{'text':'correlated-reply','paneID':right,'fromSession':sid,'fromPane':pane_id,'replyTo':correlated_id},sid)
            wres = complete(wait_msg); covered.add('msg.wait')
            assert [m['id'] for m in wres['messages']]==[corr['id']] and wres['acknowledged']==1 and not wres['timedOut']
            leftover = call('msg.read',{'paneID':right,'ack':True},sid)
            assert [m['id'] for m in leftover['messages']]==[noise['id']]
            wait_filtered = host.connect('msg.wait',{'paneID':right,'fromSession':'waiter-src','ack':True,'timeoutMs':3000},sid)
            call('msg.send',{'text':'wait-other','paneID':right,'fromSession':'other','fromPane':'left'},sid)
            call('msg.send',{'text':'wait-match','paneID':right,'fromSession':'waiter-src','fromPane':'left'},sid)
            filtered_wait = complete(wait_filtered)
            assert [m['text'] for m in filtered_wait['messages']]==['wait-match'] and filtered_wait['remaining']==1
            call('msg.read',{'paneID':right,'ack':True},sid)
            timed = call('msg.wait',{'paneID':right,'timeoutMs':25},sid)
            assert timed['timedOut'] is True and timed['messages']==[] and timed['remaining']==0
            compact_tree = call('tree',{'compact':True})['tree']
            compact_session = compact_tree['workspaces'][0]['sessions'][0]
            assert 'windows' not in compact_tree and compact_session['panes']
            assert 'unreadMessages' in compact_session and all('unreadMessages' in pane for pane in compact_session['panes'])
            first_txt = call('session.text',{'lines':20},sid)
            delta_txt = call('session.text',{'lines':20,'afterRevision':first_txt['revision']},sid)
            assert delta_txt['unchanged'] is True and delta_txt['text']=='' and delta_txt['revision']==first_txt['revision']
            ws=call('workspace.new',{'name':'work'})['id']
            call('workspace.rename',{'name':'renamed-space'},ws)
            call('workspace.select',{},ws)
            for verb,args in [('flag',{'value':True}),('tint',{'color':'#abcdef'}),('context',{'text':'branch'}),('info',{'text':'notes'}),('collapse',{}),('expand',{}),('filter',{'query':'agent'})]:call('workspace.'+verb,args,ws)
            primary=call('session.new',{'workspace':ws,'name':'agent'})['id']
            companion=call('session.companion.new',{'name':'child'},primary)['id']
            call('session.reorder',{'index':0},companion)
            window=call('window.new',{'name':'second'})['id']
            call('window.rename',{'name':'other-window'},window)
            call('window.select',{},'other-window')
            destination=host.rpc('workspace.list',{'window':window})['workspaces'][0]['id']
            call('session.move',{'destinationWindow':window,'workspace':destination},primary)
            moved=host.rpc('tree',{'window':window})['tree']['workspaces'][0]['sessions']
            parent=next(node for node in moved if node['id']==primary);assert parent['companions'][0]['id']==companion
            call('workspace.move',{'destinationWindow':window},ws)
            assert any(space['id']==ws for space in host.rpc('tree',{'window':window})['tree']['workspaces'])
            call('workspace.close',{},ws)
            call('session.close.batch',{'targets':[primary]})
            family=next(item for item in call('recent.list')['sessions'] if item['name']=='agent')
            restored=call('recent.open',{'id':family['id']})['id']
            node=next(node for node in host.sessions() if node['id']==restored)
            assert node['companions'][0]['name']=='child'
            call('session.close.batch',{'targets':[restored]})
            call('session.close',{},sid)
            recent=call('recent.list')['sessions'];assert recent
            reopened=call('recent.open',{'id':recent[0]['id']})['id']
            sid=reopened;call('session.select',{},sid)
            call('quick',{'mode':'show'});call('quick.type',{'text':'echo quick_probe\r\n' if os.name=='nt' else 'echo quick_probe\n'});call('quick.text')
            # quick.prefs: valid partial update + atomic rejection
            prefs = call('quick.prefs',{'widthPercent':80,'align':'left','pinned':True})
            assert prefs['quick']['widthPercent']==80 and prefs['quick']['align']=='left' and prefs['quick']['pinned'] is True
            assert call('quick.prefs',{'widthPercent':9999},ok=False)['code']==-32602
            # quick.promote: promote shown quick shell (pane-id retention + layout persistence)
            promoted = call('quick.promote',{'name':'promoted-quick'})
            assert promoted['id'] and promoted['paneID'] and promoted['workspace']
            # quick.close: idempotent
            call('quick.close');call('quick.close')
            for cmd in ('font.inc','font.dec','font.reset','theme.list','keymap.list'):call(cmd)
            call('theme.set',{'name':'light'})
            config=Path(directory)/'settings.json';config.write_text('{"fontSize":16,"theme":"dark"}')
            call('config.reload',{'path':str(config)})
            for action in ('scratch','split','quick','dashboard','new-session'):call('keymap.run',{'action':action})
            call('dashboard.control',{'mode':'off'})
            call('restore.mode',{'mode':'commands'});call('restore.capture');assert (Path(directory)/'layout.json').exists()
            call('restore.clear');assert not (Path(directory)/'layout.json').exists()
            viewer=call('shellstead.attach')['client']
            def snapshot():return call('shellstead.snapshot',{'client':viewer})
            call('notify',{'title':'Done','message':'Build finished'});assert snapshot()['notifications']
            for cmd in ('window.move','window.resize','window.fullscreen'):
                args={'x':10,'y':10} if cmd.endswith('move') else {'width':1000,'height':700} if cmd.endswith('resize') else {'enabled':True}
                call(cmd,args,ok=any(cap==cmd.replace('.','-') for cap in version['capabilities']))
            # Native content overlay state and file following, without starting an actual UI.
            content_file=Path(directory)/'follow.txt';content_file.write_text('one\ntwo\n',encoding='utf8',newline='\n')
            opened=call('session.overlay.open',{'file':str(content_file),'tail':1,'follow':True},sid)
            node=next(node for space in snapshot()['tree']['workspaces'] for node in space['sessions'] if node['id']==sid)
            assert node['overlays'][0]['content']=='two\n'
            content_file.write_text('one\ntwo\nthree\n',encoding='utf8',newline='\n')
            eventually(lambda:any(node['id']==sid and node['overlays'][0]['content']=='three\n' for space in snapshot()['tree']['workspaces'] for node in space['sessions']))
            call('session.overlay.close',{},sid)
            if 'html-overlay' not in version['capabilities']:
                call('session.overlay.open',{'html':'<p>hello</p>'},sid,ok=False)
            we_viewer=call('shellstead.attach',{'platform':'xcb','webengine':True})['client']
            assert 'html-overlay' in call('version')['capabilities']
            call('session.overlay.open',{'html':'<p>hello</p>'},sid)
            call('session.overlay.close',{},sid)
            call('session.overlay.open',{'url':'file:///etc/passwd'},sid,ok=False)
            call('session.overlay.open',{'url':'http://127.0.0.1/'},sid)
            call('session.overlay.close',{},sid)
            call('shellstead.detach',{},we_viewer)
            assert 'html-overlay' not in call('version')['capabilities']
            call('session.overlay.open',{'html':'<p>gone</p>'},sid,ok=False)
            opened=call('session.overlay.open',{'command':'exit 0'},sid)
            waited=complete(host.connect('shellstead.wait',target=opened['jobID']));covered.add('shellstead.wait')
            call('shellstead.overlay.result',{},opened['jobID'])
            sleep_cmd = f'"{sys.executable}" -c "import time; time.sleep(30)"' if os.name == 'nt' else 'sleep 30'
            opened=call('session.overlay.open',{'command':sleep_cmd},sid)
            call('shellstead.cancel',{},opened['jobID'])
            for kind in ('pick','ask'):
                options={'items':[{'id':'ok','label':'OK'}]} if kind=='pick' else {'title':'Question'}
                opened=call(kind+'.open',options)['id']
                call('shellstead.answer',{'client':viewer,'id':'ok'},opened)
                call(kind+'.result',{},opened)
                opened=call(kind+'.open',options)['id'];call(kind+'.cancel',{},opened)
            block=host.connect('pick.open',{'items':[{'id':'ok','label':'OK'}],'block':True})
            job=eventually(lambda:next((dialog['id'] for dialog in snapshot()['dialogs']),None))
            block.close();eventually(lambda:not snapshot()['dialogs'])
            p=host.sessions()[0]['surfaces'][0]['paneID']
            call('shellstead.resize',{'cols':90,'rows':25},p)
            call('shellstead.input',{'text':'echo raw\r'},p)
            call('shellstead.paste',{'text':'hello'},p)
            call('shellstead.key',{'key':'Enter','mods':0,'consumed':0,'action':1},p)
            call('shellstead.scroll',{'rows':-1},p)
            # Amended Approach A: semantic wheel schema, capability and routing.
            assert 'semantic-wheel' in call('version')['capabilities'], 'semantic-wheel capability missing'
            assert call('shellstead.scroll',{'rows':-1},p) == {}, 'legacy scroll result must stay empty'
            none_route = call('shellstead.wheel',{'rows':0},p)
            assert none_route['route']=='none' and none_route['rows']==0, none_route
            viewport = call('shellstead.wheel',{'rows':-1},p)
            assert viewport['route']=='viewport' and viewport['rows']==-1, viewport
            geometry = {'rows':-1,'x':12.0,'y':20.0,'cellWidth':8.0,'cellHeight':18.0}
            assert call('shellstead.wheel',geometry,p)['route']=='viewport'
            # Accepted bounds: schema maximum rows both signs and the full modifier mask.
            assert call('shellstead.wheel',{'rows':256},p)['route']=='viewport'
            assert call('shellstead.wheel',{'rows':-256},p)['route']=='viewport'
            assert call('shellstead.wheel',{'rows':-1,'mods':63},p)['route']=='viewport'
            # Partial geometry violates the all-or-none schema, out-of-range rows/mods fail.
            assert host.rpc('shellstead.wheel',{'rows':-1,'x':1},p,ok=False)['code']==-32602
            assert host.rpc('shellstead.wheel',{'rows':-1,'x':1,'y':1,'cellWidth':8},p,ok=False)['code']==-32602
            assert host.rpc('shellstead.wheel',{'rows':257},p,ok=False)['code']==-32602
            assert host.rpc('shellstead.wheel',{'rows':-1,'mods':64},p,ok=False)['code']==-32602
            # Missing panes carry the stable pane_unavailable code, not a bare string.
            assert host.rpc('shellstead.wheel',{'rows':-1},'no-such-pane',ok=False)['code']=='pane_unavailable'
            if os.name!='nt':
                # Mouse tracking without geometry is a domain error, not a mis-encode.
                wheel_code=("import os,tty;tty.setraw(0);"
                            "os.write(1,b'\\x1b[?1049h\\x1b[?1000h\\x1b[?1006hREADY');os.read(0,1)")
                wheel_sid=call('session.new',{'command':shlex.join([sys.executable,'-u','-c',wheel_code]),
                                              'name':'wheel-modes'})['id']
                eventually(lambda:'READY' in host.text(wheel_sid))
                wheel_pane=next(s for s in host.sessions() if s['id']==wheel_sid)['surfaces'][0]['paneID']
                no_geom=host.rpc('shellstead.wheel',{'rows':-1},wheel_pane,ok=False)
                assert no_geom.get('code')=='geometry_required', no_geom
                mouse=call('shellstead.wheel',{'rows':-1,'x':0,'y':0,'cellWidth':8,'cellHeight':18},wheel_pane)
                assert mouse['route']=='mouse' and mouse['rows']==-1, mouse
                call('session.close',{},wheel_sid)
            call('session.status',{'pane':'right','status':'blocked'},sid)
            call('session.split.close',{},sid)
            assert next(item for item in host.rpc('session.list')['sessions'] if item['id']==sid)['status']=='idle'
            call('session.scratch',{'mode':'show'},sid)
            call('session.split',{'mode':'on','axis':'vertical'},sid)
            split_node = next(item for item in host.sessions() if item['id'] == sid)
            assert split_node['split'] is True and split_node['scratch'] is False
            call('session.split.close',{},sid)
            call('shellstead.detach',{},viewer)
            call('window.close',{},window)
            events=call('events.read',{'run':anchor['run'],'after':str(anchor['next']),'limit':1000})['events']['items']
            kinds={event['kind'] for event in events};assert {'status','message','notify','pane.focused','session.selected','tree.changed'}<=kinds,kinds
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                def latency(_):
                    began=time.perf_counter();host.rpc('window.list');return (time.perf_counter()-began)*1000
                durations=list(pool.map(latency,range(40)))
            print(f'Control latency during concurrent reads: median={statistics.median(durations):.2f}ms max={max(durations):.2f}ms')
            print('Measured model lock: '+json.dumps(call('version')['modelLock'],sort_keys=True))
            call('shellstead.shutdown')
            assert set(COMMANDS)==covered, 'Registry entries without lifecycle/capability coverage: '+str(set(COMMANDS)-covered)
        finally: host.stop()
    print(f'PASS: {len(covered)} command lifecycles/capability errors; every registered argument rejects null and unknown keys')

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--daemon',required=True);parser.add_argument('--cli',required=True);parser.add_argument('--tcp-only',action='store_true');run(parser.parse_args())
