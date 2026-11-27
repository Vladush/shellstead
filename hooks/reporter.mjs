import { execFile } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
export function reporter() {
  const maxPending = 16;
  let inFlight = false;
  const pending = [];
  const waiters = [];
  const env = { ...process.env };
  let config;
  try { config = JSON.parse(readFileSync(new URL('./config.json', import.meta.url), 'utf8')); } catch { return () => Promise.resolve(); }
  const script = fileURLToPath(new URL('./emit.py', import.meta.url));
  const flush = () => {
    if (inFlight) return;
    if (pending.length === 0) {
      const done = waiters.splice(0);
      for (const resolve of done) resolve();
      return;
    }
    inFlight = true;
    const state = pending.shift();
    // No shell, so Windows paths and Unicode/spaces remain single arguments.
    execFile(config.python, [script, '--shellstead-hook', state], { env, timeout: 3000,
      windowsHide: true, maxBuffer: 4096 }, () => {
      inFlight = false;
      flush();
    });
  };
  return (state) => {
    if (!env.SHELLSTEAD_SESSION_ID || !env.SHELLSTEAD_SOCKET) return Promise.resolve();
    if (pending.length < maxPending) pending.push(state);
    else pending[pending.length - 1] = state;
    return new Promise((resolve) => {
      waiters.push(resolve);
      flush();
    });
  };
}
