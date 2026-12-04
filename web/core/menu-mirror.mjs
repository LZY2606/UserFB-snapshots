// menu-mirror.mjs — the "native menu" face's state machine.
//
// Responsibilities:
//  * keep the last COMMITTED structure tree and its monotonic version;
//  * apply a delta only when packet.base === committed.version (plus matching
//    doc/binding epoch). Any gap (lost packet) or stale/duplicate/out-of-order
//    packet is refused wholesale and a full snapshot is requested — ops are
//    never hard-applied onto the current tree;
//  * apply structure atomically through applyOps (radio invariant enforced);
//  * while a menu is open, render a frozen copy taken at open time. Structure
//    packets still advance the committed tree but never mutate the open copy;
//    availability patches DO apply to the frozen copy by stable id so
//    enabled state stays live;
//  * clicks are built from the rendered row's stable id, never from an index.

import {
  PACKET,
  REJECT,
  clone,
  makeSnapshotRequest,
  makeClick,
  uid,
} from './protocol.mjs';
import { applyOps, menuRows, normalizeItems } from './menu-tree.mjs';

export class MenuMirror {
  /**
   * @param {(eventName: string, payload: any) => void} [onEvent]
   *        Observes 'decision' | 'open' | 'close' | 'click' | 'availability'.
   */
  constructor({ onEvent } = {}) {
    this.onEvent = onEvent || (() => {});
    this.docId = null;
    this.bindingEpoch = 0;
    this.version = 0;
    this.items = []; // committed structure
    this.openSession = null; // {sessionId, menuId, docId, bindingEpoch, frozenVersion, items}
    this.snapshotRequests = [];
    this.decisions = [];
  }

  emit(name, payload) {
    this.onEvent(name, payload);
  }

  recordDecision(entry) {
    const e = { at: Date.now(), ...entry };
    this.decisions.push(e);
    if (this.decisions.length > 200) this.decisions.slice(-200);
    this.emit('decision', e);
    return e;
  }

  /**
   * Feed one envelope arriving from the bridge (already unwrapped).
   * @returns {{applied:boolean, reason?:string, requestSnapshot?:object}}
   */
  receive(packet) {
    if (!packet || typeof packet !== 'object') {
      return this.reject(null, REJECT.UNKNOWN_KIND, 'empty packet');
    }
    switch (packet.kind) {
      case PACKET.SNAPSHOT:
        return this.applySnapshot(packet);
      case PACKET.DELTA:
        return this.applyDelta(packet);
      case PACKET.AVAILABILITY:
        return this.applyAvailability(packet);
      case PACKET.SNAPSHOT_REQUEST:
      case PACKET.CLICK:
      case PACKET.CLICK_RESULT:
        // These travel the other lane or are addressed to the document face.
        return { applied: false, ignored: true, kind: packet.kind };
      default:
        return this.reject(packet, REJECT.UNKNOWN_KIND, `unknown packet kind ${packet.kind}`);
    }
  }

  applySnapshot(p) {
    let items;
    try {
      items = normalizeItems(p.items);
    } catch (err) {
      return this.reject(p, REJECT.BAD_PACKET || 'BAD_PACKET', `snapshot invalid: ${err.message}`);
    }
    const docChanged = this.docId !== null && p.docId !== this.docId;
    this.docId = p.docId;
    this.bindingEpoch = p.bindingEpoch ?? 0;
    this.version = p.version;
    this.items = items;

    // A snapshot for another document means the active document switched:
    // any open frozen menu belonged to the old binding and must be retired.
    if (this.openSession && this.openSession.docId !== p.docId) {
      this.closeMenu('DOC_CHANGED', {
        fromDoc: this.openSession.docId,
        toDoc: p.docId,
      });
    }
    this.recordDecision({
      code: 'SNAPSHOT_APPLIED',
      message: `完整快照已应用：doc=${p.docId} v${p.version}（${items.length} 项）${docChanged ? '，文档切换' : ''}`,
      packetId: p.id,
      version: p.version,
      docId: p.docId,
    });
    return { applied: true, kind: PACKET.SNAPSHOT, version: p.version, docChanged };
  }

