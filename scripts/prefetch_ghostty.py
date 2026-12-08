"""Optional mirror-independent fetch for the exact headless Ghostty dependency pins.

Uses only original repositories. Zig rechecks each expected package hash when building.
The archive is safely extracted before `zig fetch` to avoid an extra directory level
in the compressed package cache produced by some Zig 0.17.1 archive-fetch paths.
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request

PACKAGES = [
    ('https://github.com/jacobsandlund/uucode/archive/ea62149739404a73c202b48a33bf6dd2af4bd9b0.tar.gz',
     'uucode-0.2.0-ZZjBPoGFVgCiflJNFc6Io8xzC67B6PA5bUkk4LT0kCxg'),
    ('https://codeberg.org/ziglang/translate-c/archive/02ff0c523fb92a38939b04d0145c4a9602a74d56.tar.gz',
     'translate_c-2.0.0-Q_BUWltOBwBYABF84EUL208pIFeUIwbBs29FmVBaafN5'),
    ('https://codeberg.org/ziglang/arocc/archive/d0c8c4d9c55daa7ef6e40cf0f630a5b5e900989b.tar.gz',
     'aro-0.0.0-JSD1QtuBNwCASyBtNF3pqTl_W3oAJQGEVyFAtrBSE_Pa'),
    ('https://github.com/madler/zlib/archive/51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf.tar.gz',
     'N-V-__8AAB0eQwD-0MdOEBmz7intriBReIsIDNlukNVoNu6o'),
]
MAX_ARCHIVE_BYTES = 128 * 1024 * 1024

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--zig', default='zig')
    args = parser.parse_args()
    cache_root = Path(os.environ.get('ZIG_GLOBAL_CACHE_DIR') or (Path.home() / '.cache/zig')) / 'p'
    def fetch(package):
        url, expected = package
        with tempfile.TemporaryDirectory(prefix='shellstead-dep-') as temp:
            root = Path(temp)
            archive = root / 'source.tar.gz'
            downloaded = 0
            with urllib.request.urlopen(url, timeout=60) as response, archive.open('wb') as out:
                while chunk := response.read(65536):
                    downloaded += len(chunk)
                    if downloaded > MAX_ARCHIVE_BYTES:
                        raise RuntimeError(f'dependency archive exceeds size limit ({MAX_ARCHIVE_BYTES} bytes): {url}')
                    out.write(chunk)
            extracted = root / 'source'; extracted.mkdir()
            with tarfile.open(archive) as tar:
                tar.extractall(extracted, filter='data')
            children = list(extracted.iterdir())
            source = children[0] if len(children) == 1 and children[0].is_dir() else extracted
            result = subprocess.run([args.zig, 'fetch', str(source)], capture_output=True, text=True, check=True)
            actual = result.stdout.strip().splitlines()[-1]
            if actual != expected:
                cached = cache_root / actual
                if cached.exists() and actual.replace('-', '').replace('_', '').isalnum():
                    shutil.rmtree(cached, ignore_errors=True)
                raise RuntimeError(f'dependency hash mismatch: expected {expected}, got {actual}')
            print(f'verified {expected}', flush=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
        list(executor.map(fetch, PACKAGES))

if __name__ == '__main__':
    main()
