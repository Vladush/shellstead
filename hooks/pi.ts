import type { ExtensionAPI } from '@earendil-works/pi-coding-agent';
import { reporter } from '__REPORTER_URL__';
export default function (pi: ExtensionAPI) {
  const report = reporter();
  let running = false;
  pi.on('agent_start', async () => { running = true; await report('active'); });
  pi.on('agent_settled', async () => { running = false; await report('completed'); });
  pi.on('ui_prompt_start', async () => { await report('blocked'); });
  pi.on('ui_prompt_end', async () => { await report(running ? 'active' : 'idle'); });
  pi.on('session_shutdown', async () => { running = false; await report('idle'); });
}
