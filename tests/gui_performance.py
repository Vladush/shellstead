"""Manual real-display GUI timing fixture; only synthetic terminal content is saved."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

from persistence_integration import Daemon


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--driver', required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--tcp-only', action='store_true')
    parser.add_argument('--mode', choices=['performance', 'multipane-performance'], default='performance')
    opts = parser.parse_args()
    if os.name == 'nt':
        parser.error('the timing output generator currently requires a POSIX shell')
    opts.output.mkdir(parents=True, exist_ok=True)
    prefix = opts.output.resolve() / 'performance'
    with tempfile.TemporaryDirectory(prefix='ss-gui-perf-') as directory:
        daemon = Daemon(opts, Path(directory))
        try:
            result = subprocess.run([str(Path(opts.driver).resolve()), daemon.endpoint,
                str(Path(directory) / 'shellstead.token'), str(prefix), opts.mode],
                capture_output=True, text=True, timeout=60)
            prefix.with_suffix('.log').write_text(result.stdout + result.stderr)
            assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
            report = json.loads(prefix.with_suffix('.json').read_text())
            report.update(recorded_at=datetime.now(timezone.utc).isoformat(),
                          transport='TCP' if opts.tcp_only else 'AF_UNIX',
                          daemon_sha256=hashlib.sha256(Path(opts.daemon).read_bytes()).hexdigest(),
                          driver_sha256=hashlib.sha256(Path(opts.driver).read_bytes()).hexdigest())
            prefix.with_suffix('.json').write_text(json.dumps(report, indent=2) + '\n')
            daemon.shutdown()
            print(json.dumps(report, indent=2))
        finally:
            daemon.stop()


if __name__ == '__main__':
    main()
