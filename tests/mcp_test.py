#!/usr/bin/env python3
"""Official SDK interoperability in both eras, plus malformed input and cancellation."""
import argparse
import asyncio
import json
import os
from pathlib import Path
import queue
import shlex
import subprocess
import sys
import tempfile
import threading
import time
from mcp import Client, StdioServerParameters
from jsonschema import Draft202012Validator
from mux_integration import Host, eventually

META={'io.modelcontextprotocol/protocolVersion':'2026-07-28','io.modelcontextprotocol/clientCapabilities':{}}


async def sdk(opts,host):
    parameters=StdioServerParameters(command=opts.cli,args=['mcp','--socket',host.endpoint,'--token-file',str(host.token_path)])
    for mode,version in [('legacy','2025-11-25'),('auto','2026-07-28')]:
        async with Client(parameters,mode=mode) as client:
            assert client.protocol_version==version,client.protocol_version
            tools=await client.list_tools()
            assert 10<=len(tools.tools)<=18,len(tools.tools)
            assert all('wheel' not in tool.name for tool in tools.tools),[tool.name for tool in tools.tools]
            for tool in tools.tools:Draft202012Validator.check_schema(tool.input_schema)
            send_tool=next(tool for tool in tools.tools if tool.name=='send_and_read')
            assert send_tool.annotations.destructive_hint is False and send_tool.annotations.read_only_hint is False
            version_info=await client.call_tool('shellstead_inspect',{'operation':'version'})
            assert not version_info.is_error,version_info
            capabilities=set(version_info.structured_content['result']['capabilities'])
            assert {'session-type-guards','msg-broadcast','semantic-wheel'}<=capabilities,capabilities
            internal_wheel=await client.call_tool('raw_rpc',{'cmd':'shellstead.wheel','target':'active','args':{'rows':-1}})
            assert internal_wheel.is_error,internal_wheel
            assert 'internal' in internal_wheel.content[0].text.lower(),internal_wheel.content[0].text
            wire_guards='session-type-guards' in capabilities
            response=await client.call_tool('shellstead_inspect',{'operation':'tree'})
            assert not response.is_error,response
            assert response.structured_content['ok']
            response=await client.call_tool('shellstead_session',{'operation':'session.new','name':'SDK agent'})
            sid=response.structured_content['result']['id']
            if version=='2026-07-28':
                # Modern clients get compact text; it must still carry the payload.
                payload=await client.call_tool('shellstead_inspect',{'operation':'tree'})
                assert not payload.is_error,payload
                assert sid in payload.content[0].text and 'SDK agent' in payload.content[0].text,payload.content[0].text[:200]
            response=await client.call_tool('shellstead_surface',{'operation':'session.split','target':sid,'mode':'on'})
            assert not response.is_error
            response=await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'pane':'left','status':'active'})
            assert not response.is_error
            response=await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'pane':'right','status':'completed'})
            assert not response.is_error
            # Pane-scoped session.wait resolves even when the primary pane has a higher-priority status.
            response=await client.call_tool('shellstead_session',{'operation':'session.wait','target':sid,'pane':'right','status':'completed','timeoutMs':2000})
            assert not response.is_error and response.structured_content['result']['status']=='completed'
            # send_and_read resets the target pane before typing when waiting for a status transition.
            if os.name!='nt':
                cmd=f'printf "SEND_READ_%s\\n" "OK" && sleep 0.05 && {shlex.quote(opts.cli)} session status completed --target "$SHELLSTEAD_SESSION_ID" --pane-id "$SHELLSTEAD_PANE_ID"'
                response=await client.call_tool('send_and_read',{'target':sid,'pane':'right','text':cmd,'submit':True,'status':'completed','lines':20,'timeoutMs':5000})
                assert not response.is_error and 'SEND_READ_OK' in response.structured_content['result']['text'],response
                # guardActive refuses to type into a pane that is already working.
                await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'pane':'right','status':'active'})
                response=await client.call_tool('send_and_read',{'target':sid,'pane':'right','text':'echo MUST_NOT_RUN','guardActive':True,'lines':20,'timeoutMs':2000})
                assert response.is_error,response
                assert response.structured_content.get('code')=='pane_busy',response.structured_content
                assert 'pane_busy' in response.content[0].text or 'pane is active' in response.content[0].text,response.content[0].text
                if version=='2026-07-28':
                    assert response.content[0].text.startswith('error [pane_busy]'),response.content[0].text
                current=await client.call_tool('shellstead_inspect',{'operation':'session.text','target':sid,'pane':'right','lines':20})
                assert 'MUST_NOT_RUN' not in current.structured_content['result']['text']
                # An idle pane still accepts input with the guard enabled.
                await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'pane':'right','status':'idle'})
                response=await client.call_tool('send_and_read',{'target':sid,'pane':'right','text':'echo GUARD_OK','guardActive':True,'lines':20,'timeoutMs':5000})
                assert not response.is_error and 'GUARD_OK' in response.structured_content['result']['text'],response
                # A failed status wait restores the prior pane status when it is still idle.
                await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'pane':'right','status':'blocked'})
                response=await client.call_tool('send_and_read',{'target':sid,'pane':'right','text':'sleep 0.5','status':'completed','lines':20,'timeoutMs':300})
                assert response.is_error,response
                restored=await client.call_tool('shellstead_inspect',{'operation':'session.text','target':sid,'pane':'right','lines':1})
                assert restored.structured_content['result']['status']=='blocked',restored.structured_content
                await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'pane':'right','status':'idle'})
                # bracketedPaste: with a capability-aware daemon the wire owns framing;
                # otherwise MCP wraps client-side. Probe framing with a canonical-mode
                # process (no line editor) so it does not depend on shell paste support.
                probe=await client.call_tool('shellstead_session',{'operation':'session.new','name':'paste probe','command':'sleep 30'})
                assert not probe.is_error,probe
                probe_id=probe.structured_content['result']['id']
                try:
                    response=await client.call_tool('send_and_read',{'target':probe_id,'text':'paste-body','bracketedPaste':True,'submit':False,'lines':20,'timeoutMs':5000})
                    if wire_guards:
                        # Wire path may reject non-bracketed targets (preferred) or send
                        # the body unframed; either way the body must not be double-wrapped.
                        if response.is_error:
                            assert 'paste' in response.content[0].text.lower(),response
                        else:
                            echoed=response.structured_content['result']['text']
                            assert 'paste-body' in echoed and echoed.count('[200~')<=1,echoed
                    else:
                        assert not response.is_error,response
                        echoed=response.structured_content['result']['text']
                        opened=echoed.find('[200~')
                        closed=echoed.find('[201~')
                        assert opened!=-1 and closed!=-1 and opened<echoed.find('paste-body')<closed,echoed
                finally:
                    await client.call_tool('raw_rpc',{'cmd':'session.close','target':probe_id})
            response=await client.call_tool('shellstead_message',{'operation':'msg.send','target':sid,'pane':'right','fromSession':sid,'fromPane':'left','text':'mcp-ack-test'})
            assert not response.is_error
            sent_id=response.structured_content['result']['id']
            response=await client.call_tool('shellstead_message',{'operation':'msg.read','target':sid,'pane':'right','ack':True})
            assert not response.is_error and [m['id'] for m in response.structured_content['result']['messages']]==[sent_id]
            assert response.structured_content['result']['acknowledged']==1
            if version=='2026-07-28':
                assert response.content and response.content[0].text.startswith('ok: 1 message')
                assert 'mcp-ack-test' in response.content[0].text,response.content[0].text
            response=await client.call_tool('shellstead_message',{'operation':'msg.read','target':sid,'pane':'right','ack':True})
            assert not response.is_error and response.structured_content['result']['messages']==[] and response.structured_content['result']['acknowledged']==0
            # msg.broadcast fans out to the workspace and reports deliveries per target.
            bcast=await client.call_tool('shellstead_session',{'operation':'session.companion.new','target':sid,'name':'broadcast peer'})
            assert not bcast.is_error,bcast
            peer=bcast.structured_content['result']['id']
            response=await client.call_tool('shellstead_message',{'operation':'msg.broadcast','target':sid,'text':'swarm-broadcast','fromSession':sid,'fromPane':'left'})
            assert not response.is_error,response
            delivered=response.structured_content['result']['delivered']
            assert isinstance(delivered,list) and response.structured_content['result']['count']>=1,delivered
            assert any(m['session']==peer for m in delivered),delivered
            response=await client.call_tool('shellstead_message',{'operation':'msg.read','target':peer,'pane':'left','ack':True})
            assert not response.is_error,response
            inbox=response.structured_content['result']['messages']
            assert any(m['text']=='swarm-broadcast' and m['fromSession']==sid for m in inbox),inbox
            if version=='2026-07-28':
                assert 'swarm-broadcast' in response.content[0].text,response.content[0].text
            ctree=await client.call_tool('shellstead_inspect',{'operation':'tree','compact':True})
            assert not ctree.is_error and 'windows' not in ctree.structured_content['result']['tree']
            tx1=await client.call_tool('shellstead_inspect',{'operation':'session.text','target':sid,'lines':20})
            tx2=await client.call_tool('shellstead_inspect',{'operation':'session.text','target':sid,'lines':20,'afterRevision':tx1.structured_content['result']['revision']})
            # Some hosted shells emit an asynchronous prompt/repaint between the
            # two reads. Either the revision is unchanged, or the second read is
            # a valid newer delta; both satisfy the revision contract.
            if tx2.structured_content['result']['unchanged']:
                assert tx2.structured_content['result']['text'] == ''
            else:
                assert tx2.structured_content['result']['revision'] > tx1.structured_content['result']['revision']
            # Verify --profile compact schema catalog as well once inside 2026-07-28 mode.
            if version=='2026-07-28':
                cparams=StdioServerParameters(command=opts.cli,args=['mcp','--profile','compact','--compact-replies','--socket',host.endpoint,'--token-file',str(host.token_path)])
                async with Client(cparams,mode='auto') as cclient:
                    ctools=await cclient.list_tools()
                    assert len(ctools.tools)==5
                    for t in ctools.tools: Draft202012Validator.check_schema(t.input_schema)
                    assert len(json.dumps([t.model_dump(by_alias=True,exclude_none=True) for t in ctools.tools])) < 10000
                # Verify --profile minimal: 4 tools without --allow-raw-rpc, <4500 bytes, digest tree + delta + help + exec wake.
                mparams=StdioServerParameters(command=opts.cli,args=['mcp','--profile','minimal','--compact-replies','--socket',host.endpoint,'--token-file',str(host.token_path)])
                async with Client(mparams,mode='auto') as mclient:
                    mtools=await mclient.list_tools()
                    mnames=[t.name for t in mtools.tools]
                    assert mnames==['inspect','msg','pane','exec'], mnames
                    for t in mtools.tools: Draft202012Validator.check_schema(t.input_schema)
                    msize=len(json.dumps([t.model_dump(by_alias=True,exclude_none=True) for t in mtools.tools]))
                    assert msize < 4500, msize
                    hlp=await mclient.call_tool('inspect',{'op':'help'})
                    assert not hlp.is_error and hlp.structured_content['result']['profile']=='minimal'
                    tr1=await mclient.call_tool('inspect',{'op':'tree','format':'digest'})
                    assert not tr1.is_error and tr1.structured_content['result']['unchanged'] is False
                    pane0=tr1.structured_content['result']['tree']['workspaces'][0]['sessions'][0]['panes'][0]
                    assert pane0['cols']>0 and pane0['rows']>0 and pane0['gen']>=1
                    tr2=await mclient.call_tool('inspect',{'op':'tree','delta':True})
                    assert not tr2.is_error and tr2.structured_content['result']['unchanged'] is True
                    wake=await mclient.call_tool('exec',{'targets':[sid],'text':'echo minimal_wake','guardActive':False})
                    assert not wake.is_error and sid in wake.structured_content['result']['woken']
                # Startup-only --allow-raw-rpc adds raw_rpc as 5th tool in minimal profile.
                mrparams=StdioServerParameters(command=opts.cli,args=['mcp','--profile','minimal','--allow-raw-rpc','--socket',host.endpoint,'--token-file',str(host.token_path)])
                async with Client(mrparams,mode='auto') as mrclient:
                    mrtools=await mrclient.list_tools()
                    assert [t.name for t in mrtools.tools]==['inspect','msg','pane','exec','raw_rpc']
            response=await client.call_tool('shellstead_status',{'operation':'session.status','target':sid,'status':'completed'})
            assert not response.is_error
            response=await client.call_tool('raw_rpc',{'cmd':'session.close','target':sid})
            assert not response.is_error


