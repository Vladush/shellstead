"""Run an already built native configuration and retain a portable evidence receipt.

Requires the actual target OS; cross-compilation never satisfies --expect-platform.
GUI checks are opt-in and require a logged-in graphical session (or explicit Xvfb).
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import socket
import subprocess
import sys
import time
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--configuration', default='Release')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--expect-platform', choices=['Windows', 'Darwin', 'Linux'], required=True)
    parser.add_argument('--gui', action='store_true')
    args = parser.parse_args()
    if platform.system() != args.expect_platform:
        parser.error(f'expected native {args.expect_platform}; actual host is {platform.system()}')
    build, output = args.build_dir.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    suffix = '.exe' if os.name == 'nt' else ''

    def executable(name):
        for folder in [build / args.configuration, build]:
            path = folder / (name + suffix)
            if path.is_file():
                return str(path)
        raise FileNotFoundError(f'{name} missing in {build}; build first')

    daemon, cli = executable('shellstead-muxd'), executable('shellsteadctl')
    cache = {}
    for line in (build / 'CMakeCache.txt').read_text().splitlines():
        if line.startswith(('CMAKE_BUILD_TYPE:', 'CMAKE_CXX_FLAGS:', 'CMAKE_CXX_COMPILER:',
                            'CMAKE_GENERATOR:', 'SHELLSTEAD_BUILD_GUI:', 'SHELLSTEAD_WEBENGINE:')):
            key, value = line.split('=', 1)
            cache[key.split(':')[0]] = value
    source_files = [ROOT / 'CMakeLists.txt', *sorted((ROOT / 'src').rglob('*.cpp')),
                    *sorted((ROOT / 'include').rglob('*.hpp')), ROOT / 'protocol/commands.json']
    report = {'recorded_at': datetime.now(timezone.utc).isoformat(), 'result': 'running',
              'platform': platform.platform(), 'machine': platform.machine(),
              'python': sys.version, 'build_cache': cache, 'configuration': args.configuration,
              'display': {key: os.environ.get(key) for key in
                          ['QT_QPA_PLATFORM', 'QSG_RHI_BACKEND', 'LIBGL_ALWAYS_SOFTWARE', 'DISPLAY', 'WAYLAND_DISPLAY']},
              'daemon_sha256': hashlib.sha256(Path(daemon).read_bytes()).hexdigest(),
              'source_sha256': {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
                                for path in source_files}, 'checks': [],
              'limits': ['No claim of physical presentation timing, hotkey focus or multi-monitor correctness.',
                         'Linux /proc-only lifecycle/resource tests explicitly skip on Windows/macOS.',
                         'GUI smoke uses injected Qt events; real global shortcut/focus checks remain manual.']}

    def save():
        temporary = output / 'native-validation.json.tmp'
        temporary.write_text(json.dumps(report, indent=2) + '\n')
        temporary.replace(output / 'native-validation.json')

    def run(name, command):
        began = time.monotonic()
        log_path = output / (name + '.log')
        with log_path.open('w', encoding='utf8') as log:
            result = subprocess.run(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
        report['checks'].append({'name': name, 'command': command, 'exit_code': result.returncode,
                                 'elapsed_seconds': time.monotonic() - began, 'log': name + '.log'})
        save()
        print(f'{name}: exit {result.returncode}', flush=True)
        if result.returncode != 0:
            lines = log_path.read_text(encoding='utf8', errors='replace').splitlines()
            if lines:
                print(f'--- {name} tail ---', file=sys.stderr, flush=True)
                for line in lines[-40:]:
                    print(line, file=sys.stderr, flush=True)

    save()
    run('ctest', ['ctest', '--test-dir', str(build), '-C', args.configuration,
                 '--output-on-failure', '--timeout', '120', '--output-junit', str(output / 'ctest.xml')])
    if (output / 'ctest.xml').exists():
        cases = ET.parse(output / 'ctest.xml').getroot().findall('.//testcase')
        report['ctest_cases'] = [{'name': case.attrib['name'],
                                 'result': 'skipped' if case.find('skipped') is not None else
                                           'failed' if case.find('failure') is not None or case.find('error') is not None else 'passed'}
                                for case in cases]
    transports = [('tcp', ['--tcp-only'])] if (os.name == 'nt' and not hasattr(socket, 'AF_UNIX')) else [('unix', []), ('tcp', ['--tcp-only'])]
    for transport, extra in transports:
        for fixture in ['persistence', 'overlay', 'wait']:
            run(f'{fixture}-{transport}', [sys.executable, str(ROOT / f'tests/{fixture}_integration.py'),
                '--daemon', daemon, '--cli', cli, *extra])
        if args.gui:
            run(f'gui-{transport}', [sys.executable, str(ROOT / 'tests/gui_smoke.py'),
                '--daemon', daemon, '--cli', cli, '--driver', executable('gui-driver'),
                '--output', str(output / f'gui-{transport}'), *extra])
            run(f'launcher-{transport}', [sys.executable, str(ROOT / 'tests/launcher_smoke.py'),
                '--app', executable('shellstead'), '--cli', cli,
                '--output', str(output / f'launcher-{transport}'), *extra])
    report['result'] = 'failed' if any(check['exit_code'] for check in report['checks']) else 'passed'
    report['gui_executed'] = args.gui
    save()
    return 1 if report['result'] == 'failed' else 0


if __name__ == '__main__':
    sys.exit(main())
