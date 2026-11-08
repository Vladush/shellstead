#!/usr/bin/env python3
"""Install shellstead status adapters. Python 3.11+, idempotent, preserves existing hooks."""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import sys
import tempfile
import tomllib

BEGIN = '# BEGIN shellstead agent hooks'
END = '# END shellstead agent hooks'
STATES = {'SessionStart':'idle', 'UserPromptSubmit':'active', 'PreToolUse':'active',
          'PostToolUse':'active', 'PermissionRequest':'blocked', 'Stop':'completed', 'SessionEnd':'idle'}


def read(path):
    return path.read_text(encoding='utf8') if path.exists() else ''


def managed_toml(original, emitter, python):
    original = re.sub(r'(?ms)^# BEGIN agterm-x agent hooks\n.*?^# END agterm-x agent hooks\n?', '', original)
    text = re.sub(r'(?ms)^'+re.escape(BEGIN)+r'\n.*?^'+re.escape(END)+r'\n?', '', original).rstrip()+'\n'
    parsed = tomllib.loads(text)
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
    text = text.rstrip()+'\n\n'+'\n'.join(block)+END+'\n'
    tomllib.loads(text)  # validate every planned edit before writing any file
    return text


def merge_claude(original, emitter, python):
    document = json.loads(original or '{}')
    events = document.setdefault('hooks', {})
    for event, state in {**STATES, 'Notification':'blocked'}.items():
        groups = events.setdefault(event, [])
        for group in groups:
            group['hooks'] = [h for h in group.get('hooks', []) if not
                (h.get('type')=='command' and h.get('args',[])[:2] in ([str(emitter), '--shellstead-hook'],
                    [str(emitter.parents[2]/'agterm-x/hooks/emit.py'), '--agterm-x-hook']))]
        groups[:] = [g for g in groups if g.get('hooks')]
        group = {'hooks':[{'type':'command','command':str(python),
                          'args':[str(emitter),'--shellstead-hook',state], 'timeout':3,'onFailure':'continue'}]}
        if event=='Notification': group['matcher']='permission_prompt'
        groups.append(group)
    return json.dumps(document,ensure_ascii=False,indent=2)+'\n'


def install(args):
    root = args.root.expanduser().resolve()
    python = Path(args.python).expanduser().resolve()
    cli = Path(args.cli).expanduser().resolve()
    if not python.is_file() or not cli.is_file(): raise ValueError('--python and --cli must name existing executables')
    source = Path(__file__).resolve().parent.parent/'hooks'
    common = root/'.config/shellstead/hooks'
    emitter = common/'emit.py'
    plans = {common/'config.json': json.dumps({'cli':str(cli),'python':str(python)},indent=2)+'\n'}
    for name in ('emit.py','reporter.mjs','opencode-state.mjs'): plans[common/name] = read(source/name)
    selected = ['claude','codex','pi','opencode'] if args.agent=='all' else [args.agent]
    if 'claude' in selected:
        path=root/'.claude/settings.json'; plans[path]=merge_claude(read(path),emitter,python)
    if 'codex' in selected:
        path=root/'.codex/config.toml'; plans[path]=managed_toml(read(path),emitter,python)
    def render(name):
        return read(source/name).replace('__REPORTER_URL__',(common/'reporter.mjs').as_uri()).replace('__STATE_URL__',(common/'opencode-state.mjs').as_uri())
    if 'pi' in selected: plans[root/'.pi/agent/extensions/shellstead-status.ts']=render('pi.ts')
    if 'opencode' in selected:
        if args.opencode=='v1': plans[root/'.config/opencode/plugins/shellstead-status.js']=render('opencode-v1.js')
        else:
            plugin=root/'.config/opencode/shellstead-status'
            plans[plugin/'tui.js']=render('opencode-v2.js')
            plans[plugin/'package.json']=json.dumps({'name':'shellstead-status','type':'module','exports':{'./tui':'./tui.js'}},indent=2)+'\n'
            path=root/'.config/opencode/cli.json'; doc=json.loads(read(path) or '{}')
            plugins=doc.setdefault('plugins',[])
            if not isinstance(plugins,list): raise ValueError('OpenCode cli.json plugins must be an array')
            plugins[:] = [x for x in plugins if x != str(root/'.config/opencode/agterm-x-status')]
            if str(plugin) not in plugins: plugins.append(str(plugin))
            plans[path]=json.dumps(doc,ensure_ascii=False,indent=2)+'\n'
    # Retire only generated legacy adapters whose import identifies our old reporter.
    legacy = root/'.config/agterm-x/hooks/reporter.mjs'
    retired = []
    candidates = []
    if 'pi' in selected: candidates.append(root/'.pi/agent/extensions/agterm-x-status.ts')
    if 'opencode' in selected:
        candidates += [root/'.config/opencode/plugins/agterm-x-status.js',
                       root/'.config/opencode/agterm-x-status/tui.js']
    for path in candidates:
        if path.exists():
            if legacy.as_uri() not in read(path):
                raise ValueError(f'Cannot migrate modified legacy adapter: {path}')
            retired.append(path)
    changes = {p:t for p,t in plans.items() if read(p)!=t}
    # All configs are parsed before any write. Backups and files preserve restrictive permissions.
    for path, text in changes.items():
        print(('Would write ' if args.dry_run else 'Writing ')+str(path))
        if args.dry_run: continue
        path.parent.mkdir(parents=True,exist_ok=True)
        mode=stat.S_IMODE(path.stat().st_mode) if path.exists() else 0o600
        if path.exists():
            stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
            shutil.copy2(path,path.with_name(path.name+'.shellstead-backup-'+stamp))
        fd,tmp=tempfile.mkstemp(prefix=path.name+'.',dir=path.parent)
        try:
            with os.fdopen(fd,'w',encoding='utf8',newline='\n') as stream:
                stream.write(text);stream.flush();os.fsync(stream.fileno())
            os.chmod(tmp,mode);os.replace(tmp,path)
        finally:
            if os.path.exists(tmp):os.unlink(tmp)
    for path in retired:
        print(('Would retire ' if args.dry_run else 'Retiring ')+str(path))
        if not args.dry_run:
            stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
            backup=path.with_name(path.name+'.shellstead-backup-'+stamp)
            shutil.copy2(path,backup)
            path.unlink()
    print(f'{len(changes)} file(s) '+('planned' if args.dry_run else 'updated'))
    return plans


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--agent',choices=['all','claude','codex','pi','opencode'],default='all')
    p.add_argument('--cli',required=True);p.add_argument('--python',default=sys.executable)
    p.add_argument('--root',type=Path,default=Path.home(),help='Agent home directory; supports isolated installations')
    p.add_argument('--opencode',choices=['v1','v2'],default='v2')
    p.add_argument('--dry-run',action='store_true')
    try:install(p.parse_args())
    except (OSError,ValueError,TypeError,KeyError) as error:p.exit(1,f'install-hooks: {error}\n')

if __name__=='__main__':main()
