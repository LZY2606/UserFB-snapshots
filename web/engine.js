// web/engine.js
// 教学用 DOM 事件传播模型 + 可暂停分发器。
//
// 这是一个明确简化的教学分发器（不接触浏览器内建事件循环，也不调用真实
// Element#dispatchEvent），但严格落实任务要求的语义：
//
// 1. createRun() 在分发开始时冻结：
//    - 传播路径（路径节点的普通快照，之后移动/删除节点都不影响本次 run）；
//    - 每个路径节点上“本次监听器集合”的快照（之后新增的监听器只在下一次
//      createRun() 时参与）。
// 2. 路径沿 parentId 上行；遇到 shadow-root 时经 hostId 跨越 shadow 边界。
//    composed=false 时路径在 shadow root 处截断（shadow root 自身仍在路径中，
//    因为它是该影子树的根），不进入宿主所在的外部作用域。
// 3. projectView() 按“当前正在执行的监听器所在作用域”投影观察者可见路径：
//    - 观察者在影子内部：看到内部目标与完整内部路径；
//    - 观察者在外部：事件 target 重定向为该边界的宿主；
//    - 封闭（closed）根的内部节点不出现在投影数据中（只有隐藏计数与通用边界
//      描述），开放（open）根保留可展开的内部引用。
// 4. advance() 每次只推进一个计划监听器：
//    - stopPropagation：当前 station（同一节点、同一阶段的连续监听器块）剩余
//      监听器继续执行，之后的 station 全部记为 skip；
//    - stopImmediatePropagation：当前 station 剩余条目也记为 skip，立即停止。
// 5. run 与 step 全部是可 JSON 序列化的普通数据；回放（replay）只读取已记录
//    的 steps 做渲染，永远不调用 advance()/动作执行器，因此不会重复副作用。

export const PHASE = Object.freeze({
  CAPTURE: 'capture',
  TARGET: 'target',
  BUBBLE: 'bubble',
});

export const PHASE_LABEL = Object.freeze({
  capture: '捕获阶段',
  target: '目标阶段',
  bubble: '冒泡阶段',
});

// 与 DOM 规范的事件阶段数值对齐（仅用于事件对象展示）。
export const PHASE_CODE = Object.freeze({
  capture: 1, // CAPTURING_PHASE
  target: 2, // AT_TARGET
  bubble: 3, // BUBBLING_PHASE
});

export const SHADOW_MODE = Object.freeze({ OPEN: 'open', CLOSED: 'closed' });
export const SHADOW_MODE_LABEL = Object.freeze({
  open: '开放 Shadow Root（open）',
  closed: '封闭 Shadow Root（closed）',
});

export const ACTION_TYPE = Object.freeze({
  LOG: 'log', // 记录一条自定义副作用日志
  COUNTER: 'counter', // 命名计数器 +1（副作用）
  STOP: 'stop', // 调用 stopPropagation / stopImmediatePropagation
  PREVENT_DEFAULT: 'preventDefault', // 仅记录（教学完整性）
  THROW: 'throw', // 模拟监听器抛错：被分发器捕获并记录，不中断后续监听器
});

let idSeq = 0;
export function uid(prefix = 'id') {
  idSeq += 1;
  return `${prefix}_${idSeq.toString(36)}${Date.now().toString(36).slice(-4)}${idSeq}`;
}

/* ------------------------------------------------------------------ */
/* 节点树模型                                                          */
/* ------------------------------------------------------------------ */

export function createModel() {
  return {
    nodes: new Map(), // id -> node
    listeners: new Map(), // nodeId -> listener[]
    order: new Map(), // containerId(parentId) -> childId[]
  };
}

