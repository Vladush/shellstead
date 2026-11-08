import { reporter } from '__REPORTER_URL__';
import { AgentState } from '__STATE_URL__';
// TUI context owns the local SHELLSTEAD_* environment, even with a remote/shared server.
export default {
  id: 'shellstead.status',
  setup(ctx) {
    if (!(process.env.SHELLSTEAD_SESSION_ID || process.env.AGTERM_SESSION_ID)) return;
    const report = reporter();
    let root, state = new AgentState(), last, disposed = false;
    const family = new Set();
    function selection() {
      const route = ctx.ui.router.current();
      const selected = route.type === 'session' ? route.sessionID : null;
      if (root === selected) return;
      root = selected; state = new AgentState(); family.clear(); last = undefined;
      if (root) {
        for (const id of ctx.data.session.family(root)) family.add(id);
        family.add(root);
        // Cached metadata may already show a settled session when opening its view.
        for (const id of family) {
          const info = ctx.data.session.get(id);
          if (info?.outcome === 'succeeded') state.completed = true;
          if (info?.outcome === 'failed') state.failed.add(id);
        }
      }
    }
    function publish() {
      const value = state.value();
      if (value !== last && !disposed) { last = value; void report(value); }
    }
    const stop = ctx.data.listen(({details}) => {
      if (disposed) return;
      selection();
      const data = details.data ?? {};
      if (details.type === 'session.created' && family.has(data.parentID)) family.add(data.sessionID);
      if (family.has(data.sessionID ?? data.form?.sessionID)) state.update(details.type, data);
      publish();
    });
    selection(); publish();
    const timer = setInterval(() => { selection(); publish(); }, 250);
    return () => { disposed = true; clearInterval(timer); stop(); void report('idle'); };
  }
};
