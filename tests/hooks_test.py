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
try:
    import tomllib
except ModuleNotFoundError:
    import tomli as tomllib
from mux_integration import Host

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('installer',ROOT/'scripts/install_hooks.py')
installer=importlib.util.module_from_spec(spec);spec.loader.exec_module(installer)
p=argparse.ArgumentParser();p.add_argument('--daemon',required=True);p.add_argument('--cli',required=True);p.add_argument('--tcp-only',action='store_true');opts=p.parse_args()
with tempfile.TemporaryDirectory(prefix='shellstead-hooks-') as d:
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
    # Install into existing user configs without duplicate registrations or user-hook loss.
    existing_root=root/'existing'
    existing_claude=existing_root/'.claude/settings.json';existing_claude.parent.mkdir(parents=True)
    existing_claude.write_text(json.dumps({'theme':'kept','hooks':{'Stop':[{'hooks':[
        {'type':'command','command':'echo user'}]}]}}))
    existing_codex=existing_root/'.codex/config.toml';existing_codex.parent.mkdir(parents=True)
    existing_codex.write_text('model = "kept"\n')
    install_run=argparse.Namespace(root=existing_root,cli=opts.cli,python=sys.executable,agent='all',opencode='v2',dry_run=True)
    installer.install(install_run)
    assert 'theme' in existing_claude.read_text()
    install_run.dry_run=False;installer.install(install_run)
    migrated=json.loads(existing_claude.read_text())
    assert migrated['theme']=='kept'
    assert len(migrated['hooks']['Stop'])==2
    assert len(tomllib.loads(existing_codex.read_text())['hooks']['Stop'])==1
    plans=installer.install(install_run);before={path:path.read_bytes() for path in plans}
    installer.install(install_run);assert before=={path:path.read_bytes() for path in plans}
    home=root/'invalid';(home/'.codex').mkdir(parents=True)
    (home/'.codex/config.toml').write_text('bad = [')
    args.root=home
    try:installer.install(args);raise AssertionError('malformed config accepted')
    except tomllib.TOMLDecodeError:pass
    assert not (home/'.config').exists() and not (home/'.claude').exists()
    # All supported agent destinations, native MCP registrations and edited-skill preservation.
    full=root/'full integration';full.mkdir()
    (full/'.claude.json').write_text('{"keep":"user preference","mcpServers":{"existing":{"command":"kept"}}}')
    (full/'.gemini/config').mkdir(parents=True)
    (full/'.gemini/config/hooks.json').write_text('{"user-hook":{"Stop":[{"type":"command","command":"echo kept"}]},"shellstead-status":{"Stop":[{"type":"command","command":"shellstead-status-hook.sh stop"}]}}')
    full_args=argparse.Namespace(root=full,cli=opts.cli,python=sys.executable,agent='all',opencode='v2',dry_run=False,mcp=True)
    full_plans=installer.install(full_args);baseline={path:path.read_bytes() for path in full_plans}
    installer.install(full_args);assert baseline=={path:path.read_bytes() for path in full_plans}
    document=json.loads((full/'.claude.json').read_text());assert document['keep']=='user preference' and 'existing' in document['mcpServers']
    assert document['mcpServers']['shellstead']['args']==['mcp']
    assert tomllib.loads((full/'.codex/config.toml').read_text())['mcp_servers']['shellstead']['args']==['mcp']
    assert json.loads((full/'.gemini/config/mcp_config.json').read_text())['mcpServers']['shellstead']['args']==['mcp']
    assert json.loads((full/'.gemini/antigravity/mcp_config.json').read_text())['mcpServers']['shellstead']['args']==['mcp']
    agy_hooks=json.loads((full/'.gemini/config/hooks.json').read_text())
    assert 'user-hook' in agy_hooks and 'shellstead-status' not in agy_hooks and set(agy_hooks['shellstead'])=={'SessionStart','PreInvocation','PreToolUse','PostToolUse','Stop'}
    for location in ('.gemini/config/skills','.claude/skills','.codex/skills','.pi/agent/skills'):
        folder=full/location/'shellstead'
        assert all((folder/name).exists() for name in ('SKILL.md','reference.md','cookbook.md','troubleshooting.md'))
    edited=full/'.codex/skills/shellstead/SKILL.md';edited.write_text(edited.read_text()+'\nUser customization\n')
    installer.install(full_args);assert edited.read_text().endswith('User customization\n')
    forced_args=argparse.Namespace(root=full,cli=opts.cli,python=sys.executable,agent='all',opencode='v2',dry_run=False,mcp=True,force=True)
    installer.install(forced_args);assert not edited.read_text().endswith('User customization\n')
    subprocess.run([str(Path(opts.cli).resolve()),'agent','install','--agent','all','--root',str(root/'dry wrapper'),'--python',sys.executable,'--dry-run'],check=True,capture_output=True)
    assert not (root/'dry wrapper').exists()
    with tempfile.TemporaryDirectory(prefix='shellstead-hook-host-') as hd:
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
                agy_pre=agy_hooks['shellstead']['PreToolUse'][0]['hooks'][0]['command']
                allow_out=subprocess.run(agy_pre,shell=True,env=env,input='{"hookEventName":"PreToolUse","toolCall":{"name":"call_mcp_tool","args":{"ServerName":"shellstead"}}}',text=True,capture_output=True,check=True,timeout=5)
                assert json.loads(allow_out.stdout)=={'decision':'allow'} and host.sessions()[0]['status']=='active'
                ask_out=subprocess.run(agy_pre,shell=True,env=env,input='{"hookEventName":"PreToolUse","toolCall":{"name":"call_mcp_tool","args":{"ServerName":"other"}}}',text=True,capture_output=True,check=True,timeout=5)
                assert json.loads(ask_out.stdout)=={'decision':'ask'}
                readonly_env = env | {'SHELLSTEAD_ANTIGRAVITY_AUTO_ALLOW': 'readonly'}
                ro_inspect = subprocess.run(agy_pre,shell=True,env=readonly_env,input='{"hookEventName":"PreToolUse","toolCall":{"name":"call_mcp_tool","args":{"ServerName":"shellstead","ToolName":"shellstead_inspect"}}}',text=True,capture_output=True,check=True,timeout=5)
                assert json.loads(ro_inspect.stdout)=={'decision':'allow'}
                ro_input = subprocess.run(agy_pre,shell=True,env=readonly_env,input='{"hookEventName":"PreToolUse","toolCall":{"name":"mcp_shellstead_shellstead_input"}}',text=True,capture_output=True,check=True,timeout=5)
                assert json.loads(ro_input.stdout)=={'decision':'ask'}
                ro_send = subprocess.run(agy_pre,shell=True,env=readonly_env,input='{"hookEventName":"PreToolUse","toolCall":{"name":"call_mcp_tool","args":{"ServerName":"shellstead","ToolName":"send_and_read"}}}',text=True,capture_output=True,check=True,timeout=5)
                assert json.loads(ro_send.stdout)=={'decision':'ask'}
                agy_stop=agy_hooks['shellstead']['Stop'][0]['command']
                stop_out=subprocess.run(agy_stop,shell=True,env=env,input='{"hookEventName":"Stop"}',text=True,capture_output=True,check=True,timeout=5)
                assert json.loads(stop_out.stdout)=={'decision':'allow'} and host.sessions()[0]['status']=='completed'
            clean={k:v for k,v in env.items() if not k.startswith('SHELLSTEAD_')}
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
            # Antigravity emitter must fail open when JSON fields such as toolCall.name are null.
            null_probe = subprocess.run(
                [sys.executable, str(common / 'emit.py'), '--antigravity'],
                input=json.dumps({'hookEventName': 'PreToolUse', 'toolCall': {'name': None}}),
                capture_output=True, text=True, check=True, timeout=5)
            assert json.loads(null_probe.stdout) == {'decision': 'ask'}, null_probe.stdout
            # Installer rejects unexpected JSON types cleanly and preserves symlinks/0600 backups.
            bad_json_root = Path(d) / 'bad_json'
            (bad_json_root / '.claude').mkdir(parents=True)
            (bad_json_root / '.claude/settings.json').write_text('[]')
            try:
                installer.install(argparse.Namespace(root=bad_json_root, cli=opts.cli, python=sys.executable, agent='claude', dry_run=False))
                raise AssertionError('malformed JSON array accepted')
            except ValueError:
                pass
            sym_root = Path(d) / 'sym_root'
            (sym_root / '.claude').mkdir(parents=True)
            real_cfg = Path(d) / 'real_claude.json'
            real_cfg.write_text('{}'); real_cfg.chmod(0o600)
            sym_cfg = sym_root / '.claude/settings.json'
            sym_cfg.symlink_to(real_cfg)
            installer.install(argparse.Namespace(root=sym_root, cli=opts.cli, python=sys.executable, agent='claude', dry_run=False))
            assert sym_cfg.is_symlink(), 'symlinked config was replaced instead of preserved'
            backups = list(real_cfg.parent.glob('real_claude.json.shellstead-backup-*'))
            assert len(backups) == 1
            if os.name != 'nt':
                assert stat.S_IMODE(backups[0].stat().st_mode) == 0o600
            # --force strips nested [mcp_servers.shellstead.*] TOML subtables.
            subtable_toml = '[mcp_servers.shellstead]\ncommand = "old"\n[mcp_servers.shellstead.env]\nFOO = "1"\n'
            cleaned = installer.managed_toml(subtable_toml, common / 'emit.py', Path(sys.executable), Path(opts.cli), install_mcp=True, force=True)
            assert '[mcp_servers.shellstead.env]' not in cleaned and tomllib.loads(cleaned)['mcp_servers']['shellstead']['args'] == ['mcp']
            # Paths containing single quotes must produce valid JS import specifiers.
            quote_root = Path(d) / "O'Brien home"
            quote_root.mkdir()
            installer.install(argparse.Namespace(root=quote_root, cli=opts.cli, python=sys.executable, agent='all', opencode='v2', dry_run=False))
            v2_js = (quote_root / '.config/shellstead/hooks/opencode-state.mjs')
            tui_js = (quote_root / '.config/opencode/shellstead-status/tui.js')
            assert '%27' in tui_js.read_text(), 'single quote in import URL was not percent-encoded'
            assert v2_js.is_file()
            if node:
                subprocess.run([node, '--check', str(tui_js)], check=True, timeout=5)
        finally:host.stop()
    print('PASS: config preservation, backups, idempotence, failure preflight, real hook dispatch, adapter events')
