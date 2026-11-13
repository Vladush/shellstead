#!/usr/bin/env python3
"""Check tracked and new source files, with the root README as the sole exemption."""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PATTERNS = [('ag' + 'term').encode(), ('um' + 'putun').encode(), ('ag' + 'x-').encode()]


def main():
    result = subprocess.run(['git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard'],
                            cwd=ROOT, capture_output=True, check=True)
    failures = []
    for name in set(result.stdout.split(b'\0')) - {b'', b'README.md'}:
        path = ROOT / name.decode('utf8')
        if not path.is_file() or path.is_symlink(): continue
        for number, line in enumerate(path.read_bytes().lower().splitlines(), 1):
            if any(pattern in line for pattern in PATTERNS): failures.append(f'{path.relative_to(ROOT)}:{number}')
    if failures:
        print('Forbidden references:\n' + '\n'.join(sorted(failures)), file=sys.stderr)
        return 1
    print('PASS: branding checked, including new files; root README exempt')
    return 0

if __name__ == '__main__': sys.exit(main())
