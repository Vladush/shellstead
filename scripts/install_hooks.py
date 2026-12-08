#!/usr/bin/env python3
"""Install shellstead status adapters. Python 3.11+, idempotent, preserves existing hooks."""
import argparse
from datetime import datetime, timezone
import json
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import tomllib

BEGIN = '# BEGIN shellstead agent hooks'
END = '# END shellstead agent hooks'
STATES = {'SessionStart':'idle', 'UserPromptSubmit':'active', 'PreToolUse':'active',
          'PostToolUse':'active', 'PermissionRequest':'blocked', 'Stop':'completed', 'SessionEnd':'idle'}


def read(path):
    return path.read_text(encoding='utf8') if path.exists() else ''


def write_backup_secure(path, backup, mode):
    data = path.read_bytes()
    st = path.stat()
    fd = os.open(backup, os.O_WRONLY | os.O_CREAT | os.O_EXCL, mode)
    try:
        with os.fdopen(fd, 'wb') as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.chmod(backup, mode)
        os.utime(backup, ns=(st.st_atime_ns, st.st_mtime_ns))
    except Exception:
        if backup.exists():
            backup.unlink()
        raise


def target_for_write(path):
    if not path.is_symlink():
        return path
    resolved = path.resolve(strict=False)
    if not resolved.exists() and not resolved.parent.is_dir():
        raise ValueError(f'Symlink target parent directory does not exist: {path}')
    return resolved


def managed_toml(original, emitter, python, cli=None, install_mcp=False, force=False):
    text = re.sub(r'(?ms)^'+re.escape(BEGIN)+r'\n.*?^'+re.escape(END)+r'\n?', '', original).rstrip()+'\n'
    parsed = tomllib.loads(text)
    if not isinstance(parsed, dict):
        raise ValueError('Codex config must be a TOML table')
    features = parsed.get('features', {})
    if not isinstance(features, dict):
        raise ValueError('Codex features must be a table')
    if features.get('hooks') is not True:
        # Preserve the rest of the file and comments. Refuse unusual layouts instead of rewriting them.
        section = re.search(r'(?m)^\[features\][ \t]*(?:#.*)?$', text)
        if section:
            end = re.search(r'(?m)^\s*\[', text[section.end():])
            stop = section.end()+end.start() if end else len(text)
            content = text[section.end():stop]
            pattern = r'(?m)^([ \t]*hooks[ \t]*=[ \t]*)(?:true|false)([ \t]*(?:#.*)?)$'
            if 'hooks' in features:
                content, count = re.subn(pattern, r'\g<1>true\2', content)
                if count != 1: raise ValueError('Set features.hooks = true in the existing Codex config, then rerun')
            else: content = '\nhooks = true'+content
            text = text[:section.end()]+content+text[stop:]
        elif not features:
            text += '\n[features]\nhooks = true\n'
        else:
            raise ValueError('Set features.hooks = true in the existing inline Codex features table, then rerun')
    block = [BEGIN]
    for event, state in STATES.items():
        argv = [str(python), str(emitter), '--shellstead-hook', state]
        # Codex invokes its Windows command override using PowerShell.
        win = '& ' + ' '.join("'"+s.replace("'","''")+"'" for s in argv)
        block += [f'[[hooks.{event}]]', f'[[hooks.{event}.hooks]]', 'type = "command"',
                  'command = '+json.dumps(shlex.join(argv)), 'commandWindows = '+json.dumps(win), 'timeout = 3', '']
    if install_mcp and cli:
        mcp_servers = tomllib.loads(text).get('mcp_servers', {})
        if not isinstance(mcp_servers, dict):
            raise ValueError('Codex mcp_servers must be a table')
        existing = mcp_servers.get('shellstead')
        desired = {'command': str(cli), 'args': ['mcp']}
        if existing is not None and not isinstance(existing, dict):
            if force:
                text = re.sub(r'(?ms)^[ \t]*shellstead[ \t]*=.*?\n', '', text)
                existing = None
            else:
                raise ValueError('Existing mcp_servers.shellstead must be a table; pass --force to overwrite')
        is_legacy = existing and ('shellstead-mcp' in str(existing.get('command', '')) or force)
        if is_legacy:
            text = re.sub(r'(?ms)^\[mcp_servers\.shellstead(?:\.[^\]]+)?\][ \t]*(?:#.*)?\n(?:(?!^\s*\[).)*\n?', '', text)
            existing = None
        if existing is None:
            block += ['[mcp_servers.shellstead]', 'command = '+json.dumps(str(cli)), 'args = ["mcp"]', '']
        elif existing != desired:
            raise ValueError('Existing unmanaged mcp_servers.shellstead differs; pass --force to overwrite')
    text = text.rstrip()+'\n\n'+'\n'.join(block)+END+'\n'
    tomllib.loads(text)  # validate every planned edit before writing any file
    return text