export function ensureDocument(model) {
  let doc = model.nodes.get('doc');
  if (!doc) {
    doc = {
      id: 'doc',
      kind: 'document', // document | element | shadow-root
      tag: '#document',
      label: 'document',
      parentId: null,
      hostId: null, // shadow-root -> 宿主元素
      shadowRootId: null, // element -> 其 shadow root
      mode: null, // shadow-root: 'open' | 'closed'
    };
    model.nodes.set(doc.id, doc);
    model.listeners.set(doc.id, []);
    model.order.set('doc', []);
  }
  return doc;
}

export function addElement(model, spec = {}) {
  ensureDocument(model);
  const parentId = spec.parentId ?? 'doc';
  if (!model.nodes.has(parentId)) throw new Error(`父容器不存在: ${parentId}`);
  const tag = spec.tag || 'div';
  const node = {
    id: spec.id || uid('el'),
    kind: 'element',
    tag,
    label: spec.label || `${tag}`,
    parentId,
    hostId: null,
    shadowRootId: null,
    mode: null,
  };
  model.nodes.set(node.id, node);
  if (!model.listeners.has(node.id)) model.listeners.set(node.id, []);
  if (!model.order.has(parentId)) model.order.set(parentId, []);
  model.order.get(parentId).push(node.id);
  return node;
}

export function attachShadow(model, hostId, mode = SHADOW_MODE.OPEN, label) {
  const host = model.nodes.get(hostId);
  if (!host || host.kind !== 'element') throw new Error('只有普通元素可以挂载 Shadow Root');
  if (host.shadowRootId) throw new Error('该宿主已经挂载了 Shadow Root');
  if (mode !== SHADOW_MODE.OPEN && mode !== SHADOW_MODE.CLOSED) {
    throw new Error(`未知 shadow 模式: ${mode}`);
  }
  const root = {
    id: uid('sr'),
    kind: 'shadow-root',
    tag: '#shadow-root',
    label: label || (mode === SHADOW_MODE.CLOSED ? '封闭 Shadow Root' : '开放 Shadow Root'),
    parentId: null, // 影子根不占普通父子链；上行时经 hostId 跨边界
    hostId,
    shadowRootId: null,
    mode,
  };
  model.nodes.set(root.id, root);
  model.listeners.set(root.id, []);
  model.order.set(root.id, []);
  host.shadowRootId = root.id;
  return root;
}

export function childrenOf(model, containerId) {
  const ids = model.order.get(containerId) || [];
  return ids.map((id) => model.nodes.get(id)).filter(Boolean);
}

function collectSubtree(model, id, acc = new Set()) {
  if (acc.has(id)) return acc;
  acc.add(id);
  const node = model.nodes.get(id);
  if (!node) return acc;
  for (const childId of model.order.get(id) || []) collectSubtree(model, childId, acc);
  if (node.kind === 'element' && node.shadowRootId) collectSubtree(model, node.shadowRootId, acc);
  return acc;
}

export function removeNode(model, id) {
  if (id === 'doc') throw new Error('document 根节点不可删除');
  const node = model.nodes.get(id);
  if (!node) return false;
  const subtree = collectSubtree(model, id);
  for (const removedId of subtree) {
    const removed = model.nodes.get(removedId);
    if (removed?.parentId) {
      const siblings = model.order.get(removed.parentId);
      if (siblings) {
        const i = siblings.indexOf(removedId);
        if (i >= 0) siblings.splice(i, 1);
      }
    }
    if (removed?.kind === 'shadow-root' && removed.hostId) {
      const host = model.nodes.get(removed.hostId);
      if (host && host.shadowRootId === removedId) host.shadowRootId = null;
    }
    model.order.delete(removedId);
    model.listeners.delete(removedId);
    model.nodes.delete(removedId);
  }
  return true;
}

