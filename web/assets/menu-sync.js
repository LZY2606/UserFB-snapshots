// menu-sync.js —— 原生菜单侧的同步状态机（浏览器 menu.html 与 test/checks.mjs、
// test/e2e.mjs 共用同一份真实实现，无 DOM 依赖，可直接在 Node 中导入）。
//
// 规则对应任务要求：
//  1. 结构包必须带 baseVersion；base 与当前已应用版本不一致（漏包/乱序/迟到旧包）
//     时绝不硬套到当前树，而是发出 snapshot-request 请求完整快照。
//  2. 动作绑定只认稳定 action ID（Map 查找 / data-action-id），绝不按数组下标。
//  3. 菜单打开时冻结结构（渲染冻结副本）直到关闭；availability 覆盖层实时生效。
//  4. 单选组在每次原子提交后恰好一个勾选；整批 ops 在草稿上校验通过后一次性提交，
//     渲染层永远观察不到“两个勾选”的中间态。
//  5. 点击携带打开时绑定的 docId/openId/renderVersion，交由文档侧当前状态复验。

export const MENU_SYNC_VERSION = 1;

export const EVENT = Object.freeze({
  SNAPSHOT_APPLIED: 'snapshot-applied',
  SNAPSHOT_INVALID: 'snapshot-invalid',
  SNAPSHOT_INVARIANT_VIOLATION: 'snapshot-invariant-violation',
  DELTA_APPLIED: 'delta-applied',
  DELTA_STALE: 'delta-stale',
  GAP_DETECTED: 'gap-detected',
  DELTA_INVARIANT_VIOLATION: 'delta-invariant-violation',
  SNAPSHOT_REQUEST: 'snapshot-request',
  AVAILABILITY_APPLIED: 'availability-applied',
  OPEN: 'open',
  CLOSE: 'close',
});

let frameSeq = 0;
export function makeFrameId(prefix = 'f') {
  frameSeq += 1;
  return `${prefix}_${Date.now().toString(36)}_${frameSeq}_${Math.random().toString(36).slice(2, 8)}`;
}

/**
 * 校验整棵菜单树的结构不变量。
 * @param {Map<string, any>|Array<any>} items
 * @returns {string[]} 错误列表（空数组表示通过）
 */
export function validateTree(items) {
  const list = items instanceof Map ? [...items.values()] : [...items];
  const byId = new Map(list.map((it) => [it.id, it]));
  const errors = [];

  for (const it of list) {
    if (!it.id) errors.push('存在没有稳定 id 的菜单项');
    if (it.parent) {
      if (!byId.has(it.parent)) {
        errors.push(`菜单项 ${it.id} 的父项 ${it.parent} 不存在`);
      }
    }
  }

  const groups = new Map();
  for (const it of list) {
    if (!it.checkGroup) continue;
    if (!groups.has(it.checkGroup)) groups.set(it.checkGroup, []);
    groups.get(it.checkGroup).push(it);
  }
  for (const [group, members] of groups) {
    const radio = members.some((m) => m.radio === true);
    if (!radio) continue;
    const checked = members.filter((m) => m.checked === true);
    if (checked.length !== 1) {
      errors.push(`单选组 ${group} 有 ${checked.length} 个选项被勾选（必须恰好 1 个）`);
    }
  }
  return errors;
}

/** 同级项按 (order, id) 排序后的 ID 列表 —— 测试与渲染共用。 */
export function siblingIds(items, parentId = '') {
  const list = (items instanceof Map ? [...items.values()] : [...items])
    .filter((it) => (it.parent || '') === parentId)
    .sort((a, b) => (a.order ?? 0) - (b.order ?? 0) || String(a.id).localeCompare(String(b.id)));
  return list.map((it) => it.id);
}