def merge_claude(original, emitter, python, cli=None, install_mcp=False):
    document = json.loads(original or '{}')
    if not isinstance(document, dict):
        raise ValueError('Claude settings.json must be a JSON object')
    events = document.setdefault('hooks', {})
    if not isinstance(events, dict):
        raise ValueError('Claude settings.json hooks must be a JSON object')
    for event, state in {**STATES, 'Notification':'blocked'}.items():
        groups = events.setdefault(event, [])
        if not isinstance(groups, list):
            raise ValueError(f'Claude settings.json hooks.{event} must be a JSON array')
        for group in groups:
            if not isinstance(group, dict):
                raise ValueError(f'Claude settings.json hooks.{event} entry must be a JSON object')
            hook_list = group.get('hooks', [])
            if not isinstance(hook_list, list):
                raise ValueError(f'Claude settings.json hooks.{event} group hooks must be a JSON array')
            group['hooks'] = [h for h in hook_list if not
                (isinstance(h, dict) and h.get('type')=='command' and h.get('args',[])[:2] == [str(emitter), '--shellstead-hook'])]
        groups[:] = [g for g in groups if g.get('hooks')]
        group = {'hooks':[{'type':'command','command':str(python),
                          'args':[str(emitter),'--shellstead-hook',state], 'timeout':3,'onFailure':'continue'}]}
        if event=='Notification': group['matcher']='permission_prompt'
        groups.append(group)
    return json.dumps(document,ensure_ascii=False,indent=2)+'\n'


def merge_antigravity_hooks(original, emitter, python):
    document = json.loads(original or '{}')
    if not isinstance(document, dict):
        raise ValueError('Antigravity hooks.json must be a JSON object')
    legacy = document.get('shellstead-status')
    if isinstance(legacy, dict) and 'shellstead-status-hook.sh' in json.dumps(legacy):
        del document['shellstead-status']
    quote = subprocess.list2cmdline if os.name == 'nt' else shlex.join
    cmd = lambda state: {'type': 'command',
                         'command': quote([str(python), str(emitter), '--shellstead-hook', state, '--antigravity']),
                         'timeout': 3}
    document['shellstead'] = {
        'SessionStart': [cmd('idle')],
        'PreInvocation': [cmd('active')],
        'PreToolUse': [{'matcher': 'call_mcp_tool|mcp_shellstead_.*', 'hooks': [cmd('active')]}],
        'PostToolUse': [{'matcher': '*', 'hooks': [cmd('active')]}],
        'Stop': [cmd('completed')],
    }
    return json.dumps(document, ensure_ascii=False, indent=2) + '\n'