export function moveNode(model, id, newParentId, index) {
  const node = model.nodes.get(id);
  const target = model.nodes.get(newParentId);
  if (!node) throw new Error(`节点不存在: ${id}`);
  if (node.kind === 'shadow-root') throw new Error('Shadow Root 随宿主移动，不能单独移动');
  if (!target || (target.kind !== 'element' && target.kind !== 'shadow-root' && target.kind !== 'document')) {
    throw new Error(`目标容器不存在或不可放置节点: ${newParentId}`);
  }
  if (id === 'doc') throw new Error('document 不可移动');
  if (collectSubtree(model, id).has(newParentId)) {
    throw new Error('不能把节点移动到它自己的后代中');
  }
  const oldParent = node.parentId;
  if (oldParent && oldParent !== newParentId) {
    const oldSiblings = model.order.get(oldParent);
    const i = oldSiblings?.indexOf(id) ?? -1;
    if (i >= 0) oldSiblings.splice(i, 1);
  }
  if (!model.order.has(newParentId)) model.order.set(newParentId, []);
  const siblings = model.order.get(newParentId);
  const at = Number.isInteger(index) ? Math.max(0, Math.min(index, siblings.length)) : siblings.length;
  if (oldParent === newParentId) {
    const from = siblings.indexOf(id);
    if (from >= 0) siblings.splice(from, 1);
    const insertAt = Math.max(0, Math.min(at, siblings.length));
    siblings.splice(insertAt, 0, id);
  } else {
    siblings.splice(at, 0, id);
  }
  node.parentId = newParentId;
  return node;
}

export function reorderSibling(model, id, delta) {
  const node = model.nodes.get(id);
  if (!node || !node.parentId) return null;
  const siblings = model.order.get(node.parentId);
  if (!siblings) return null;
  const i = siblings.indexOf(id);
  const j = i + delta;
  if (i < 0 || j < 0 || j >= siblings.length) return null;
  [siblings[i], siblings[j]] = [siblings[j], siblings[i]];
  return siblings;
}

export function modelToJSON(model) {
  return {
    nodes: [...model.nodes.values()],
    order: Object.fromEntries(model.order),
    listeners: Object.fromEntries([...model.listeners.entries()].map(([k, v]) => [k, v])),
  };
}

/* ------------------------------------------------------------------ */
/* 监听器注册表（本次运行之外的“活”注册表）                              */
/* ------------------------------------------------------------------ */

function normalizeAction(action) {
  if (!action || typeof action !== 'object') throw new Error('非法监听器行为');
  const type = action.type;
  const out = { ...action };
  if (type === ACTION_TYPE.STOP) {
    out.mode = action.mode === 'immediate' ? 'immediate' : 'propagation';
  }
  if (type === ACTION_TYPE.LOG) {
    out.text = typeof action.text === 'string' && action.text ? action.text : '监听器被调用';
  }
  if (type === ACTION_TYPE.COUNTER) {
    out.key = typeof action.key === 'string' && action.key ? action.key : 'calls';
  }
  if (type === ACTION_TYPE.THROW) {
    out.message = typeof action.message === 'string' && action.message ? action.message : '演示异常';
  }
  return out;
}

export function addListener(model, nodeId, spec = {}) {
  if (!model.nodes.has(nodeId)) throw new Error(`节点不存在: ${nodeId}`);
  const actions = Array.isArray(spec.actions) && spec.actions.length
    ? spec.actions.map(normalizeAction)
    : [{ type: ACTION_TYPE.LOG, text: spec.text || `${spec.name || '监听器'} 触发` }];
  const listener = {
    id: spec.id || uid('l'),
    name: spec.name || '未命名监听器',
    capture: !!spec.capture, // true=捕获监听；false=冒泡监听。目标节点上两者按注册顺序执行
    enabled: spec.enabled !== false,
    actions,
  };
  if (!model.listeners.has(nodeId)) model.listeners.set(nodeId, []);
  model.listeners.get(nodeId).push(listener);
  return listener;
}

export function removeListener(model, nodeId, listenerId) {
  const list = model.listeners.get(nodeId);
  if (!list) return false;
  const i = list.findIndex((l) => l.id === listenerId);
  if (i < 0) return false;
  list.splice(i, 1);
  return true;
}