/** DFS 先序展开：根按序，每个父项的孩子按序（含分隔线）。 */
export function orderedRows(items, overlay = (it) => it) {
  const map = items instanceof Map ? items : new Map(items.map((it) => [it.id, it]));
  const children = new Map();
  const roots = [];
  for (const it of map.values()) {
    if (!it.parent) roots.push(it);
    else {
      if (!children.has(it.parent)) children.set(it.parent, []);
      children.get(it.parent).push(it);
    }
  }
  const sortStable = (xs) => xs.sort((a, b) => (a.order ?? 0) - (b.order ?? 0) || String(a.id).localeCompare(String(b.id)));
  sortStable(roots);
  for (const xs of children.values()) sortStable(xs);
  const out = [];
  const walk = (it) => {
    out.push(overlay(it));
    for (const ch of children.get(it.id) ?? []) walk(ch);
  };
  for (const r of roots) walk(r);
  return out;
}

/**
 * 创建菜单同步状态机。
 * @param {object} opts
 * @param {(frame: object) => void} [opts.send] 发送出站帧（如 snapshot-request），通常接 api.postFrame
 * @param {(event: object) => void} [opts.onEvent] 本地事件回调（HUD/日志/上报 menu-report）
 * @param {() => number} [opts.now]
 */
export function createMenuSync(opts = {}) {
  const send = opts.send ?? (() => {});
  const onEvent = opts.onEvent ?? (() => {});
  const now = opts.now ?? (() => Date.now());

  /** @type {Map<string, any>} 已对账的最新结构树 */
  let tree = new Map();
  /** @type {Map<string, boolean>} 实时可用状态覆盖层（按稳定 ID） */
  let availabilityOverrides = new Map();

  let docId = null;
  let appliedVersion = 0;

  // 打开会话与冻结副本
  let frozen = false;
  /** @type {Map<string, any>|null} */
  let frozenTree = null;
  let frozenVersion = 0;
  let openId = null;
  let openDocId = null;

  let awaitingSnapshot = false;
  const stats = { snapshots: 0, deltasApplied: 0, gaps: 0, stale: 0, availability: 0 };
  const events = [];

  function emit(kind, detail = {}) {
    const ev = { kind, at: now(), ...detail };
    events.push(ev);
    onEvent(ev);
    return ev;
  }

  function requestSnapshot(requestDocId, haveVersion, reason) {
    // 合并重复请求：快照到达前只发一次，但缺口事件照常记录。
    if (!awaitingSnapshot) {
      awaitingSnapshot = true;
      const req = {
        id: makeFrameId('sreq'),
        type: 'snapshot-request',
        from: 'menu',
        to: 'document',
        ts: now(),
        docId: requestDocId,
        haveVersion,
        reason,
      };
      send(req);
      emit(EVENT.SNAPSHOT_REQUEST, { docId: requestDocId, haveVersion, reason, frameId: req.id });
    }
  }

  function applyAvailability(patch) {
    if (!patch || !Array.isArray(patch.updates)) return { applied: 0 };
    if (docId && patch.docId && patch.docId !== docId) return { applied: 0 };
    let n = 0;
    for (const u of patch.updates) {
      if (!u || !u.id) continue;
      availabilityOverrides.set(u.id, u.enabled === true);
      n += 1;
    }
    stats.availability += n;
    emit(EVENT.AVAILABILITY_APPLIED, { docId: patch.docId, count: n });
    return { applied: n };
  }

  function applySnapshot(snap) {
    if (!snap || !snap.docId || !Array.isArray(snap.items)) {
      emit(EVENT.SNAPSHOT_INVALID, { reason: 'missing docId or items' });
      return { applied: false, reason: 'invalid' };
    }
    const next = new Map(snap.items.map((it) => [it.id, { ...it }]));
    const errors = validateTree(next);
    if (errors.length) {
      emit(EVENT.SNAPSHOT_INVARIANT_VIOLATION, { docId: snap.docId, version: snap.version, errors });
      return { applied: false, reason: 'invariant', errors };
    }
    const switched = docId !== null && docId !== snap.docId;
    docId = snap.docId;
    tree = next;
    appliedVersion = snap.version;
    // 完整快照自带当前 enabled，旧的实时覆盖层全部作废。
    availabilityOverrides = new Map();
    awaitingSnapshot = false;
    stats.snapshots += 1;
    emit(EVENT.SNAPSHOT_APPLIED, {
      docId: snap.docId, version: snap.version, count: next.size, switched,
    });
    return { applied: true, version: snap.version, switched };
  }

  function applyDelta(delta) {
    if (!delta || typeof delta.version !== 'number') {
      return { applied: false, reason: 'bad-packet' };
    }
    if (delta.docId !== docId) {
      stats.gaps += 1;
      emit(EVENT.GAP_DETECTED, {
        docId: delta.docId, haveVersion: appliedVersion,
        baseVersion: delta.baseVersion, version: delta.version, reason: 'doc-mismatch',
      });
      requestSnapshot(delta.docId ?? docId, appliedVersion, '文档流不匹配');
      return { applied: false, reason: 'doc-mismatch' };
    }
    if (delta.baseVersion !== appliedVersion) {
      // 漏包 / 乱序 / 迟到的旧增量：基准对不上，绝不能硬套。
      stats.gaps += 1;
      emit(EVENT.GAP_DETECTED, {
        docId: delta.docId, haveVersion: appliedVersion,
        baseVersion: delta.baseVersion, version: delta.version,
        reason: `base v${delta.baseVersion} != current v${appliedVersion}`,
      });
      requestSnapshot(delta.docId, appliedVersion,
        `基准版本不匹配：包声明 base=${delta.baseVersion}，当前已应用 v${appliedVersion}`);
      return { applied: false, reason: 'gap' };
    }
    if (delta.version <= appliedVersion) {
      stats.stale += 1;
      emit(EVENT.DELTA_STALE, { docId: delta.docId, version: delta.version, haveVersion: appliedVersion });
      return { applied: false, reason: 'stale' };
    }

    // 在草稿上原子应用整批 ops，并先校验不变量；任何失败都不触碰已提交树。
    const draft = new Map(tree);
    for (const op of delta.ops ?? []) {
      if (op.op === 'upsert') {
        if (!op.item || !op.item.id) return { applied: false, reason: 'bad-op' };
        draft.set(op.item.id, { ...op.item });
      } else if (op.op === 'remove') {
        draft.delete(op.id);
      } else {
        return { applied: false, reason: 'unknown-op' };
      }
    }
    const errors = validateTree(draft);
    if (errors.length) {
      emit(EVENT.DELTA_INVARIANT_VIOLATION, { docId: delta.docId, version: delta.version, errors });
      requestSnapshot(delta.docId, appliedVersion, '增量应用后破坏单选不变量');
      return { applied: false, reason: 'invariant', errors };
    }

    // 单一提交点：渲染线程下次读取即看到完整新树，不存在中间态。
    tree = draft;
    appliedVersion = delta.version;
    awaitingSnapshot = false; // 链已重新连续
    stats.deltasApplied += 1;
    emit(EVENT.DELTA_APPLIED, {
      docId: delta.docId, version: delta.version, baseVersion: delta.baseVersion,
      ops: (delta.ops ?? []).length,
    });
    return { applied: true, version: delta.version };
  }

  /** 菜单打开：冻结当前结构（深拷贝），记录会话与文档上下文。 */
  function open(nextOpenId = makeFrameId('open'), nextDocId = docId) {
    frozen = true;
    openId = nextOpenId;
    openDocId = nextDocId;
    frozenVersion = appliedVersion;
    frozenTree = new Map([...tree.entries()].map(([id, it]) => [id, { ...it }]));
    emit(EVENT.OPEN, { openId, docId: openDocId, version: frozenVersion, count: frozenTree.size });
    return renderRows();
  }

  /** 菜单关闭：解冻，渲染回到最新对账树。返回旧 openId。 */
  function close() {
    const old = openId;
    frozen = false;
    frozenTree = null;
    frozenVersion = 0;
    openId = null;
    openDocId = null;
    emit(EVENT.CLOSE, { openId: old });
    return old;
  }

  function overlay(it) {
    return availabilityOverrides.has(it.id)
      ? { ...it, enabled: availabilityOverrides.get(it.id) }
      : { ...it };
  }

  function renderedMap() {
    return frozen && frozenTree ? frozenTree : tree;
  }

  /** 当前用户看到的行（打开期间是冻结副本 + 实时可用覆盖）。 */
  function renderRows() {
    return orderedRows(renderedMap(), overlay);
  }

  /** 已对账的最新树行（HUD / 关闭后渲染用）。 */
  function latestRows() {
    return orderedRows(tree, overlay);
  }

  /**
   * 真实点击绑定入口：DOM 事件委托从行上的 data-action-id 取 ID 后调用本方法。
   * 只在“当前渲染树”（打开时即冻结树）里按 ID 解析，绝不使用下标。
   * @returns {object|null} 可直接 POST 的 click 帧；ID 不在渲染树时返回 null
   */
  function clickAction(actionId) {
    if (!frozen || !openId) return null;
    const rm = renderedMap();
    if (!rm.has(actionId)) return null;
    return {
      id: makeFrameId('clk'),
      type: 'click',
      from: 'menu',
      to: 'document',
      ts: now(),
      docId: openDocId,
      openId,
      actionId,
      renderVersion: frozenVersion,
    };
  }

  function radioStatus(source = 'rendered') {
    const m = source === 'latest' ? tree : renderedMap();
    const groups = new Map();
    for (const it of m.values()) {
      if (!it.checkGroup) continue;
      if (!groups.has(it.checkGroup)) groups.set(it.checkGroup, []);
      groups.get(it.checkGroup).push(it);
    }
    const out = [];
    for (const [group, members] of groups) {
      if (!members.some((m) => m.radio === true)) continue;
      const checked = members.filter((m) => m.checked === true).map((m) => m.id).sort();
      out.push({ group, checked, count: checked.length, ok: checked.length === 1 });
    }
    return out.sort((a, b) => a.group.localeCompare(b.group));
  }

  function reset() {
    tree = new Map();
    availabilityOverrides = new Map();
    docId = null;
    appliedVersion = 0;
    frozen = false;
    frozenTree = null;
    frozenVersion = 0;
    openId = null;
    openDocId = null;
    awaitingSnapshot = false;
    stats.snapshots = 0; stats.deltasApplied = 0; stats.gaps = 0;
    stats.stale = 0; stats.availability = 0;
    events.length = 0;
  }

  function getState() {
    return {
      docId,
      appliedVersion,
      frozen,
      openId,
      openDocId,
      frozenVersion,
      awaitingSnapshot,
      stats: { ...stats },
      radio: radioStatus(),
      renderedIds: renderRows().map((r) => r.id),
      latestIds: latestRows().map((r) => r.id),
    };
  }

  return {
    // 输入
    applySnapshot,
    applyDelta,
    applyAvailability,
    // 会话 / 渲染 / 绑定
    open,
    close,
    renderRows,
    latestRows,
    clickAction,
    radioStatus,
    reset,
    // 观察
    getState,
    events,
    get stats() { return { ...stats }; },
    get docId() { return docId; },
    get appliedVersion() { return appliedVersion; },
    get isFrozen() { return frozen; },
    get currentOpenId() { return openId; },
    get isAwaitingSnapshot() { return awaitingSnapshot; },
    // 导出纯函数便于测试/剧本对照
    validateTree,
    siblingIds: (parent) => siblingIds(renderedMap(), parent),
    latestSiblingIds: (parent) => siblingIds(tree, parent),
  };
}