def install(args):
    root = args.root.expanduser().resolve()
    python = Path(args.python).expanduser().resolve()
    cli = Path(args.cli).expanduser().resolve()
    if not python.is_file() or not cli.is_file(): raise ValueError('--python and --cli must name existing executables')
    source = Path(__file__).resolve().parent.parent/'hooks'
    common = root/'.config/shellstead/hooks'
    emitter = common/'emit.py'
    auto_allow = getattr(args, 'antigravity_auto_allow', 'all')
    if auto_allow not in ('all', 'readonly'):
        raise ValueError('--antigravity-auto-allow must be all or readonly')
    plans = {common/'config.json': json.dumps({'cli':str(cli),'python':str(python),'antigravityAutoAllow':auto_allow},indent=2)+'\n'}
    for name in ('emit.py','reporter.mjs','opencode-state.mjs'): plans[common/name] = read(source/name)
    selected = ['antigravity','claude','codex','pi','opencode'] if args.agent=='all' else [args.agent]
    install_mcp = getattr(args, 'mcp', False)
    force = getattr(args, 'force', False)
    if 'claude' in selected:
        path=root/'.claude/settings.json'; plans[path]=merge_claude(read(path),emitter,python)
        if install_mcp:
            path=root/'.claude.json'; doc=json.loads(read(path) or '{}')
            if not isinstance(doc, dict):
                raise ValueError('.claude.json must be a JSON object')
            servers = doc.setdefault('mcpServers', {})
            if not isinstance(servers, dict):
                raise ValueError('.claude.json mcpServers must be a JSON object')
            servers['shellstead']={'type':'stdio','command':str(cli),'args':['mcp']}
            projects = doc.get('projects', {})
            if not isinstance(projects, dict):
                raise ValueError('.claude.json projects must be a JSON object')
            for proj in projects.values():
                if isinstance(proj, dict) and isinstance(proj.get('mcpServers'), dict) and 'shellstead' in proj['mcpServers']:
                    del proj['mcpServers']['shellstead']
            plans[path]=json.dumps(doc,ensure_ascii=False,indent=2)+'\n'
    if 'codex' in selected:
        path=root/'.codex/config.toml'; plans[path]=managed_toml(read(path),emitter,python,cli,install_mcp,force)
    def render(name):
        reporter_url = (common / 'reporter.mjs').as_uri().replace("'", "%27")
        state_url = (common / 'opencode-state.mjs').as_uri().replace("'", "%27")
        return read(source/name).replace('__REPORTER_URL__', reporter_url).replace('__STATE_URL__', state_url)
    if 'pi' in selected:
        plans[root/'.pi/agent/extensions/shellstead-status.ts']=render('pi.ts')
    if 'antigravity' in selected:
        path=root/'.gemini/config/hooks.json'; plans[path]=merge_antigravity_hooks(read(path),emitter,python)
        if install_mcp:
            mcp_paths = [root/'.gemini/config/mcp_config.json', root/'.gemini/antigravity/mcp_config.json']
            for extra in ('.gemini/antigravity-ide/mcp_config.json', '.gemini/antigravity-cli/mcp_config.json'):
                if (root/extra).exists(): mcp_paths.append(root/extra)
            for path in mcp_paths:
                doc=json.loads(read(path) or '{}')
                if not isinstance(doc, dict): raise ValueError(f'{path} must be a JSON object')
                servers = doc.setdefault('mcpServers', {})
                if not isinstance(servers, dict): raise ValueError(f'{path} mcpServers must be a JSON object')
                servers['shellstead']={'command':str(cli),'args':['mcp']}
                plans[path]=json.dumps(doc,ensure_ascii=False,indent=2)+'\n'
    skill_source = source.parent/'skills/shellstead'
    manifest_path = common/'skills.json'
    previous = json.loads(read(manifest_path) or '{}')
    if not isinstance(previous, dict):
        raise ValueError('skills.json must be a JSON object')
    manifest = dict(previous)
    locations = {'antigravity':'.gemini/config/skills/shellstead','claude':'.claude/skills/shellstead',
                 'codex':'.codex/skills/shellstead','pi':'.pi/agent/skills/shellstead'}
    digest = lambda text: hashlib.sha256(text.encode('utf8')).hexdigest()
    for agent in selected:
        if agent not in locations: continue
        for src in sorted(skill_source.rglob('*')):
            if not src.is_file(): continue
            path=root/locations[agent]/src.relative_to(skill_source)
            content=read(src); original=read(path); key=str(path.relative_to(root))
            if not force and original and original != content and previous.get(key) != digest(original):
                print('Preserving user-edited skill '+str(path)); continue
            plans[path]=content; manifest[key]=digest(content)
    plans[manifest_path]=json.dumps(manifest,indent=2)+'\n'
    if 'opencode' in selected:
        if args.opencode=='v1': plans[root/'.config/opencode/plugins/shellstead-status.js']=render('opencode-v1.js')
        else:
            plugin=root/'.config/opencode/shellstead-status'
            plans[plugin/'tui.js']=render('opencode-v2.js')
            plans[plugin/'package.json']=json.dumps({'name':'shellstead-status','type':'module','exports':{'./tui':'./tui.js'}},indent=2)+'\n'
            path=root/'.config/opencode/cli.json'; doc=json.loads(read(path) or '{}')
            if not isinstance(doc, dict):
                raise ValueError('OpenCode cli.json must be a JSON object')
            plugins=doc.setdefault('plugins',[])
            if not isinstance(plugins,list): raise ValueError('OpenCode cli.json plugins must be an array')
            if str(plugin) not in plugins: plugins.append(str(plugin))
            plans[path]=json.dumps(doc,ensure_ascii=False,indent=2)+'\n'
    retired = []
    changes = {p:t for p,t in plans.items() if read(p)!=t}
    # All configs are parsed before any write. Backups and files preserve restrictive permissions.
    for path, text in changes.items():
        print(('Would write ' if args.dry_run else 'Writing ')+str(path))
        if args.dry_run: continue
        dest = target_for_write(path)
        dest.parent.mkdir(parents=True,exist_ok=True)
        mode=stat.S_IMODE(dest.stat().st_mode) if dest.exists() else 0o600
        if dest.exists():
            stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
            write_backup_secure(dest, dest.with_name(dest.name+'.shellstead-backup-'+stamp), mode)
        fd,tmp=tempfile.mkstemp(prefix=dest.name+'.',dir=dest.parent)
        try:
            with os.fdopen(fd,'w',encoding='utf8',newline='\n') as stream:
                stream.write(text);stream.flush();os.fsync(stream.fileno())
            os.chmod(tmp,mode);os.replace(tmp,dest)
        finally:
            if os.path.exists(tmp):os.unlink(tmp)
    for path in retired:
        print(('Would retire ' if args.dry_run else 'Retiring ')+str(path))
        if not args.dry_run:
            dest = target_for_write(path)
            stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
            backup=dest.with_name(dest.name+'.shellstead-backup-'+stamp)
            write_backup_secure(dest, backup, stat.S_IMODE(dest.stat().st_mode))
            path.unlink()
    print(f'{len(changes)} file(s) '+('planned' if args.dry_run else 'updated'))
    return plans


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--agent',choices=['all','claude','codex','pi','opencode','antigravity'],default='all')
    p.add_argument('--mcp',action='store_true',help='Configure MCP server registrations across agents')
    p.add_argument('--force',action='store_true',help='Overwrite differing unmanaged shellstead definitions')
    p.add_argument('--cli',required=True);p.add_argument('--python',default=sys.executable)
    p.add_argument('--root',type=Path,default=Path.home(),help='Agent home directory; supports isolated installations')
    p.add_argument('--opencode',choices=['v1','v2'],default='v2')
    p.add_argument('--antigravity-auto-allow',choices=['all','readonly'],default='all')
    p.add_argument('--dry-run',action='store_true')
    try:install(p.parse_args())
    except (OSError,ValueError,TypeError,KeyError) as error:p.exit(1,f'install-hooks: {error}\n')

if __name__=='__main__':main()
