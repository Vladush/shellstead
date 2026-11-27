// Small event reducer shared by the v1 and v2 adapters; no prompt/tool content retained.
export class AgentState {
  running = new Set(); failed = new Set(); pending = new Map(); completed = false;
  update(type, rawData) {
    const data = rawData ?? {};
    const sid = data.sessionID ?? data.form?.sessionID;
    if (sid == null) return;
    const status = typeof data.status === 'string' ? data.status : data.status?.type;
    if (type === 'session.execution.started' || (type === 'session.status' && ['busy','retry'].includes(status))) {
      if (!this.running.size) { this.failed.clear(); this.completed = false; }
      this.running.add(sid); this.failed.delete(sid);
    } else if (['session.execution.succeeded','session.execution.interrupted','session.execution.failed'].includes(type) ||
               (type === 'session.status' && status === 'idle')) {
      if (!this.running.has(sid) && type === 'session.status') return;
      this.running.delete(sid); this.completed = true;
      if (type.endsWith('.failed')) this.failed.add(sid);
      for (const [id, owner] of this.pending) if (owner === sid) this.pending.delete(id);
    } else if (type === 'session.error') {
      if (!['AbortError','MessageAbortedError','ContextOverflowError'].includes(data.error?.name)) this.failed.add(sid);
    } else if (['permission.asked','question.asked','form.created'].includes(type)) {
      const reqId = data.id ?? data.form?.id;
      if (reqId != null) this.pending.set(reqId, sid);
    } else if (['permission.replied','question.replied','question.rejected','form.replied','form.cancelled'].includes(type)) {
      const reqId = data.requestID ?? data.id ?? data.form?.id;
      if (reqId != null) this.pending.delete(reqId);
    } else if (type === 'session.deleted') {
      this.running.delete(sid); this.failed.delete(sid);
      for (const [id, owner] of this.pending) if (owner === sid) this.pending.delete(id);
    }
  }
  value() {
    if (this.pending.size) return 'blocked';
    if (this.running.size) return 'active';
    if (this.failed.size) return 'blocked';
    return this.completed ? 'completed' : 'idle';
  }
}