  applyDelta(p) {
    if (p.docId !== this.docId) {
      return this.reject(
        p,
        REJECT.DOC_MISMATCH,
        `结构包属于文档 ${p.docId}，当前菜单绑定文档 ${this.docId}；拒绝硬套并请求快照`,
        { haveVersion: this.version },
      );
    }
    if ((p.bindingEpoch ?? 0) !== this.bindingEpoch) {
      return this.reject(
        p,
        REJECT.EPOCH_MISMATCH,
        `结构包绑定 epoch=${p.bindingEpoch ?? 0}，当前 epoch=${this.bindingEpoch}（活动文档已切换）；请求快照`,
        { haveVersion: this.version },
      );
    }
    if (p.base !== this.version) {
      return this.reject(
        p,
        REJECT.BASE_MISMATCH,
        `基准版本不符：包 base=${p.base} / next=${p.next}，当前树 version=${this.version}。` +
          (p.base > this.version ? ' 中间有漏包。' : ' 这是旧包/重复包或乱序迟到。') +
          ' 不应用 ops，请求完整快照。',
        { haveVersion: this.version },
      );
    }

    let nextItems;
    try {
      // Atomic: applyOps validates the radio invariant on the whole draft and
      // throws before this.items is touched.
      nextItems = applyOps(this.items, p.ops || []);
    } catch (err) {
      return this.reject(
        p,
        err.code || 'REDUCER_ERROR',
        `增量包未通过原子校验，整包拒绝：${err.message}；请求完整快照`,
        { haveVersion: this.version, violations: err.violations || null },
      );
    }

    const from = this.version;
    this.items = nextItems;
    this.version = p.next;
    this.recordDecision({
      code: 'DELTA_APPLIED',
      message: `增量已原子应用：v${from} -> v${p.next}（${(p.ops || []).length} 个 op）${p.note ? `；${p.note}` : ''}`,
      packetId: p.id,
      base: p.base,
      next: p.next,
    });
    return { applied: true, kind: PACKET.DELTA, base: p.base, version: p.next };
  }

  applyAvailability(p) {
    let changed = 0;
    const changes = [];
    for (const ch of p.changes || []) {
      const committed = this.items.find((i) => i.id === ch.id);
      if (committed) {
        committed.enabled = !!ch.enabled;
        changed++;
      }
      // Live enablement also reaches the frozen open menu by stable id.
      if (this.openSession) {
        const frozen = this.openSession.items.find((i) => i.id === ch.id);
        if (frozen) {
          frozen.enabled = !!ch.enabled;
          changes.push({ id: ch.id, enabled: !!ch.enabled });
        }
      }
    }
    this.recordDecision({
      code: 'AVAILABILITY_UPDATED',
      message: `可用状态实时更新 ${changed} 项${this.openSession ? '（开放中的冻结菜单同步刷新）' : ''}`,
      packetId: p.id,
      changed,
    });
    this.emit('availability', { packet: p, changed, frozenChanges: changes });
    return { applied: true, kind: PACKET.AVAILABILITY, changed };
  }

  reject(packet, reason, message, extra = {}) {
    const req = makeSnapshotRequest({
      docId: this.docId ?? packet?.docId ?? null,
      bindingEpoch: this.bindingEpoch,
      haveVersion: this.version,
      reason,
      detail: {
        packetId: packet?.id ?? null,
        packetKind: packet?.kind ?? null,
        packetBase: packet?.base ?? null,
        packetNext: packet?.next ?? null,
        ...extra,
      },
    });
    this.snapshotRequests.push(req);
    this.recordDecision({
      code: reason,
      message,
      packetId: packet?.id ?? null,
      base: packet?.base ?? null,
      next: packet?.next ?? null,
      requestId: req.id,
    });
    this.emit('snapshot-request', req);
    return { applied: false, reason, message, requestSnapshot: req };
  }

  // ---- open / close freeze -------------------------------------------------

  /** Open a dropdown rooted at `menuId` (a top-level submenu item id). */
  openMenu(menuId = 'menu.file') {
    if (this.openSession) this.closeMenu('REOPEN');
    const session = {
      sessionId: uid('mnu'),
      menuId,
      docId: this.docId,
      bindingEpoch: this.bindingEpoch,
      frozenVersion: this.version,
      items: clone(this.items), // frozen structure copy
      openedAt: Date.now(),
    };
    this.openSession = session;
    this.emit('open', {
      sessionId: session.sessionId,
      menuId,
      docId: session.docId,
      frozenVersion: session.frozenVersion,
      rowCount: menuRows(session.items, menuId).length,
    });
    return session;
  }

  closeMenu(reason = 'USER_CLOSED', meta = {}) {
    if (!this.openSession) return null;
    const session = this.openSession;
    this.openSession = null;
    this.emit('close', { sessionId: session.sessionId, reason, frozenVersion: session.frozenVersion, ...meta });
    return session;
  }

  isOpen() {
    return this.openSession != null;
  }

  /** Rows of the currently open dropdown — sourced from the frozen copy. */
  openRows(menuId) {
    const s = this.openSession;
    if (!s) return null;
    return menuRows(s.items, menuId || s.menuId);
  }

  /** Top-level menu bar entries from the committed tree. */
  barMenus() {
    return this.items
      .filter((i) => i.parent === null && i.kind === 'submenu')
      .sort((a, b) => (a.order - b.order) || (a.id < b.id ? -1 : 1));
  }

  /**
   * Build the click envelope for a rendered row. The row's stable id is the
   * authoritative binding; row.index is attached for diagnostics only.
   */
  clickRow(row) {
    const s = this.openSession;
    if (!s) throw new Error('cannot click: no menu session is open');
    const item = s.items.find((i) => i.id === row.id);
    if (!item) throw new Error(`frozen row action id missing: ${row.id}`);
    const click = makeClick({
      docId: s.docId,
      bindingEpoch: s.bindingEpoch,
      menuSessionId: s.sessionId,
      frozenVersion: s.frozenVersion,
      actionId: item.id,
      rowIndex: row.index,
      label: item.label,
    });
    this.emit('click', click);
    return click;
  }
}
