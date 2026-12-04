// menu-source.mjs — the document face's authoritative menu model.
//
// The document owns the tree and its version chain. Every structure change is
// produced as a delta whose base is the current version and whose next is
// base+1; the same applyOps reducer as the mirror is used locally so the
// publisher never emits a batch that breaks the radio invariant.

import { makeSnapshot, makeDelta, makeAvailability } from './protocol.mjs';
import { applyOps, normalizeItems } from './menu-tree.mjs';

export class MenuSource {
  /**
   * @param {{docId:string, items:any[], version?:number}} opts
   *        version starts at 1: the first published snapshot is v1.
   */
  constructor({ docId, items, version = 1 }) {
    this.docId = docId;
    this.items = normalizeItems(items);
    this.version = version;
    this.availSeq = 0;
  }

  snapshot({ bindingEpoch, note } = {}) {
    return makeSnapshot({
      docId: this.docId,
      bindingEpoch,
      version: this.version,
      items: this.items,
      note,
    });
  }

  /** Apply ops locally and return the delta packet (base = old version). */
  delta(ops, { bindingEpoch, note } = {}) {
    const base = this.version;
    const next = base + 1;
    this.items = applyOps(this.items, ops); // throws on invalid batch
    this.version = next;
    return makeDelta({ docId: this.docId, bindingEpoch, base, next, ops, note });
  }

  availability(changes, { bindingEpoch, note } = {}) {
    this.availSeq += 1;
    // Keep the authoritative tree's enabled flags in sync too.
    for (const ch of changes) {
      const it = this.items.find((i) => i.id === ch.id);
      if (it) it.enabled = !!ch.enabled;
    }
    return makeAvailability({
      docId: this.docId,
      bindingEpoch,
      seq: this.availSeq,
      changes,
      note,
    });
  }

  // ---- convenience scenario mutators (each returns one wire packet) ----

  reorderSiblings(parent, ids, opts = {}) {
    return this.delta([{ op: 'reorder', parent, ids }], opts);
  }

  removeItem(id, opts = {}) {
    return this.delta([{ op: 'remove', id }], opts);
  }

  addItem(item, opts = {}) {
    return this.delta([{ op: 'add', item }], opts);
  }

  updateItem(id, patch, opts = {}) {
    return this.delta([{ op: 'update', id, ...patch }], opts);
  }

  batch(ops, opts = {}) {
    return this.delta(ops, opts);
  }
}