export function setListenerEnabled(model, nodeId, listenerId, enabled) {
  const l = model.listeners.get(nodeId)?.find((x) => x.id === listenerId);
  if (!l) return null;
  l.enabled = !!enabled;
  return l;
}

/* ------------------------------------------------------------------ */
/* 传播路径规划（开始分发时冻结）                                        */
/* ------------------------------------------------------------------ */

// 目标 -> 最外层 的原始上行链，跨越 shadow 边界。
export function propagationChain(model, targetId) {
  const chain = [];
  const seen = new Set();
  let cur = targetId;
  while (cur) {
    if (seen.has(cur)) break; // 环保护
    seen.add(cur);
    const node = model.nodes.get(cur);
    if (!node) break;
    chain.push(node);
    if (node.kind === 'shadow-root') cur = node.hostId;
    else cur = node.parentId;
  }
  return chain;
}

// 应用 composed 规则后的有效路径（目标 -> 外层）。
export function effectivePath(chain, composed) {
  if (composed) return chain.slice();
  const boundary = chain.findIndex((n) => n.kind === 'shadow-root');
  return boundary === -1 ? chain.slice() : chain.slice(0, boundary + 1);
}

function snapNode(n) {
  return {
    id: n.id,
    kind: n.kind,
    tag: n.tag,
    label: n.label,
    parentId: n.parentId ?? null,
    hostId: n.hostId ?? null,
    shadowRootId: n.shadowRootId ?? null,
    mode: n.mode ?? null,
  };
}

function snapListener(l) {
  return {
    id: l.id,
    name: l.name,
    capture: !!l.capture,
    enabled: l.enabled !== false,
    actions: l.actions.map((a) => ({ ...a })),
  };
}

// 把冻结路径切分为“作用域段”。每一段对应一个 tree scope：
// 影子段以 shadow-root 结尾；最外段以 document 结尾。
export function decomposePath(path) {
  const segments = [];
  let current = { nodes: [], root: null };
  for (const n of path) {
    current.nodes.push(n);
    if (n.kind === 'shadow-root') {
      current.root = n;
      segments.push(current);
      current = { nodes: [], root: null };
    }
  }
  if (current.nodes.length > 0) {
    const last = current.nodes[current.nodes.length - 1];
    current.root = last.kind === 'document' ? last : null;
    segments.push(current);
  }
  const boundaries = [];
  for (let k = 0; k < segments.length - 1; k += 1) {
    const root = segments[k].root;
    const host = segments[k + 1].nodes[0];
    if (root && host && root.kind === 'shadow-root') {
      boundaries.push({
        index: k,
        rootId: root.id,
        rootLabel: root.label,
        mode: root.mode,
        hostId: host.id,
        hostLabel: host.label,
      });
    }
  }
  return { segments, boundaries };
}

function nodeRef(n) {
  return { kind: 'node', id: n.id, nodeKind: n.kind, tag: n.tag, label: n.label, mode: n.mode ?? null };
}

