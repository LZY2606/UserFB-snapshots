/**
 * Renderer-side bookkeeping for the acknowledged tab-transfer protocol.
 *
 * The main process owns the ticket and the deadlines; this coordinator only
 * keeps each renderer page's part of the deal: which local tab is frozen as an
 * outgoing document, and which incoming documents are parked in invisible
 * staging tabs. It is deliberately free of DOM and editor dependencies —
 * src/main.js supplies those when it drives the coordinator — so the same
 * production code runs in the headless lifecycle host.
 *
 * Every mutating call is once-only per ticket: a duplicated adopt, ready,
 * commit or cancel message can neither build a second tab nor unfreeze a tab
 * twice.
 */
export function createTransferCoordinator() {
  /** ticket -> { ticket, tab, previousActive, status: 'preparing' } */
  const outgoing = new Map();
  /** ticket -> { ticket, tab, document, status: 'staged'|'published' } */
  const incoming = new Map();
  /** Tickets this page has already finished with, so late repeats cannot restart them. */
  const settled = new Set();

  return {
    outgoing,
    incoming,

    /** Source side: remember the tab whose document is on its way out. */
    beginOutgoing(ticket, tab, previousActive) {
      if (outgoing.has(ticket) || this.busyTab(tab)) return null;
      const record = { ticket, tab, previousActive, status: 'preparing' };
      outgoing.set(ticket, record);
      return record;
    },

    /** A tab with a transfer in flight cannot be edited, saved or moved again. */
    busyTab(tab) {
      for (const record of outgoing.values()) {
        if (record.tab === tab) return true;
      }
      return false;
    },

    /** The commit arrived: pull the source record exactly once. */
    takeOutgoing(ticket) {
      const record = outgoing.get(ticket);
      if (!record) return null;
      outgoing.delete(ticket);
      settled.add(ticket);
      return record;
    },

    /** A cancellation arrived: same once-only pull as a commit. */
    cancelOutgoing(ticket) {
      const record = outgoing.get(ticket);
      if (!record) return null;
      outgoing.delete(ticket);
      settled.add(ticket);
      return record;
    },

    /** Receiver side: park a document in a hidden tab. Repeats never duplicate. */
    stageIncoming(ticket, tab, document) {
      if (settled.has(ticket)) return null;
      const existing = incoming.get(ticket);
      if (existing) return existing;
      const record = { ticket, tab, document, status: 'staged' };
      incoming.set(ticket, record);
      return record;
    },

    /** The main process verified the handoff: the staged tab may go public once. */
    publishIncoming(ticket) {
      const record = incoming.get(ticket);
      if (!record || record.status !== 'staged') return null;
      record.status = 'published';
      incoming.delete(ticket);
      settled.add(ticket);
      return record;
    },

    /** The move was abandoned: hand back the staged tab so it can be dropped. */
    discardIncoming(ticket) {
      const record = incoming.get(ticket);
      if (!record) return null;
      incoming.delete(ticket);
      settled.add(ticket);
      return record;
    },
  };
}
