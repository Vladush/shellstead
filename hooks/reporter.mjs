import { execFile } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
export function reporter() {
  let queue = Promise.resolve();
  const env = { ...process.env };
  let config;
  try { config = JSON.parse(readFileSync(new URL('./config.json', import.meta.url), 'utf8')); } catch { return () => Promise.resolve(); }
  const script = fileURLToPath(new URL('./emit.py', import.meta.url));
  return (state) => {
    if (!env.AGTERM_SESSION_ID || !env.AGTERM_SOCKET) return Promise.resolve();
    queue = queue.then(() => new Promise((resolve) => {
      // No shell, so Windows paths and Unicode/spaces remain single arguments.
      execFile(config.python, [script, '--agterm-x-hook', state], { env, timeout: 3000,
        windowsHide: true, maxBuffer: 4096 }, () => resolve());
    })).catch(() => {});
    return queue;
  };
}