def run(opts):
    with tempfile.TemporaryDirectory(prefix='shellstead-mcp-') as directory:
        host=Host(opts.daemon,opts.cli,directory,opts.tcp_only)
        proc=None
        try:
            asyncio.run(sdk(opts,host))
            proc=subprocess.Popen([opts.cli,'mcp','--socket',host.endpoint,'--token-file',str(host.token_path)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
            output=queue.Queue()
            def read():
                for line in proc.stdout:output.put(json.loads(line))
            threading.Thread(target=read,daemon=True).start()
            def send(value):proc.stdin.write((value if isinstance(value,str) else json.dumps(value))+'\n');proc.stdin.flush()
            def response():return output.get(timeout=8)
            def request(method,params=None,id=1):send({'jsonrpc':'2.0','id':id,'method':method,'params':params or {'_meta':META}});return response()
            send('{');assert response()['error']['code']==-32700
            for bad in [[],42,{'jsonrpc':'2.0','id':2,'method':42}, {'jsonrpc':'2.0','id':2,'method':'tools/call','params':[]}]:
                send(bad);assert response()['error']['code'] in (-32600,-32602)
            bad_meta={**META,'io.modelcontextprotocol/protocolVersion':'1900-01-01'}
            result=request('tools/list',{'_meta':bad_meta});assert result['error']['code']==-32022 and result['error']['data']['requested']=='1900-01-01'
            result=request('server/discover');assert result['result']['resultType']=='complete' and '2026-07-28' in result['result']['supportedVersions']
            result=request('tools/list',{'_meta':{'io.modelcontextprotocol/protocolVersion':'2026-07-28'}});assert result['error']['code']==-32602
            tools=request('tools/list')['result']['tools']
            assert all('annotations' in tool for tool in tools)
            assert all('wheel' not in tool['name'] for tool in tools),[tool.get('name') for tool in tools]
            result=request('tools/call',{'_meta':META,'name':'shellstead_inspect','arguments':{'operation':'session.close','target':'active'}})
            assert result['error']['code']==-32602
            result=request('tools/call',{'_meta':META,'name':'raw_rpc','arguments':{'cmd':'session.text','args':{'lines':0}}})
            assert result['result']['isError']
            result=request('tools/call',{'_meta':META,'name':'raw_rpc','arguments':{'cmd':'shellstead.attach'}})
            assert result['result']['isError']
            result=request('tools/call',{'_meta':META,'name':'raw_rpc','arguments':{'cmd':'shellstead.answer','args':{'id':'x'}}})
            assert result['result']['isError']
            result=request('tools/call',{'_meta':META,'name':'raw_rpc','arguments':{'cmd':'shellstead.wheel','target':'active','args':{'rows':-1}}})
            assert result['result']['isError'],result
            # Stage 3 MCP gates: block peer.join via raw_rpc, batch, and shellstead_message; block internal cmds in batch.
            for gate_tool, gate_args in [
                ('raw_rpc', {'cmd': 'peer', 'args': {'action': 'join', 'name': 'blocked'}}),
                ('raw_rpc', {'cmd': 'batch', 'args': {'ops': [{'cmd': 'peer', 'args': {'action': 'join', 'name': 'batched'}}]}}),
                ('raw_rpc', {'cmd': 'batch', 'args': {'ops': [{'cmd': 'shellstead.attach'}]}}),
                ('raw_rpc', {'cmd': 'batch', 'args': {'ops': [{'cmd': 'batch', 'args': {'ops': []}}]}}),
                ('shellstead_message', {'operation': 'peer', 'action': 'join', 'name': 'via-msg'}),
            ]:
                gated = request('tools/call', {'_meta': META, 'name': gate_tool, 'arguments': gate_args})
                assert gated['result']['isError'], (gate_tool, gate_args, gated)
                assert 'ste1_' not in json.dumps(gated), gated
            # Notifications carrying a tool method must neither execute nor reply.
            before=len(host.sessions())
            send({'jsonrpc':'2.0','method':'tools/call','params':{'_meta':META,'name':'shellstead_session','arguments':{'operation':'session.new'}}})
            assert request('ping')['result']['resultType']=='complete';assert len(host.sessions())==before
            sid=host.sessions()[0]['id']
            send({'jsonrpc':'2.0','id':100,'method':'tools/call','params':{'_meta':META,'name':'shellstead_session','arguments':{'operation':'session.wait','target':sid,'status':'blocked','timeoutMs':30000}}})
            assert request('ping',id=101)['id']==101
            send({'jsonrpc':'2.0','method':'notifications/cancelled','params':{'requestId':100}})
            assert request('ping',id=102)['id']==102
            # Blocking msg.wait + replyTo wakeup over MCP.
            send({'jsonrpc':'2.0','id':104,'method':'tools/call','params':{'_meta':META,'name':'shellstead_message','arguments':{'operation':'msg.wait','target':sid,'pane':'left','replyTo':'corr-1','ack':True,'timeoutMs':5000}}})
            assert request('ping',id=105)['id']==105
            send({'jsonrpc':'2.0','id':106,'method':'tools/call','params':{'_meta':META,'name':'shellstead_message','arguments':{'operation':'msg.send','target':sid,'pane':'left','fromSession':sid,'fromPane':'left','text':'wake','replyTo':'corr-1'}}})
            replies={}
            for _ in range(2):
                msg=response()
                replies[msg['id']]=msg
            assert not replies[106]['result']['isError']
            assert replies[104]['result']['structuredContent']['result']['messages'][0]['replyTo']=='corr-1'
            # EOF cancels a blocked RPC, and therefore its owned overlay, promptly.
            sleep_cmd=f'"{sys.executable}" -c "import time; time.sleep(30)"' if os.name=='nt' else 'sleep 30'
            send({'jsonrpc':'2.0','id':103,'method':'tools/call','params':{'_meta':META,'name':'shellstead_overlay','arguments':{'operation':'session.overlay.open','target':sid,'block':True,'command':sleep_cmd}}})
            eventually(lambda:host.sessions()[0]['overlay'])
            proc.stdin.close();proc.wait(timeout=3);assert proc.returncode==0
            eventually(lambda:not host.sessions()[0]['overlay'])

            # Oversized unterminated line must fail immediately without draining indefinitely.
            proc=subprocess.Popen([opts.cli,'mcp','--socket',host.endpoint,'--token-file',str(host.token_path)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
            proc.stdin.write(' ' * (1024 * 1024 + 1024))
            proc.stdin.flush()
            overflow_line=proc.stdout.readline()
            assert json.loads(overflow_line)['error']['code']==-32600
            proc.wait(timeout=3);assert proc.returncode==0
            proc.stdin.close()
            # --external-peer opt-in MCP lifecycle: joins on startup, appears in tree externalPeers, leaves cleanly on EOF.
            ext_env = os.environ.copy()
            ext_env.pop('SHELLSTEAD_PANE_TOKEN_FILE', None)
            ext_env['SHELLSTEAD_EXTERNAL_NAME'] = 'mcp-ext-test'
            ext_proc = subprocess.Popen(
                [opts.cli,'mcp','--socket',host.endpoint,'--token-file',str(host.token_path),'--profile','minimal','--external-peer'],
                stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,env=ext_env)
            try:
                ext_proc.stdin.write(json.dumps({'jsonrpc':'2.0','id':1,'method':'initialize','params':{'protocolVersion':'2025-11-25','capabilities':{},'clientInfo':{'name':'ext-test','version':'1'}}})+'\n')
                ext_proc.stdin.flush()
                assert 'result' in json.loads(ext_proc.stdout.readline())
                ext_proc.stdin.write(json.dumps({'jsonrpc':'2.0','method':'notifications/initialized'})+'\n')
                ext_proc.stdin.write(json.dumps({'jsonrpc':'2.0','id':2,'method':'tools/call','params':{'name':'inspect','arguments':{'op':'version'}}})+'\n')
                ext_proc.stdin.flush()
                ver_resp = json.loads(ext_proc.stdout.readline())['result']['structuredContent']
                assert ver_resp['ok'] and ver_resp['result']['identity']['origin'] == 'external', ver_resp
                ext_peer_id = ver_resp['result']['identity']['peerID']
                assert any(p['id'] == ext_peer_id for p in host.rpc('tree')['tree']['externalPeers'])
                ext_proc.stdin.close()
                ext_proc.wait(timeout=5)
                assert ext_proc.returncode == 0
                assert all(p['id'] != ext_peer_id for p in host.rpc('tree')['tree']['externalPeers'])
            finally:
                if ext_proc.poll() is None: ext_proc.kill(); ext_proc.wait()
            # MCP fail-closed when SHELLSTEAD_PANE_TOKEN_FILE is unreadable.
            bad_tok_env = os.environ.copy()
            bad_tok_env['SHELLSTEAD_PANE_TOKEN_FILE'] = str(Path(directory) / 'missing-mcp-pane.tok')
            bad_tok_proc = subprocess.Popen(
                [opts.cli, 'mcp', '--socket', host.endpoint, '--token-file', str(host.token_path)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=bad_tok_env)
            try:
                bad_tok_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': 'initialize', 'params': {'protocolVersion': '2025-11-25', 'capabilities': {}, 'clientInfo': {'name': 'bad-tok', 'version': '1'}}}) + '\n')
                bad_tok_proc.stdin.flush()
                assert 'result' in json.loads(bad_tok_proc.stdout.readline())
                bad_tok_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'method': 'notifications/initialized'}) + '\n')
                bad_tok_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': 2, 'method': 'tools/call', 'params': {'name': 'shellstead_inspect', 'arguments': {'operation': 'version'}}}) + '\n')
                bad_tok_proc.stdin.flush()
                bad_tok_resp = json.loads(bad_tok_proc.stdout.readline())['result']
                assert bad_tok_resp['isError'], bad_tok_resp
                sc = bad_tok_resp['structuredContent']
                assert sc.get('code') == 'stale_pane_token', sc
                assert 'refusing daemon-identity fallback' in sc.get('error', '').lower(), sc
                bad_tok_proc.stdin.close()
                bad_tok_proc.wait(timeout=5)
            finally:
                if bad_tok_proc.poll() is None: bad_tok_proc.kill(); bad_tok_proc.wait()
            # MCP gated rotation retry must NOT re-read a live token when staleReason is daemon_restarted.
            live_tok_files = list((Path(directory) / 'panes').rglob('*.tok'))
            assert live_tok_files, f'no live pane token files under {Path(directory) / "panes"}'
            live_pane_token = live_tok_files[0].read_text(encoding='utf-8').strip()
            assert live_pane_token.startswith('stp1_'), live_pane_token
            stale_tok_file = Path(directory) / 'gated-retry.tok'
            stale_tok_file.write_text('stp1_' + ('a' * 64) + '\n', encoding='utf-8')
            if os.name != 'nt':
                os.chmod(stale_tok_file, 0o600)
            retry_env = os.environ.copy()
            retry_env['SHELLSTEAD_PANE_TOKEN_FILE'] = str(stale_tok_file)
            retry_proc = subprocess.Popen(
                [opts.cli, 'mcp', '--socket', host.endpoint, '--token-file', str(host.token_path)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=retry_env)
            try:
                retry_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': 'initialize', 'params': {'protocolVersion': '2025-11-25', 'capabilities': {}, 'clientInfo': {'name': 'retry-gate', 'version': '1'}}}) + '\n')
                retry_proc.stdin.flush()
                assert 'result' in json.loads(retry_proc.stdout.readline())
                retry_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'method': 'notifications/initialized'}) + '\n')
                stale_tok_file.write_text(live_pane_token + '\n', encoding='utf-8')
                if os.name != 'nt':
                    os.chmod(stale_tok_file, 0o600)
                retry_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': 2, 'method': 'tools/call', 'params': {'name': 'shellstead_inspect', 'arguments': {'operation': 'tree'}}}) + '\n')
                retry_proc.stdin.flush()
                retry_resp = json.loads(retry_proc.stdout.readline())['result']
                assert retry_resp['isError'], retry_resp
                assert retry_resp['structuredContent'].get('code') == 'stale_pane_token', retry_resp
                retry_proc.stdin.close()
                retry_proc.wait(timeout=5)
            finally:
                if retry_proc.poll() is None: retry_proc.kill(); retry_proc.wait()
            # Verify send_and_read survives pane-token rate_limited replies after typing without double-typing.
            import socket as _socket, threading as _threading
            rl_type_count = 0
            rl_poll_count = 0
            rl_sock = _socket.socket(_socket.AF_INET, _socket.SOCK_STREAM)
            rl_sock.bind(('127.0.0.1', 0))
            rl_port = rl_sock.getsockname()[1]
            rl_sock.listen(8)
            rl_stop = _threading.Event()
            def _rl_serve():
                nonlocal rl_type_count, rl_poll_count
                rl_sock.settimeout(0.2)
                while not rl_stop.is_set():
                    try:
                        conn, _ = rl_sock.accept()
                    except OSError:
                        continue
                    with conn:
                        conn.settimeout(1.0)
                        buf = b''
                        while not rl_stop.is_set():
                            try:
                                chunk = conn.recv(4096)
                            except OSError:
                                break
                            if not chunk:
                                break
                            buf += chunk
                            while b'\n' in buf:
                                line, buf = buf.split(b'\n', 1)
                                if not line.strip():
                                    continue
                                req = json.loads(line.decode('utf-8'))
                                cmd = req.get('cmd', '')
                                if cmd == 'version':
                                    rep = {'ok': True, 'result': {'app': 'shellstead', 'protocol': 1, 'capabilities': []}}
                                elif cmd == 'session.inspect':
                                    rep = {'ok': True, 'result': {'id': 's1', 'status': 'idle', 'surfaces': [{'kind': 'left', 'paneID': 'p1', 'status': 'idle'}]}}
                                elif cmd == 'session.text':
                                    if rl_type_count == 0:
                                        rep = {'ok': True, 'result': {'id': 's1', 'sessionID': 's1', 'paneID': 'p1', 'text': 'before', 'revision': 1, 'status': 'idle'}}
                                    elif rl_poll_count < 2:
                                        rl_poll_count += 1
                                        rep = {'ok': False, 'error': 'peer rate limit exceeded', 'code': 'rate_limited'}
                                    else:
                                        rep = {'ok': True, 'result': {'id': 's1', 'sessionID': 's1', 'paneID': 'p1', 'text': 'after-rl', 'revision': 2, 'status': 'idle'}}
                                elif cmd == 'session.type':
                                    rl_type_count += 1
                                    rep = {'ok': True, 'result': {'sessionID': 's1', 'paneID': 'p1'}}
                                else:
                                    rep = {'ok': True, 'result': {'id': 's1', 'sessionID': 's1', 'paneID': 'p1'}}
                                conn.sendall((json.dumps(rep) + '\n').encode('utf-8'))
            rl_thread = _threading.Thread(target=_rl_serve, daemon=True)
            rl_thread.start()
            rl_tok = Path(directory) / 'rl.token'
            rl_tok.write_text(('a' * 64) + '\n', encoding='utf-8')
            if os.name != 'nt':
                os.chmod(rl_tok, 0o600)
            rl_proc = subprocess.Popen(
                [opts.cli, 'mcp', '--socket', f'tcp://127.0.0.1:{rl_port}', '--token-file', str(rl_tok)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                rl_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': 'initialize', 'params': {'protocolVersion': '2025-11-25', 'capabilities': {}, 'clientInfo': {'name': 'rl-test', 'version': '1'}}}) + '\n')
                rl_proc.stdin.flush()
                assert 'result' in json.loads(rl_proc.stdout.readline())
                rl_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'method': 'notifications/initialized'}) + '\n')
                rl_proc.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': 2, 'method': 'tools/call', 'params': {'name': 'send_and_read', 'arguments': {'target': 's1', 'text': 'hi', 'settleMs': 100, 'timeoutMs': 3000}}}) + '\n')
                rl_proc.stdin.flush()
                rl_resp = json.loads(rl_proc.stdout.readline())['result']
                assert not rl_resp['isError'], rl_resp
                assert rl_resp['structuredContent']['result']['text'] == 'after-rl', rl_resp
                assert rl_type_count == 1, f'expected 1 type, got {rl_type_count}'
                assert rl_poll_count >= 2, f'expected rate_limited retries, got {rl_poll_count}'
                rl_proc.stdin.close()
                rl_proc.wait(timeout=5)
            finally:
                rl_stop.set()
                rl_sock.close()
                rl_thread.join(timeout=2)
                if rl_proc.poll() is None: rl_proc.kill(); rl_proc.wait()
            print('PASS: official MCP SDK legacy/modern clients, grouped schemas, malformed input, metadata, concurrent ping, cancellation, and --external-peer')
        finally:
            if proc and proc.poll() is None:proc.kill();proc.wait()
            host.stop()

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--daemon',required=True);parser.add_argument('--cli',required=True);parser.add_argument('--tcp-only',action='store_true');run(parser.parse_args())
