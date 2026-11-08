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
    assert len(list(config.parent.glob('*.shellstead-backup-*')))==1
    common=root/'.config/shellstead/hooks'
    # Upgrade legacy managed configs without duplicate registrations or user-hook loss.
    legacy_root=root/'legacy'; legacy_common=legacy_root/'.config/agterm-x/hooks'
    old_emitter=legacy_common/'emit.py'; old_reporter=(legacy_common/'reporter.mjs').as_uri()
    legacy_claude=legacy_root/'.claude/settings.json';legacy_claude.parent.mkdir(parents=True)
    legacy_claude.write_text(json.dumps({'theme':'kept','hooks':{'Stop':[{'hooks':[
        {'type':'command','command':'echo user'},
        {'type':'command','command':sys.executable,'args':[str(old_emitter),'--agterm-x-hook','completed']}]}]}}))
    legacy_codex=legacy_root/'.codex/config.toml';legacy_codex.parent.mkdir(parents=True)
    legacy_codex.write_text('model = "kept"\n# BEGIN agterm-x agent hooks\n[[hooks.Stop]]\n[[hooks.Stop.hooks]]\ntype = "command"\ncommand = "old"\n# END agterm-x agent hooks\n')
    legacy_pi=legacy_root/'.pi/agent/extensions/agterm-x-status.ts';legacy_pi.parent.mkdir(parents=True)
    legacy_pi.write_text("import { reporter } from '"+old_reporter+"';\n")
    old_plugin=legacy_root/'.config/opencode/agterm-x-status'
    old_plugin.mkdir(parents=True);(old_plugin/'tui.js').write_text("import { reporter } from '"+old_reporter+"';\n")
    plugin_config=old_plugin.parent/'cli.json'
    plugin_config.write_text(json.dumps({'plugins':['user-plugin',str(old_plugin)]}))
    migration=argparse.Namespace(root=legacy_root,cli=opts.cli,python=sys.executable,agent='all',opencode='v2',dry_run=True)
    installer.install(migration)
    assert legacy_pi.exists() and '--agterm-x-hook' in legacy_claude.read_text()
    migration.dry_run=False;installer.install(migration)
    assert not legacy_pi.exists() and not (old_plugin/'tui.js').exists()
    assert list(legacy_pi.parent.glob('agterm-x-status.ts.shellstead-backup-*'))
    migrated=json.loads(legacy_claude.read_text())
    assert migrated['theme']=='kept' and '--agterm-x-hook' not in legacy_claude.read_text()
    assert len(migrated['hooks']['Stop'])==2
    assert len(tomllib.loads(legacy_codex.read_text())['hooks']['Stop'])==1
    assert json.loads(plugin_config.read_text())['plugins']==['user-plugin',str(old_plugin.parent/'shellstead-status')]
    assert 'agterm-x agent hooks' not in legacy_codex.read_text()
    plans=installer.install(migration);before={path:path.read_bytes() for path in plans}
    installer.install(migration);assert before=={path:path.read_bytes() for path in plans}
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
            env=os.environ|{'SHELLSTEAD_SOCKET':host.endpoint,'SHELLSTEAD_TOKEN_FILE':str(host.token_path),
                'SHELLSTEAD_SESSION_ID':sid,'SHELLSTEAD_PANE_ID':host.sessions()[0]['surfaces'][0]['paneID']}
            handler=json.loads(config.read_text())['hooks']['PermissionRequest'][0]['hooks'][0]
            subprocess.run([handler['command'],*handler['args']],env=env,check=True,timeout=5)
            assert host.sessions()[0]['status']=='blocked'
            command=parsed['hooks']['Stop'][-1]['hooks'][0]['command']
            # Exercise the POSIX generated command as the agent invokes it.
            if os.name!='nt':
                subprocess.run(command,shell=True,env=env,check=True,timeout=5)
                assert host.sessions()[0]['status']=='completed'
            legacy_env={k:v for k,v in os.environ.items() if not k.startswith(('SHELLSTEAD_','AGTERM_'))}
            legacy_env.update({k.replace('SHELLSTEAD_','AGTERM_'):v for k,v in env.items() if k.startswith('SHELLSTEAD_')})
            subprocess.run([sys.executable,str(common/'emit.py'),'active'],env=legacy_env,check=True,timeout=5)
            assert host.sessions()[0]['status']=='active'
            clean={k:v for k,v in env.items() if not k.startswith(('SHELLSTEAD_','AGTERM_'))}
            subprocess.run([sys.executable,str(common/'emit.py'),'idle'],env=clean,check=True,timeout=5)
            assert host.sessions()[0]['status']!='idle'
            node=shutil.which('node')
            if node:
                # Remove only TypeScript's type syntax to run the same Pi logic in the fixture.
                pi=(root/'.pi/agent/extensions/shellstead-status.ts').read_text()
                pi='\n'.join(line for line in pi.splitlines() if not line.startswith('import type')).replace('(pi: ExtensionAPI)','(pi)')
                fixture=root/'pi-test.mjs';fixture.write_text(pi)
                script=root/'events-test.mjs'
                script.write_text('''import assert from 'node:assert/strict';
import { AgentState } from '''+json.dumps((common/'opencode-state.mjs').as_uri())+''';
import piPlugin from '''+json.dumps(fixture.as_uri())+''';
import plugin from '''+json.dumps((root/'.config/opencode/shellstead-status/tui.js').as_uri())+''';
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