// 计算某个观察者（当前监听器所在节点）能看到的路径投影。
export function projectView(run, observerNodeId) {
  const path = run.path;
  const { segments, boundaries } = decomposePath(path);
  let observerSegment = 0;
  for (let i = 0; i < segments.length; i += 1) {
    if (segments[i].nodes.some((n) => n.id === observerNodeId)) {
      observerSegment = i;
      break;
    }
  }

  // 该观察者眼中的 event.target：
  // 处于第 0 段（目标所在作用域）时是原始目标；否则重定向为其所在段的首个节点
  // （即跨越内侧边界后的宿主，嵌套时为最靠近观察者的那层宿主）。
  let targetVisible;
  if (observerSegment === 0) {
    targetVisible = { ...nodeRef(segments[0].nodes[0]), retargeted: false };
  } else {
    const host = segments[observerSegment].nodes[0];
    const boundary = boundaries[observerSegment - 1];
    targetVisible = {
      ...nodeRef(host),
      retargeted: true,
      retargetedFromRootId: boundary?.rootId ?? null,
      shadowMode: boundary?.mode ?? null,
    };
  }

  const items = [];
  for (let k = 0; k < segments.length; k += 1) {
    const seg = segments[k];
    if (k < observerSegment) {
      // 观察者位于该段之外：整段（含影子内部）被边界折叠。
      const b = boundaries[k];
      const content = seg.nodes.slice(0, seg.nodes.length - 1); // 去掉段末 shadow-root
      if (b && b.mode === SHADOW_MODE.CLOSED) {
        // 封闭根：投影中绝不出现内部节点的 id/标签。
        items.push({
          kind: 'boundary-hidden',
          boundaryIndex: k,
          mode: SHADOW_MODE.CLOSED,
          hostId: b.hostId,
          hostLabel: b.hostLabel,
          hiddenCount: content.length,
          note: 'closed shadow root 的内部节点对外部观察者不可见，event.target 已重定向为宿主',
        });
      } else {
        items.push({
          kind: 'boundary-open',
          boundaryIndex: k,
          mode: SHADOW_MODE.OPEN,
          rootId: b?.rootId ?? null,
          rootLabel: b?.rootLabel ?? 'open shadow root',
          hostId: b?.hostId ?? null,
          hostLabel: b?.hostLabel ?? null,
          hiddenCount: content.length,
          hiddenNodes: content.map(nodeRef),
          note: 'open shadow root：外部可经 host.shadowRoot 访问内部，但事件 target 仍重定向为宿主',
        });
      }
      continue;
    }
    for (const n of seg.nodes) {
      const item = nodeRef(n);
      if (k === observerSegment && n.id === targetVisible.id) item.role = 'visible-target';
      items.push(item);
    }
    if (k < segments.length - 1) {
      const b = boundaries[k];
      items.push({
        kind: 'boundary-cross',
        boundaryIndex: k,
        mode: b?.mode ?? null,
        rootId: b?.rootId ?? null,
        rootLabel: b?.rootLabel ?? null,
        hostId: b?.hostId ?? null,
        hostLabel: b?.hostLabel ?? null,
        composed: !!run.composed,
      });
    }
  }

  return {
    observerNodeId,
    observerSegment,
    targetVisible,
    items,
  };
}

// 创建一次可暂停分发：冻结路径与监听器快照，并把遍历计划展开为有序 entries。
export function createRun(model, spec = {}) {
  ensureDocument(model);
  const targetId = spec.targetId;
  const target = model.nodes.get(targetId);
  if (!target) throw new Error(`分发目标不存在: ${targetId}`);

  const chain = propagationChain(model, targetId);
  const path = effectivePath(chain, !!spec.composed).map(snapNode);

  // 分发开始瞬间的监听器清单快照（仅覆盖本次路径上的节点）。
  const snapshotByNode = new Map();
  for (const n of path) {
    const live = model.listeners.get(n.id) || [];
    snapshotByNode.set(n.id, live.filter((l) => l.enabled).map(snapListener));
  }

  // station = 同一节点在同一阶段的一个连续监听器块。
  // 遍历顺序与真实传播一致：捕获 外→内；目标（目标节点全部监听器，按注册序）；冒泡 内→外。
  const stations = [];
  const pushStation = (phase, node, listeners) => {
    if (listeners.length === 0) return;
    stations.push({ order: stations.length, phase, node, listeners });
  };

  for (let i = path.length - 1; i >= 1; i -= 1) {
    const n = path[i];
    pushStation(PHASE.CAPTURE, n, snapshotByNode.get(n.id).filter((l) => l.capture));
  }
  const targetNode = path[0];
  pushStation(PHASE.TARGET, targetNode, snapshotByNode.get(targetNode.id) || []);
  for (let i = 1; i < path.length; i += 1) {
    const n = path[i];
    pushStation(PHASE.BUBBLE, n, snapshotByNode.get(n.id).filter((l) => !l.capture));
  }

  const entries = [];
  for (const st of stations) {
    for (const listener of st.listeners) {
      entries.push({
        stationOrder: st.order,
        phase: st.phase,
        node: st.node,
        listener,
      });
    }
  }

  return {
    kind: 'teaching-run',
    id: spec.id || uid('run'),
    eventType: spec.type || 'demo-event',
    composed: !!spec.composed,
    targetId,
    targetLabel: target.label,
    createdAt: new Date().toISOString(),
    path, // 冻结的有效传播路径快照（目标 -> 外层）
    stations,
    entries,
    cursor: 0, // 下一个待处理 entry
    status: 'paused', // paused | done
    steps: [],
    counters: {},
    immediateStopped: false,
    propagationStopped: false,
    stopAtStationOrder: null,
    executedCount: 0,
    skippedCount: 0,
    errorCount: 0,
  };
}

