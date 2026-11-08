"""Advisory status only: never consume agent input, print output, or fail its hook."""
import json
import os
from pathlib import Path
import subprocess
import sys


def env(suffix):
    return os.environ.get('SHELLSTEAD_' + suffix) or os.environ.get('AGTERM_' + suffix)


def main():
    states = {'idle', 'active', 'blocked', 'completed'}
    state = next((arg for arg in sys.argv[1:] if arg in states), None)
    session = env('SESSION_ID')
    if not state or not session or not env('SOCKET'):
        return
    try:
        config = json.loads(Path(__file__).with_name('config.json').read_text(encoding='utf8'))
        argv = [config['cli'], 'session', 'status', state, '--target', session]
        # Socket/token resolution remains in the CLI; never copy tokens into hook files.
        if env('PANE_ID'):
            argv += ['--pane-id', env('PANE_ID')]
        subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=2, check=False, creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError):
        pass


if __name__ == '__main__':
    main()
