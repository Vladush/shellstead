"""Installer preservation/idempotence, actual hook→CLI→daemon, JS adapter event fixtures."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import tomllib
from mux_integration import Host

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('installer',ROOT/'scripts/install_hooks.py')
installer=importlib.util.module_from_spec(spec);spec.loader.exec_module(installer)
p=argparse.ArgumentParser();p.add_argument('--daemon',required=True);p.add_argument('--cli',required=True);p.add_argument('--tcp-only',action='store_true');opts=p.parse_args()
with tempfile.TemporaryDirectory(prefix='agx-hooks-') as d:
    root=Path(d)/'home with spaces';root.mkdir()
    config=root/'.claude/settings.json';config.parent.mkdir()
    original={'theme':'dark','hooks':{'Stop':[{'hooks':[{'type':'command','command':'echo user hook'}]}]}}
    config.write_text(json.dumps(original));config.chmod(0o600)
    codex=root/'.codex/config.toml';codex.parent.mkdir()
    codex.write_text('# keep this comment\nmodel = "existing-model"\n[features]\nhooks = false # keep comment\n\n[[hooks.Stop]]\n[[hooks.Stop.hooks]]\ntype = "command"\ncommand = "echo user hook"\n')
    args=argparse.Namespace(root=root,cli=opts.cli,python=sys.executable,agent='all',opencode='v2',dry_run=True)
    installer.install(args)
    assert json.loads(config.read_text())==original and not (root/'.config').exists()
    args.dry_run=False;plans=installer.install(args)
    baseline={path:path.read_bytes() for path in plans}
    installer.install(args)
    assert baseline=={path:path.read_bytes() for path in plans}
    assert '# keep this comment' in codex.read_text() and '# keep comment' in codex.read_text()
    parsed=tomllib.loads(codex.read_text());assert parsed['model']=='existing-model' and parsed['features']['hooks']
    assert parsed['hooks']['Stop'][0]['hooks'][0]['command']=='echo user hook'
    assert len(parsed['hooks']['Stop'])==2
    if os.name!='nt':assert stat.S_IMODE(config.stat().st_mode)==0o600
    assert len(list(config.parent.glob('*.agterm-x-backup-*')))==1
    common=root/'.config/agterm-x/hooks'
    home=root/'invalid';(home/'.codex').mkdir(parents=True)
    (home/'.codex/config.toml').write_text('bad = [')
    args.root=home
    try:installer.install(args);raise AssertionError('malformed config accepted')
    except tomllib.TOMLDecodeError:pass
    assert not (home/'.config').exists() and not (home/'.claude').exists()
    with tempfile.TemporaryDirectory(prefix='agx-hook-host-') as hd:
        host=Host(opts.daemon,opts.cli,hd,opts.tcp_only)
        try:
            sid=host.sessions()[0]['id']
            env=os.environ|{'AGTERM_SOCKET':host.endpoint,'AGTERM_TOKEN_FILE':str(host.token_path),
                'AGTERM_SESSION_ID':sid,'AGTERM_PANE_ID':host.sessions()[0]['surfaces'][0]['paneID']}
            handler=json.loads(config.read_text())['hooks']['PermissionRequest'][0]['hooks'][0]
            subprocess.run([handler['command'],*handler['args']],env=env,check=True,timeout=5)
            assert host.sessions()[0]['status']=='blocked'
            command=parsed['hooks']['Stop'][-1]['hooks'][0]['command']
            # Exercise the POSIX generated command as the agent invokes it.
            if os.name!='nt':
                subprocess.run(command,shell=True,env=env,check=True,timeout=5)
                assert host.sessions()[0]['status']=='completed'
            clean={k:v for k,v in env.items() if not k.startswith('AGTERM_')}
            subprocess.run([sys.executable,str(common/'emit.py'),'idle'],env=clean,check=True,timeout=5)
            assert host.sessions()[0]['status']!='idle'
            node=shutil.which('node')
            if node:
                # Remove only TypeScript's type syntax to run the same Pi logic in the fixture.
                pi=(root/'.pi/agent/extensions/agterm-x-status.ts').read_text()
                pi='\n'.join(line for line in pi.splitlines() if not line.startswith('import type')).replace('(pi: ExtensionAPI)','(pi)')
                fixture=root/'pi-test.mjs';fixture.write_text(pi)
                script=root/'events-test.mjs'
                script.write_text('''import assert from 'node:assert/strict';
import { AgentState } from '''+json.dumps((common/'opencode-state.mjs').as_uri())+''';
import piPlugin from '''+json.dumps(fixture.as_uri())+''';
import plugin from '''+json.dumps((root/'.config/opencode/agterm-x-status/tui.js').as_uri())+''';
const state = new AgentState();
state.update('session.execution.started',{sessionID:'parent'});
state.update('session.execution.started',{sessionID:'child'});
state.update('session.execution.succeeded',{sessionID:'child'});
assert.equal(state.value(),'active');
state.update('permission.asked',{sessionID:'parent',id:'a'});
state.update('permission.asked',{sessionID:'child',id:'b'});
state.update('permission.replied',{sessionID:'parent',requestID:'a'});
assert.equal(state.value(),'blocked');
state.update('permission.replied',{sessionID:'child',requestID:'b'});
assert.equal(state.value(),'active');
state.update('session.execution.succeeded',{sessionID:'parent'});
assert.equal(state.value(),'completed');
const events = new Map();piPlugin({on:(name,fn)=>events.set(name,fn)});
for (const name of ['agent_start','ui_prompt_start','ui_prompt_end','agent_settled']) await events.get(name)();
let listen;
const dispose=plugin.setup({ui:{router:{current:()=>({type:'session',sessionID:'s'})}},
 data:{listen:fn=>{listen=fn;return ()=>{}},session:{family:()=>['s'],get:()=>({})}}});
listen({details:{type:'session.execution.started',data:{sessionID:'s'}}});
listen({details:{type:'session.execution.succeeded',data:{sessionID:'other'}}});
listen({details:{type:'form.created',data:{form:{id:'f',sessionID:'s'}}}});
listen({details:{type:'form.replied',data:{id:'f',sessionID:'s'}}});
listen({details:{type:'session.execution.succeeded',data:{sessionID:'s'}}});
// Reporter queue is bounded per spawn; allow it to finish then dispose the interval.
await new Promise(resolve=>setTimeout(resolve,500));dispose();
''')
                anchor=host.rpc('events.read')['events']
                subprocess.run([node,str(script)],env=env,check=True,timeout=20)
                events=host.rpc('events.read',{'run':anchor['run'],'after':str(anchor['next'])})['events']['items']
                states=[e['payload']['status'] for e in events if e['kind']=='status']
                assert states[:4]==['active','blocked','active','completed'],states
                assert states[-1]=='idle' and 'blocked' in states[4:],states
            else:print('Node unavailable: JS adapter execution SKIPPED')
        finally:host.stop()
    print('PASS: config preservation, backups, idempotence, failure preflight, real hook dispatch, adapter events')