function stateSnapshot(run) {
  return {
    cursor: run.cursor,
    totalEntries: run.entries.length,
    propagationStopped: run.propagationStopped,
    immediateStopped: run.immediateStopped,
    stopAtStationOrder: run.stopAtStationOrder,
    status: run.status,
  };
}

function fillText(template, ctx) {
  return String(template ?? '')
    .replaceAll('{target}', ctx.targetLabel)
    .replaceAll('{currentTarget}', ctx.currentLabel)
    .replaceAll('{type}', ctx.eventType);
}

// 构造传给“演示监听器”的事件对象。监听器行为来自可序列化的 actions 配置
// （教学应用自己的分发器，不使用浏览器原生 Event）。
function createDemoEvent(run, entry, view) {
  const target = view.targetVisible;
  const event = {
    type: run.eventType,
    composed: run.composed,
    isTrusted: false,
    target,
    currentTarget: nodeRef(entry.node),
    phaseCode: PHASE_CODE[entry.phase] ?? 0,
    phase: entry.phase,
    defaultPrevented: false,
    _propagationStopped: false,
    _immediateStopped: false,
    stopPropagation() {
      this._propagationStopped = true;
    },
    stopImmediatePropagation() {
      this._propagationStopped = true;
      this._immediateStopped = true;
    },
    preventDefault() {
      this.defaultPrevented = true;
    },
    stopPropagationCalled() {
      return this._propagationStopped;
    },
    stopImmediatePropagationCalled() {
      return this._immediateStopped;
    },
    composedPath() {
      // 以当前监听器视角返回投影路径的节点引用（教学投影）。
      return projectView(run, entry.node.id).items.filter((i) => i.kind === 'node');
    },
  };
  return event;
}

function executeActions(actions, event, run, context) {
  const effects = [];
  for (const action of actions) {
    switch (action.type) {
      case ACTION_TYPE.LOG: {
        const text = fillText(action.text, {
          targetLabel: event.target?.label ?? run.targetLabel,
          currentLabel: context.node.label,
          eventType: run.eventType,
        });
        effects.push({ type: ACTION_TYPE.LOG, text });
        break;
      }
      case ACTION_TYPE.COUNTER: {
        const key = action.key || context.listener.id;
        run.counters[key] = (run.counters[key] || 0) + 1;
        effects.push({ type: ACTION_TYPE.COUNTER, key, value: run.counters[key] });
        break;
      }
      case ACTION_TYPE.STOP: {
        if (action.mode === 'immediate') event.stopImmediatePropagation();
        else event.stopPropagation();
        effects.push({ type: ACTION_TYPE.STOP, mode: action.mode === 'immediate' ? 'immediate' : 'propagation' });
        break;
      }
      case ACTION_TYPE.PREVENT_DEFAULT: {
        event.preventDefault();
        effects.push({ type: ACTION_TYPE.PREVENT_DEFAULT });
        break;
      }
      case ACTION_TYPE.THROW: {
        const message = action.message || '演示监听器抛出异常';
        effects.push({ type: ACTION_TYPE.THROW, message });
        const err = new Error(message);
        err.name = 'DemoListenerError';
        throw err;
      }
      default:
        effects.push({ type: 'unknown', raw: action.type });
    }
  }
  return effects;
}

