// document.mjs — the document face's authoritative side.
//
// The Workspace owns the open documents, the active document and a
// workspace-level binding epoch that increments on every active-document
// switch. Every incoming click is re-validated against the CURRENT state:
//   1. the click's docId must be the active document;
//   2. its bindingEpoch must match the current activation epoch;
//   3. the stable action id must still exist in that document's registry
//      (an action deleted after the menu was frozen is gone);
//   4. the action's enabled predicate must pass against current state
//      (a row that was enabled when the click was issued may be disabled by
//      the time a held/late click is released).
// Only after all four checks does the handler mutate document state.

import { REJECT, clone, makeClickResult } from './protocol.mjs';
import { MenuSource } from './menu-source.mjs';

export class Document {
  /**
   * @param {object} opts
   * @param {string} opts.id            stable document id, e.g. 'd1'
   * @param {string} opts.title         tab title
   * @param {object} opts.state         mutable editor state (plain JSON)
   * @param {Array<object>} opts.actions action definitions:
   *        { id, label, enabled?: (state)=>boolean, run?: (state, api)=>any }
   * @param {Array<object>} opts.menuItems initial menu tree
   */
  constructor({ id, title, state, actions, menuItems }) {
    this.id = id;
    this.title = title;
    this.state = clone(state);
    this.actions = new Map();
    for (const a of actions) {
      if (!a || typeof a.id !== 'string') throw new Error('action requires stable id');
      this.actions.set(a.id, {
        id: a.id,
        label: a.label || a.id,
        enabled: a.enabled || null,
        run: a.run || (() => ({ ran: a.id })),
      });
    }
    this.menu = new MenuSource({ docId: id, items: menuItems });
    this.log = [];
  }

  // Save count lives in the document state (the save handler mutates it);
  // expose it as a read-only view so UI and checks see the authoritative value.
  get saveCount() {
    return Number(this.state.saveCount) || 0;
  }

  /** Remove an action from the document's authoritative registry. */
  removeAction(actionId) {
    return this.actions.delete(actionId);
  }

  /** Validate + execute a click that already passed workspace scoping. */
  dispatch(click) {
    const action = this.actions.get(click.actionId);
    if (!action) {
      return {
        ok: false,
        code: REJECT.ACTION_NOT_FOUND,
        message: `文档 ${this.id} 当前没有动作 ${click.actionId}（可能在菜单打开期间被删除）`,
        actionId: click.actionId,
        docId: this.id,
      };
    }
    if (typeof action.enabled === 'function' && !action.enabled(this.state)) {
      return {
        ok: false,
        code: REJECT.ACTION_DISABLED,
        message: `动作 ${click.actionId}（${action.label}）在文档 ${this.id} 的当前状态下不可用，过期点击被再次拒绝`,
        actionId: click.actionId,
        docId: this.id,
      };
    }
    const outcome = action.run(this.state, { doc: this });
    this.log.push({
      at: Date.now(),
      actionId: click.actionId,
      label: action.label,
      clickId: click.id,
      menuSessionId: click.menuSessionId,
      frozenVersion: click.frozenVersion,
      outcome: outcome ?? null,
    });
    return {
      ok: true,
      code: 'OK',
      message: `文档 ${this.id} 执行动作 ${click.actionId}（${action.label}）`,
      actionId: click.actionId,
      docId: this.id,
      outcome: outcome ?? null,
    };
  }
}

export class Workspace {
  constructor() {
    this.docs = new Map();
    this.activeId = null;
    // Starts at 1 for the initially active document; each switch increments.
    this.bindingEpoch = 0;
    this.dispatchLog = [];
    this.verdicts = [];
  }

  add(doc) {
    this.docs.set(doc.id, doc);
    if (this.activeId === null) {
      this.activeId = doc.id;
      this.bindingEpoch = 1;
    }
    return doc;
  }

  get active() {
    return this.activeId ? this.docs.get(this.activeId) : null;
  }

  getDoc(id) {
    return this.docs.get(id) || null;
  }

  /** Switch the active document; returns {changed, bindingEpoch}. */
  switchDoc(id) {
    if (!this.docs.has(id)) throw new Error(`unknown document ${id}`);
    if (id === this.activeId) return { changed: false, bindingEpoch: this.bindingEpoch, activeId: id };
    this.activeId = id;
    this.bindingEpoch += 1;
    return { changed: true, bindingEpoch: this.bindingEpoch, activeId: id };
  }

  /** Outgoing snapshot for a doc, stamped with the CURRENT binding epoch. */
  snapshotFor(docId) {
    const doc = this.docs.get(docId);
    if (!doc) throw new Error(`unknown document ${docId}`);
    return doc.menu.snapshot({ bindingEpoch: this.bindingEpoch });
  }

  /**
   * Authoritative click entry point (this is what the document face invokes
   * when a click envelope arrives through the Go relay).
   */
  dispatch(click) {
    this.dispatchLog.push({ at: Date.now(), click: clone(click) });
    const active = this.active;
    if (!active) {
      const verdict = { at: Date.now(), ok: false, code: REJECT.NO_ACTIVE_DOCUMENT, message: '没有活动文档', clickId: click?.id, docId: click?.docId, actionId: click?.actionId };
      this.verdicts.push(verdict);
      return verdict;
    }
    if (click.docId !== this.activeId) {
      const verdict = {
        at: Date.now(),
        ok: false,
        code: REJECT.STALE_DOCUMENT,
        message: `迟到点击来自文档 ${click.docId}，当前活动文档是 ${this.activeId}；旧菜单点击不得作用到新文档`,
        clickId: click.id,
        docId: click.docId,
        activeDocId: this.activeId,
        actionId: click.actionId,
      };
      this.verdicts.push(verdict);
      this.dispatchLog.push({ at: Date.now(), verdict });
      return verdict;
    }
    if ((click.bindingEpoch ?? 0) !== this.bindingEpoch) {
      const verdict = {
        at: Date.now(),
        ok: false,
        code: REJECT.STALE_BINDING_EPOCH,
        message: `点击绑定 epoch=${click.bindingEpoch ?? 0}，当前活动绑定 epoch=${this.bindingEpoch}（文档切换过）`,
        clickId: click.id,
        docId: click.docId,
        actionId: click.actionId,
      };
      this.verdicts.push(verdict);
      this.dispatchLog.push({ at: Date.now(), verdict });
      return verdict;
    }
    const verdict = active.dispatch(click);
    this.verdicts.push({ at: Date.now(), ...verdict, clickId: click.id });
    this.dispatchLog.push({ at: Date.now(), verdict });
    return verdict;
  }

  /** Build the result envelope that the document face may broadcast back. */
  resultEnvelope(click, verdict) {
    return makeClickResult({
      clickId: click?.id,
      ok: verdict.ok,
      code: verdict.code,
      message: verdict.message,
      actionId: verdict.actionId ?? click?.actionId,
      docId: verdict.docId ?? click?.docId,
      extra: { activeDocId: this.activeId, bindingEpoch: this.bindingEpoch },
    });
  }
}
