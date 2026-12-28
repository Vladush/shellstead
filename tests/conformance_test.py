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
import subprocess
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
            call('session.hud',{'action':'open','text':'unified-hud'},sid)
            call('session.hud',{'action':'update','text':'unified-hud-2'},sid)
            call('session.hud',{'action':'close'},sid)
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
            # Unified msg.send (multi-target), msg.read (wait/after/headersOnly/lastSeq/lastGeneration/unread),
            # msg.ack (upTo + expectedGeneration + stale_generation negative).
            multi = call('msg.send',{'text':'unified-multi','targets':[sid],'pane':'right','excludeSender':False})
            assert multi['count']==1 and multi['skippedCount']==0 and multi['skippedByReason']['exited']==0
            seq1 = multi['delivered'][0]['seq']
            multi2 = call('msg.send',{'text':'unified-multi-2','targets':[sid],'pane':'right','excludeSender':False})
            seq2 = multi2['delivered'][0]['seq']
            assert seq2 > seq1
            hdr_only = call('msg.read',{'paneID':right,'after':seq1,'headersOnly':True},sid)
            assert len(hdr_only['messages'])==1 and 'text' not in hdr_only['messages'][0]
            assert hdr_only['messages'][0]['seq']==seq2 and hdr_only['unread']==2
            gen = hdr_only['lastGeneration']
            assert gen >= 1 and hdr_only['lastSeq'] >= seq2
            stale_ack = host.rpc('msg.ack',{'paneID':right,'upTo':seq2,'expectedGeneration':gen+99},sid,ok=False)
            assert stale_ack.get('code')=='stale_generation', stale_ack
            up_to_ack = call('msg.ack',{'paneID':right,'upTo':seq2,'expectedGeneration':gen},sid)
            assert up_to_ack['acknowledged']==2 and up_to_ack['remaining']==0
            # Unified msg.read wait:true wakes on delivery
            wait_read = host.connect('msg.read',{'paneID':right,'wait':True,'ack':True,'timeoutMs':3000},sid)
            call('msg.send',{'text':'wake-unified-read','paneID':right},sid)
            wread = complete(wait_read)
            assert [m['text'] for m in wread['messages']]==['wake-unified-read'] and not wread['timedOut'] and wread['unread']==0
            # Exited pane guards (msg.send -> pane_exited, multi-target skips exited, drain-before-close + guardUnread,
            # plus Step 2a per-pane token file, version.identity, zero-grace revocation on exit, and secret-leak canary).
            ephemeral = call('session.new',{'name':'ephemeral-exit','noSelect':True})['id']
            tok_probe_file = Path(directory) / 'ephemeral_tok_path.txt'
            call('session.type',{'text':f'printf "%s" "$SHELLSTEAD_PANE_TOKEN_FILE" > "{tok_probe_file}"\r\n' if os.name!='nt' else f'echo %SHELLSTEAD_PANE_TOKEN_FILE%>"{tok_probe_file}"\r\n'},ephemeral)
            eventually(lambda: tok_probe_file.exists() and tok_probe_file.stat().st_size > 0)
            pane_tok_path = tok_probe_file.read_text(encoding='utf-8').strip()
            pane_tok = Path(pane_tok_path).read_text(encoding='utf-8').strip()
            assert pane_tok.startswith('stp1_') and len(pane_tok) == 69
            def rpc_with_pane_token(cmd, args=None, target=None, ok=True, token_val=pane_tok, raw_envelope=False):
                req = {'cmd': cmd, 'token': host.token, 'paneToken': token_val}
                if target is not None: req['target'] = target
                if args: req['args'] = args
                with socket.create_connection(('127.0.0.1', host.port), timeout=10) as conn:
                    conn.sendall((json.dumps(req) + '\n').encode('utf-8'))
                    reply = json.loads(conn.makefile('rb').readline())
                assert reply['ok'] == ok, (cmd, reply)
                if raw_envelope: return reply
                return reply['result'] if ok else reply
            # Live pane token authenticates as origin=pane, stale=False.
            ver_live = rpc_with_pane_token('version')
            assert ver_live['identity']['origin']=='pane' and ver_live['identity']['stale'] is False
            assert ver_live['identity']['sessionID']==ephemeral
            # Cross-pane scoping: live pane token of ephemeral cannot read/ack live sid inbox or set sid's agent metadata.
            cross_read = rpc_with_pane_token('msg.read', {'paneID': right}, sid, ok=False)
            assert cross_read.get('code')=='identity_mismatch', cross_read
            cross_ack = rpc_with_pane_token('msg.ack', {'paneID': right, 'ids': ['fake']}, sid, ok=False)
            assert cross_ack.get('code')=='identity_mismatch', cross_ack
            cross_agent = rpc_with_pane_token('session.agent', {'paneID': right, 'harness': 'spoof'}, sid, ok=False)
            assert cross_agent.get('code')=='identity_mismatch', cross_agent
            # Sender attribution pinning: pane token overrides forged fromSession/fromPane.
            forged_sent = rpc_with_pane_token('msg.send', {'text': 'pinned-sender', 'paneID': right, 'fromSession': 'forged', 'fromPane': 'forged'}, sid)
            assert forged_sent['fromSession']==ephemeral and forged_sent['fromPane']==ver_live['identity']['paneID']
            call('msg.read', {'paneID': right, 'ack': True}, sid)
            # Secret-leak canary: error reply must never echo pane_tok.
            canary_err = rpc_with_pane_token('session.rename', {'name': pane_tok}, 'nonexistent-session-canary', ok=False)
            assert pane_tok not in json.dumps(canary_err), canary_err
            # Pane-token deny list (direct + inside batch).
            for denied_cmd, denied_target in (
                ('shellstead.shutdown', None),
                ('window.close', None),
                ('workspace.close', 'active'),
                ('restore.clear', None),
                ('shellstead.attach', None),
                # Aliases of denied commands are denied under their canonical name.
                ('daemon.stop', None),
                ('workspace.delete', 'active'),
            ):
                denied_reply = rpc_with_pane_token(denied_cmd, target=denied_target, ok=False)
                assert denied_reply.get('code') == 'identity_mismatch', (denied_cmd, denied_reply)
            batched_denied = rpc_with_pane_token('batch', {'ops': [
                {'cmd': 'shellstead.shutdown'},
                {'cmd': 'window.close'},
                {'cmd': 'workspace.close', 'target': 'active'},
            ]})
            assert batched_denied['succeeded'] == 0 and batched_denied['failed'] == 3, batched_denied
            assert all(not r['ok'] and r.get('code') == 'identity_mismatch' for r in batched_denied['results']), batched_denied
            # The batch gate must see the canonical name too. Without that, the
            # aliases pass the gate and the first one stops the daemon.
            aliased_denied = rpc_with_pane_token('batch', {'ops': [
                {'cmd': 'daemon.stop'},
                {'cmd': 'shutdown'},
                {'cmd': 'workspace.delete', 'target': 'active'},
            ]})
            assert aliased_denied['succeeded'] == 0 and aliased_denied['failed'] == 3, aliased_denied
            assert all(not r['ok'] and r.get('code') == 'identity_mismatch' for r in aliased_denied['results']), aliased_denied
            assert call('version')['app'] == 'shellstead', 'daemon must still run after the refused aliases'
            # A sub-operation that is not valid fails alone; the others still run.
            mixed_batch = rpc_with_pane_token('batch', {'ops': [
                {'cmd': 'version'},
                {'cmd': 'no.such.command'},
                {'cmd': 'version', 'args': {'block': 'yes'}},
                {'cmd': 'version'},
            ]})
            assert [r['ok'] for r in mixed_batch['results']] == [True, False, False, True], mixed_batch
            # CLI fail-closed when SHELLSTEAD_PANE_TOKEN_FILE is unreadable.
            cli_env = os.environ.copy()
            cli_env['SHELLSTEAD_PANE_TOKEN_FILE'] = str(Path(directory) / 'missing-pane.tok')
            cli_fail = subprocess.run([opts.cli, 'tree', *host.auth], env=cli_env,
                                      capture_output=True, text=True, timeout=10)
            cli_diag = (cli_fail.stderr + cli_fail.stdout).lower()
            assert cli_fail.returncode != 0 and 'refusing daemon-identity fallback' in cli_diag, (cli_fail.returncode, cli_diag)
            call('msg.send',{'text':'unread-before-exit'},ephemeral)
            # Top-level unread trailer on ok replies for live pane tokens when unread > 0.
            ver_with_unread = rpc_with_pane_token('version', raw_envelope=True)
            assert ver_with_unread.get('unread') == 1, ver_with_unread
            # Rate limit enforcement for pane tokens inside batch (burst is 60, 3x32=96 ops).
            # Whole batch is refused upfront when insufficient tokens remain (no half-executed batch).
            saw_pane_rate_limit = False
            rl_env = None
            for _ in range(3):
                rl_payload = {'cmd': 'batch', 'args': {'ops': [{'cmd': 'version'} for _ in range(32)]}, 'token': host.token, 'paneToken': pane_tok}
                with socket.create_connection(('127.0.0.1', host.port), timeout=10) as conn:
                    conn.sendall((json.dumps(rl_payload) + '\n').encode('utf-8'))
                    rl_env = json.loads(conn.makefile('rb').readline())
                if not rl_env.get('ok') and rl_env.get('code') == 'rate_limited':
                    saw_pane_rate_limit = True
                    break
            assert saw_pane_rate_limit, f'expected whole-batch rate_limited from pane batch burst, got {rl_env}'
            call('session.type',{'text':'exit 0\r\n' if os.name=='nt' else 'exit 0\n'},ephemeral)
            eventually(lambda: next(s for s in host.sessions() if s['id']==ephemeral)['surfaces'][0]['exited'])
            # Zero grace window: exited pane token -> read-only version.identity stale=True, operational RPCs -> stale_pane_token.
            ver_stale = rpc_with_pane_token('version')
            assert ver_stale['identity']['origin']=='external' and ver_stale['identity']['stale'] is True
            assert ver_stale['identity']['staleReason']=='exited'
            stale_drain_err = rpc_with_pane_token('msg.read', {'ack': True}, ephemeral, ok=False)
            assert stale_drain_err.get('code')=='stale_pane_token', stale_drain_err
            stale_send_err = rpc_with_pane_token('msg.send', {'text': 'from-dead'}, sid, ok=False)
            assert stale_send_err.get('code')=='stale_pane_token', stale_send_err
            exited_err = host.rpc('msg.send',{'text':'dead-pane'},ephemeral,ok=False)
            assert exited_err.get('code')=='pane_exited', exited_err
            exited_bc = call('msg.broadcast',{'text':'skip-dead','targets':[ephemeral],'excludeSender':False})
            assert exited_bc['count']==0 and exited_bc['skippedCount']==1 and exited_bc['skippedByReason']['exited']==1
            refused_exited = host.rpc('session.close',{'guardUnread':True},ephemeral,ok=False)
            assert refused_exited.get('code')=='unread_messages', refused_exited
            ev_drain_before = call('events.read')['events']
            drained_exited = call('msg.read',{'ack':True},ephemeral)
            assert len(drained_exited['messages'])==1 and drained_exited['unread']==0
            ev_drain_after = call('events.read',{'run':ev_drain_before['run'],'after':str(ev_drain_before['next']),'kinds':['inbox.drained']})['events']['items']
            assert any(e['kind']=='inbox.drained' and e['payload']['acknowledged']==1 and e['payload']['exited'] is True for e in ev_drain_after), ev_drain_after
            closed_ephemeral = call('session.close',{'guardUnread':True},ephemeral)
            assert closed_ephemeral.get('discardedUnread')==0
            # Step 2b: msg.wait on an empty exited pane must fail pane_exited immediately (not hang),
            # and batch envelope runs non-blocking ops sequentially while rejecting nested/blocking ops.
            ephemeral2 = call('session.new',{'name':'ephemeral-wait-exit','command':'exit 0','noSelect':True})['id']
            eventually(lambda: next(s for s in host.sessions() if s['id']==ephemeral2)['surfaces'][0]['exited'])
            wait_exited = host.rpc('msg.wait',{'timeoutMs':3000},ephemeral2,ok=False)
            assert wait_exited.get('code')=='pane_exited', wait_exited
            call('session.close',{},ephemeral2)
            # Batch envelope: non-blocking ops + stopOnError + nested/blocking rejection.
            bat = call('batch',{'ops':[{'cmd':'version'},{'cmd':'tree','args':{'compact':True}}]})
            assert bat['succeeded']==2 and bat['failed']==0 and len(bat['results'])==2
            assert 'keep-alive' in bat['results'][0]['result']['capabilities']
            assert 'batch' in bat['results'][0]['result']['capabilities']
            bat_err = call('batch',{'ops':[{'cmd':'batch','args':{'ops':[{'cmd':'version'}]}},{'cmd':'version'}],'stopOnError':True})
            assert bat_err['failed']==1 and bat_err['succeeded']==0 and len(bat_err['results'])==1
            bat_block = call('batch',{'ops':[{'cmd':'msg.wait','target':sid,'args':{'paneID':right,'timeoutMs':500}}]})
            assert bat_block['failed']==1 and bat_block['results'][0].get('code')=='blocking_not_allowed'
            # Step 3a: per-pane PaneAgent metadata (effort normalization, pin guard, requireAgent filter, exit auto-clear)
            # and session.rename nameLocked guard.
            ag = call('session.agent',{'paneID':right,'harness':'opencode','model':'deepseek/v4.1-flash','effort':'  HIGH  ','role':'reviewer','source':'hook'},sid)
            assert ag['agent']['effort']=='high' and ag['agent']['harness']=='opencode' and ag['agent']['generation']==1
            ag_pin = call('session.agent',{'paneID':right,'role':'lead','source':'user'},sid)
            assert ag_pin['agent']['pinned'] is True and ag_pin['agent']['role']=='lead' and ag_pin['agent']['generation']==2
            ag_blocked = host.rpc('session.agent',{'paneID':right,'role':'hijack','source':'hook'},sid,ok=False)
            assert ag_blocked.get('code')=='agent_pinned', ag_blocked
            # requireAgent skips plain panes without agent metadata.
            plain_s = call('session.new',{'name':'plain-shell','noSelect':True})['id']
            req_ag = call('msg.send',{'text':'agents-only','targets':[plain_s],'requireAgent':True,'excludeSender':False})
            assert req_ag['count']==0 and req_ag['skippedByReason']['requireAgent']==1, req_ag
            # Exit auto-clears PaneAgent metadata.
            call('session.agent',{'harness':'vibe','model':'glm-5.3','source':'hook'},plain_s)
            call('session.type',{'text':'exit 0\r\n' if os.name=='nt' else 'exit 0\n'},plain_s)
            eventually(lambda: next(s for s in host.sessions() if s['id']==plain_s)['surfaces'][0]['exited'])
            plain_node = next(s for s in host.sessions() if s['id']==plain_s)
            assert 'agent' not in plain_node['surfaces'][0], plain_node
            dead_agent = host.rpc('session.agent',{'harness':'ghost'},plain_s,ok=False)
            assert dead_agent.get('code')=='pane_exited', dead_agent
            call('session.close',{},plain_s)
            # nameLocked: GUI/user rename locks name against agent/hook overwrite until unlocked/forced.
            locked_s = call('session.new',{'name':'initial-name','noSelect':True})['id']
            ren = call('session.rename',{'name':'User Chosen','source':'gui'},locked_s)
            assert ren.get('nameLocked') is True
            ren_blocked = host.rpc('session.rename',{'name':'Agent Clobber','source':'agent'},locked_s,ok=False)
            assert ren_blocked.get('code')=='name_locked', ren_blocked
            ren_unlock = call('session.rename',{'name':'Unlocked Name','source':'user','lock':False},locked_s)
            assert ren_unlock.get('nameLocked') is False
            call('session.rename',{'name':'Agent Allowed','source':'agent'},locked_s)
            call('session.close',{},locked_s)
            # Step 4a: External peers (ext:<uuid>), isolated inbox quotas, no ext->ext, includeExternal, lease GC.
            assert 'external-peers' in call('version')['capabilities']
            ext1 = call('peer',{'action':'join','name':'ext-one','harness':'claude','model':'sonnet','role':'helper','ttlMs':60000})
            ext1_id, ext1_tok = ext1['peerID'], ext1['token']
            assert ext1_id.startswith('ext:') and ext1_tok.startswith('ste1_') and len(ext1_tok) == 69
            ext2 = call('peer',{'action':'join','name':'ext-two','ttlMs':60000})
            ext2_id, ext2_tok = ext2['peerID'], ext2['token']
            listed_peers = call('peer',{'action':'list'})['peers']
            assert {p['peerID'] for p in listed_peers} >= {ext1_id, ext2_id}, listed_peers
            # version.identity recognizes live external token.
            ext_ver = rpc_with_pane_token('version', token_val=ext1_tok)
            assert ext_ver['identity']['origin'] == 'external' and ext_ver['identity']['stale'] is False
            assert ext_ver['identity']['peerID'] == ext1_id
            # tree (full, compact, digest) surfaces externalPeers.
            assert any(ep['id'] == ext1_id for ep in call('tree')['tree']['externalPeers'])
            assert any(ep['id'] == ext1_id for ep in call('tree',{'format':'compact'})['tree']['externalPeers'])
            assert any(ep['id'] == ext1_id for ep in call('tree',{'format':'digest'})['tree']['externalPeers'])
            # External -> PTY send pins sender identity; external cannot read live PTY inbox.
            ext_to_pty = rpc_with_pane_token('msg.send', {'text':'from-external','fromSession':'spoof'}, sid, token_val=ext1_tok)
            assert ext_to_pty['fromSession'] == ext1_id and ext_to_pty['fromPane'] == ext1_id
            call('msg.read', {'ack':True}, sid)
            ext_read_pty = rpc_with_pane_token('msg.read', {}, sid, ok=False, token_val=ext1_tok)
            assert ext_read_pty.get('code') == 'identity_mismatch', ext_read_pty
            # External-peer allow-list negative test.
            for ext_denied_cmd, ext_denied_args in (
                ('session.new', None),
                ('session.type', {'text': 'x'}),
                ('shellstead.shutdown', None),
                ('batch', {'ops': [{'cmd': 'version'}]}),
            ):
                ext_denied = rpc_with_pane_token(
                    ext_denied_cmd,
                    ext_denied_args,
                    ok=False,
                    token_val=ext1_tok,
                )
                assert ext_denied.get('code') == 'identity_mismatch', (ext_denied_cmd, ext_denied)
            # External -> External forbidden (single + multi).
            e2e = rpc_with_pane_token('msg.send', {'text':'nope'}, ext2_id, ok=False, token_val=ext1_tok)
            assert e2e.get('code') == 'external_to_external', e2e
            e2e_multi = rpc_with_pane_token('msg.send', {'text':'nope-multi','targets':[ext2_id],'excludeSender':False}, ok=True, token_val=ext1_tok)
            assert e2e_multi['count'] == 0 and e2e_multi['skipped'][0]['reason'] == 'external_to_external'
            # Scope broadcast excludes external by default, includes when includeExternal=True.
            bc_no_ext = call('msg.send', {'text':'no-ext','scope':'workspace','excludeSender':False})
            assert all(not d['session'].startswith('ext:') for d in bc_no_ext['delivered'])
            bc_with_ext = call('msg.send', {'text':'yes-ext','scope':'workspace','includeExternal':True,'excludeSender':False})
            assert ext1_id in {d['session'] for d in bc_with_ext['delivered']}
            # Top-level unread trailer for external peer + self-default msg.read + msg.ack.
            ext_ver_unread = rpc_with_pane_token('version', token_val=ext1_tok, raw_envelope=True)
            assert ext_ver_unread.get('unread') == 1, ext_ver_unread
            ext_read = rpc_with_pane_token('msg.read', {}, ext1_id, ok=True, token_val=ext1_tok)
            assert len(ext_read['messages']) == 1 and ext_read['messages'][0]['text'] == 'yes-ext'
            ext_ack = rpc_with_pane_token('msg.ack', {'upTo': ext_read['lastSeq'], 'expectedGeneration': ext_read['lastGeneration']}, ext1_id, ok=True, token_val=ext1_tok)
            assert ext_ack['acknowledged'] == 1 and ext_ack['remaining'] == 0
            # Heartbeat & isolated 64-message external inbox cap.
            hb = rpc_with_pane_token('peer', {'action':'heartbeat'}, ok=True, token_val=ext1_tok)
            assert hb['peerID'] == ext1_id and hb['ttlMs'] == 60000
            # Direct daemon rate_limited check on heartbeat lane (burst is 10).
            saw_hb_rate_limit = False
            for _ in range(14):
                with socket.create_connection(('127.0.0.1', host.port), timeout=10) as conn:
                    conn.sendall((json.dumps({'cmd': 'peer', 'token': host.token, 'paneToken': ext1_tok,
                                              'args': {'action': 'heartbeat'}}) + '\n').encode('utf-8'))
                    hb_reply = json.loads(conn.makefile('rb').readline())
                if not hb_reply.get('ok') and hb_reply.get('code') == 'rate_limited':
                    saw_hb_rate_limit = True
                    break
            assert saw_hb_rate_limit, 'expected rate_limited on rapid external heartbeats'
            for i in range(64):
                call('msg.send', {'text': f'ext-fill-{i}'}, ext1_id)
            ext_full = host.rpc('msg.send', {'text': 'ext-overflow'}, ext1_id, ok=False)
            assert ext_full.get('code') == 'inbox_full', ext_full
            # Secret-leak canary for external token.
            ext_canary = rpc_with_pane_token('session.rename', {'name': ext1_tok}, 'nonexistent-ext-canary', ok=False, token_val=ext1_tok)
            assert ext1_tok not in json.dumps(ext_canary), ext_canary
            # Clean leave discards unread and revokes token.
            left1 = rpc_with_pane_token('peer', {'action':'leave'}, ok=True, token_val=ext1_tok)
            assert left1['peerID'] == ext1_id and left1['discardedUnread'] == 64
            dead_ext1 = rpc_with_pane_token('msg.read', {}, ext1_id, ok=False, token_val=ext1_tok)
            assert dead_ext1.get('code') == 'stale_pane_token', dead_ext1
            call('peer', {'action':'leave','peerID':ext2_id})
            # Short-TTL lease expiry GC emits peer.expired with unread/bytes audit payload.
            ev_exp_before = call('events.read')['events']
            ext_short = call('peer', {'action':'join','name':'ephemeral-ext','ttlMs':1000})
            call('msg.send', {'text':'expire-me'}, ext_short['peerID'])
            eventually(lambda: ext_short['peerID'] not in {p['peerID'] for p in call('peer',{'action':'list'})['peers']}, timeout=5.0)
            ev_exp_after = call('events.read',{'run':ev_exp_before['run'],'after':str(ev_exp_before['next']),'kinds':['peer.expired']})['events']['items']
            assert any(e['kind']=='peer.expired' and e['payload']['peerID']==ext_short['peerID'] and e['payload']['unread']==1 for e in ev_exp_after), ev_exp_after
            expired_tok_err = rpc_with_pane_token('msg.read', {}, ext_short['peerID'], ok=False, token_val=ext_short['token'])
            assert expired_tok_err.get('code') == 'stale_pane_token', expired_tok_err
            # Test guardUnread + force discard audit on a live session
            guarded = call('session.new',{'name':'guarded-close','noSelect':True})['id']
            call('msg.send',{'text':'keep-me-1'},guarded)
            call('msg.send',{'text':'keep-me-2'},guarded)
            refused_close = host.rpc('session.close',{'guardUnread':True},guarded,ok=False)
            assert refused_close.get('code')=='unread_messages', refused_close
            refused_batch = host.rpc('session.close.batch',{'targets':[guarded],'guardUnread':True},ok=False)
            assert refused_batch.get('code')=='unread_messages', refused_batch
            ev_before = call('events.read')['events']
            forced_close = call('session.close',{'guardUnread':True,'force':True},guarded)
            assert forced_close.get('discardedUnread')==2, forced_close
            ev_after = call('events.read',{'run':ev_before['run'],'after':str(ev_before['next']),'kinds':['inbox.discarded']})['events']['items']
            assert any(e['kind']=='inbox.discarded' and e['payload']['unread']==2 for e in ev_after), ev_after
            compact_tree = call('tree',{'compact':True})['tree']
            compact_session = compact_tree['workspaces'][0]['sessions'][0]
            assert 'windows' not in compact_tree and compact_session['panes']
            assert 'unreadMessages' in compact_session and all('unreadMessages' in pane and pane.get('generation',0)>=1 for pane in compact_session['panes'])
            digest_res = call('tree',{'format':'digest'})
            assert digest_res['unchanged'] is False and digest_res['revision'] >= 1 and digest_res['run']
            digest_pane = digest_res['tree']['workspaces'][0]['sessions'][0]['panes'][0]
            assert digest_pane['cols'] > 0 and digest_pane['rows'] > 0
            unchanged_tree = call('tree',{'format':'digest','sinceRevision':digest_res['revision']})
            assert unchanged_tree['unchanged'] is True and 'tree' not in unchanged_tree
            first_txt = call('session.text',{'lines':20},sid)
            assert isinstance(first_txt.get('idleMs'),int) and first_txt['idleMs']>=0
            assert isinstance(first_txt.get('totalLines'),int) and first_txt['totalLines']>=0
            delta_txt = call('session.text',{'lines':20,'afterRevision':first_txt['revision']},sid)
            assert delta_txt['unchanged'] is True and delta_txt['text']=='' and delta_txt['revision']==first_txt['revision']
            assert isinstance(delta_txt.get('idleMs'),int)
            marker = 'SHELLSTEAD_GREP_MARKER_1B'
            call('session.type',{'text':f'echo {marker}\r\n' if os.name=='nt' else f'echo {marker}\n'},sid)
            eventually(lambda: marker in call('session.text',{'grep':marker},sid)['text'])
            def steady_tail_empty():
                cur = call('session.text',{'all':True},sid)
                tail_after = call('session.text',{'sinceLine':cur['totalLines']},sid)
                return tail_after['revision']==cur['revision'] and tail_after['text']==''
            eventually(steady_tail_empty)
            ws=call('workspace.new',{'name':'work'})['id']
            call('workspace.rename',{'name':'renamed-space'},ws)
            call('workspace.select',{},ws)
            for verb,args in [('flag',{'value':True}),('tint',{'color':'#abcdef'}),('context',{'text':'branch'}),('info',{'text':'notes'}),('collapse',{}),('expand',{}),('filter',{'query':'agent'})]:call('workspace.'+verb,args,ws)
            call('workspace.set',{'flagged':False,'tint':'#123456','context':'unified','info':'notes2','collapsed':False,'filter':''},ws)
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