// 推进一步：处理 entries[cursor]，返回本次记录的 step；全部处理完返回 null。
// 这是唯一会执行监听器副作用的入口；回放代码路径不得调用它。
export function advance(run) {
  if (run.status === 'done' || run.cursor >= run.entries.length) {
    run.status = 'done';
    return null;
  }
  const entry = run.entries[run.cursor];
  const seq = run.steps.length;
  const view = projectView(run, entry.node.id);

  let skipReason = null;
  if (run.immediateStopped) {
    skipReason = 'stopImmediatePropagation';
  } else if (run.propagationStopped && entry.stationOrder > run.stopAtStationOrder) {
    skipReason = 'stopPropagation';
  }

  if (skipReason) {
    const step = {
      seq,
      kind: 'skip',
      skipReason,
      phase: entry.phase,
      stationOrder: entry.stationOrder,
      node: { ...entry.node },
      listener: { ...entry.listener, actions: entry.listener.actions.map((a) => ({ ...a })) },
      effects: [],
      error: null,
      view,
      eventStateAfter: stateSnapshot(run),
    };
    run.steps.push(step);
    run.cursor += 1;
    run.skippedCount += 1;
    if (run.cursor >= run.entries.length) run.status = 'done';
    return step;
  }

  const event = createDemoEvent(run, entry, view);
  let effects = [];
  let error = null;
  try {
    effects = executeActions(entry.listener.actions, event, run, { node: entry.node, listener: entry.listener });
  } catch (e) {
    error = e && e.message ? String(e.message) : String(e);
    run.errorCount += 1;
  }

  // 把监听器通过事件对象触发的停止信号汇总到 run 状态。
  if (event._immediateStopped) {
    run.immediateStopped = true;
    run.propagationStopped = true;
    if (run.stopAtStationOrder == null) run.stopAtStationOrder = entry.stationOrder;
  } else if (event._propagationStopped && run.stopAtStationOrder == null) {
    run.propagationStopped = true;
    run.stopAtStationOrder = entry.stationOrder;
  }

  const step = {
    seq,
    kind: 'invoke',
    phase: entry.phase,
    stationOrder: entry.stationOrder,
    node: { ...entry.node },
    listener: { ...entry.listener, actions: entry.listener.actions.map((a) => ({ ...a })) },
    effects,
    error,
    view,
    eventStateAfter: stateSnapshot(run),
  };
  run.steps.push(step);
  run.cursor += 1;
  run.executedCount += 1;
  if (run.cursor >= run.entries.length) run.status = 'done';
  return step;
}

// 一次性跑完整个 run（主要用于测试与“自动播放”的无计时器版本）。
export function runToEnd(run) {
  const produced = [];
  let step = advance(run);
  while (step) {
    produced.push(step);
    step = advance(run);
  }
  return produced;
}

// 从已记录 trace 中按回放游标取步骤（纯读取，不执行任何监听器）。
export function getRecordedStep(trace, cursor) {
  const steps = trace?.run?.steps;
  if (!Array.isArray(steps)) return null;
  if (cursor < 0 || cursor >= steps.length) return null;
  return steps[cursor];
}

export function traceOutcome(run) {
  return {
    totalEntries: run.entries.length,
    executed: run.executedCount,
    skipped: run.skippedCount,
    errors: run.errorCount,
    propagationStopped: run.propagationStopped,
    immediateStopped: run.immediateStopped,
    status: run.status,
  };
}
