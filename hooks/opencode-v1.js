import { reporter } from '__REPORTER_URL__';
import { AgentState } from '__STATE_URL__';
// Legacy server plugin. Use only when that server is launched inside this terminal.
export const ShellsteadStatus = async () => {
  const report = reporter(), state = new AgentState();
  let last;
  return { event: async ({event} = {}) => {
    if (!event) return;
    state.update(event.type, event.properties);
    const value = state.value();
    if (value !== last) { last = value; void report(value); }
  }};
};
