/**
 * Drawflow 协同编辑适配层（无服务端）
 * ------------------------------------------------------------------
 * 本模块是 Drawflow 之上的可选协同层，不修改 src/drawflow.js 本体：
 *   - CollabSession  ：与 DOM 无关的操作日志 / 归约器 / 冲突规则 / 墓碑 /
 *                      撤销策略 / 快照导入导出，可在 Node 中直接单测。
 *   - DrawflowCollab ：把 CollabSession 的效果（effects）应用到真实的
 *                      Drawflow 实例（图数据 + SVG 画布），并把用户在
 *                      Drawflow 中的原生操作（拖动、连线、删除）翻译为
 *                      协同操作。
 *
 * 传输由应用负责：应用通过 collab.onLocalOperation(op) 拿到本地产生的
 * 操作，自行通过任意通道（页面内队列 / BroadcastChannel / WebSocket …）
 * 投递给对端，对端调用 collab.applyRemote(op) 接入。
 *
 * 身份约定：
 *   - 节点使用稳定 nodeId（不使用 Drawflow 自增序号）。
 *   - 端口使用稳定 portId，同时直接作为 Drawflow 的端口 class / 数据键
 *     （形如 input_1 的“当前序号”绝不当作身份；删除端口不会重排身份）。
 *   - 连线使用两端稳定端口推导的 edgeKey：`conn:${outPort}>${inPort}`。
 *
 * 操作信封（CollabOp）：
 *   { opId, actorId, actorSeq, deps: string[], type, ...payload }
 *   opId      全局唯一，重复投递只应用一次；
 *   actorId   实例/参与者稳定身份；
 *   actorSeq  同一 actorId 内单调递增的逻辑序号；
 *   deps      本操作因果依赖的 opId 列表，缺依赖先暂存，依赖补齐后按序释放。
 */

export const COLLAB_FORMAT = 'drawflow-collab-snapshot/1';

/** 操作类型（覆盖节点 / 端口 / 连线的增删与节点移动） */
export const OP_TYPE = Object.freeze({
  NODE_ADD: 'node.add',
  NODE_MOVE: 'node.move',
  NODE_REMOVE: 'node.remove',
  PORT_ADD: 'port.add',
  PORT_REMOVE: 'port.remove',
  CONN_ADD: 'conn.add',
  CONN_REMOVE: 'conn.remove',
});

/** 公开的结果 / 拒绝原因码（应用与测试可依赖这些稳定字符串） */
export const COLLAB_CODE = Object.freeze({
  APPLIED: 'applied',
  DUPLICATE: 'duplicate',
  STAGED: 'staged',
  INVALID: 'invalid',
  // 并发“删端口 + 加连线”：删除获胜，连线因端点已墓碑被拒绝
  ENDPOINT_DELETED: 'endpoint-deleted',
  PORT_ID_CONFLICT: 'port-id-conflict',
  NODE_TOMBSTONED: 'node-tombstoned',
  // 本地撤销被公开冲突规则拒绝
  UNDO_NOTHING: 'nothing-to-undo',
  UNDO_BLOCKED_REMOTE_DEPENDENCY: 'undo-blocked-remote-dependency',
  UNDO_INVERSE_REJECTED: 'undo-inverse-rejected',
});

const VALID_TYPES = new Set(Object.values(OP_TYPE));

/** 生成稳定随机 id（优先使用平台 crypto，兜底 Math.random） */
export function uid(prefix = 'op') {
  const rand =
    typeof globalThis !== 'undefined' && globalThis.crypto && typeof globalThis.crypto.randomUUID === 'function'
      ? globalThis.crypto.randomUUID().replace(/-/g, '')
      : `${Date.now().toString(36)}${Math.random().toString(36).slice(2, 12)}`;
  return `${prefix}_${rand}`;
}

function clone(value) {
  return value === undefined ? undefined : JSON.parse(JSON.stringify(value));
}

function asInt(value, fallback = 0) {
  const n = Number(value);
  return Number.isFinite(n) ? n : fallback;
}

function isPortToken(id) {
  // 直接用作 Drawflow class 与 querySelector 片段，要求 CSS 标识符安全
  return typeof id === 'string' && /^[A-Za-z][A-Za-z0-9_-]*$/.test(id);
}

/**
 * 并发移动决胜次序键：先比 actorSeq（数值大者胜），
 * 相同再比 actorId（字典序大者胜）。两个副本拿到同一组操作必然得到同一结论。
 */
export function moveRank(op) {
  return [asInt(op.actorSeq), String(op.actorId)];
}

export function rankGreater(a, b) {
  if (a[0] !== b[0]) return a[0] > b[0];
  return a[1] > b[1];
}

/** 连线的稳定身份：由两端端口身份唯一确定 */
export function edgeKeyOf(outPort, inPort) {
  return `conn:${outPort}>${inPort}`;
}

/**
 * CollabSession —— 纯协同状态机（不接触 DOM / Drawflow）。
 *
 * 典型用法：
 *   const session = new CollabSession({ actorId: 'actor-a' });
 *   session.applyRemote(op);            // 投递远端操作
 *   session.submitLocal({type, ...});   // 提交本地操作（自动补路由字段）
 *   session.exportSnapshot();           // 导出共享身份 / 已处理操作 / 墓碑
 *   session.loadSnapshot(bundle);       // 重新导入
 */
export class CollabSession {
  constructor(options = {}) {
    this.actorId = String(options.actorId || uid('actor'));
    this.roomId = options.roomId || 'default-room';
    this.localSeq = asInt(options.localSeq, 0);

    /** opId -> 完整操作信封（所有见过的操作，含暂存与已处理） */
    this.ops = new Map();
    /** opId -> 已完成归约（终态）的操作；重复投递据此去重 */
    this.processed = new Set();
    /** opId -> 因缺依赖 / 缺实体而暂存的操作 */
    this.staged = new Map();

    /** 共享规范图（存活实体） */
    this.graph = {
      nodes: new Map(), // nodeId -> NodeRecord
      ports: new Map(), // portId -> PortRecord
      conns: new Map(), // edgeKey -> ConnectionRecord
    };

    /** 必要墓碑：实体被删除后保留，用于冲突判定与导出/重放 */
    this.tombstones = {
      nodes: new Map(), // nodeId -> Tombstone
      ports: new Map(), // portId -> Tombstone
      conns: new Map(), // edgeKey -> Tombstone
    };

    /** 每个节点当前“获胜移动”的治理操作（并发移动决胜） */
    this.moveGovernor = new Map(); // nodeId -> { opId, actorId, actorSeq, pos_x, pos_y }
    /** 每个实体最近一次影响它的已处理 opId（用于本地操作声明因果依赖） */
    this.nodeTip = new Map(); // nodeId -> opId
    this.portTip = new Map(); // portId -> opId
    this.connTip = new Map(); // edgeKey -> opId
    /** 全局最近处理的 opId（本地操作默认因果链尖端） */
    this.tipOpId = null;

    /** 当前用户自己的本地逻辑操作撤销栈（只记本 actor 提交的操作） */
    this.localHistory = [];

    this._listeners = new Map();
  }

  /* ---------------- 轻量事件 ---------------- */

  on(event, handler) {
    if (!this._listeners.has(event)) this._listeners.set(event, new Set());
    this._listeners.get(event).add(handler);
    return () => this._listeners.get(event)?.delete(handler);
  }

  emit(event, payload) {
    const set = this._listeners.get(event);
    if (!set) return;
    // 监听器异常直接向上传播（归约/接入调用方可感知），不做静默吞掉
    for (const handler of Array.from(set)) {
      handler(payload);
    }
  }

  /* ---------------- 公共查询 ---------------- */

  /** 深拷贝的规范图，供断言 / UI 渲染 */
  getGraph() {
    return {
      nodes: Array.from(this.graph.nodes.values()).map(clone),
      ports: Array.from(this.graph.ports.values()).map(clone),
      connections: Array.from(this.graph.conns.values()).map(clone),
    };
  }

  processedCount() {
    return this.processed.size;
  }

  stagedCount() {
    return this.staged.size;
  }

  /** 判断 maybeAncestorId 是否为 op 的（传递）因果前驱 */
  isCausalAncestor(maybeAncestorId, op) {
    if (!maybeAncestorId || !op) return false;
    const stack = Array.isArray(op.deps) ? op.deps.slice() : [];
    const seen = new Set();
    while (stack.length) {
      const id = stack.pop();
      if (id === maybeAncestorId) return true;
      if (seen.has(id)) continue;
      seen.add(id);
      const dep = this.ops.get(id);
      if (dep && Array.isArray(dep.deps)) stack.push(...dep.deps);
    }
    return false;
  }

  /** 本地新操作的默认依赖：全局尖端 + 相关实体尖端（“基于当前已知依赖提交”） */
  currentDeps(extraTipIds = []) {
    const deps = [];
    const push = (id) => {
      if (id && this.processed.has(id) && !deps.includes(id)) deps.push(id);
    };
    push(this.tipOpId);
    for (const id of extraTipIds) push(id);
    return deps;
  }

  /* ---------------- 入口：远端操作 ---------------- */

  /**
   * 接收一个远端操作。
   * @returns {{status:'applied'|'duplicate'|'staged'|'invalid', op?, effects?, drained?, missing?}}
   */
  applyRemote(rawOp) {
    const op = this.normalizeIncoming(rawOp);
    if (!op) {
      return { status: COLLAB_CODE.INVALID, reason: 'malformed-op', op: rawOp };
    }
    // 重复到达（无论此前已应用还是仍在暂存）只认一次
    if (this.ops.has(op.opId)) {
      return { status: COLLAB_CODE.DUPLICATE, opId: op.opId, type: op.type };
    }
    this.ops.set(op.opId, op);

    const missingDeps = (op.deps || []).filter((d) => !this.processed.has(d));
    if (missingDeps.length > 0) {
      this.staged.set(op.opId, op);
      this.emit('staged', { op, missing: missingDeps });
      return { status: COLLAB_CODE.STAGED, op, missing: missingDeps };
    }

    const first = this._reduceReady(op, 'remote');
    if (first.waitFor) {
      this.staged.set(op.opId, op);
      this.emit('staged', { op, missing: first.waitFor, reason: 'missing-entity' });
      return { status: COLLAB_CODE.STAGED, op, missing: first.waitFor, reason: 'missing-entity' };
    }
    this._commitApplied(op, first);

    const drained = [];
    // 依赖/实体补齐后，反复释放暂存队列（支持链式乱序）
    let progress = true;
    while (progress) {
      progress = false;
      for (const [id, stagedOp] of Array.from(this.staged.entries())) {
        const depMissing = (stagedOp.deps || []).filter((d) => !this.processed.has(d));
        if (depMissing.length > 0) continue;
        const r = this._reduceReady(stagedOp, 'remote');
        if (r.waitFor) continue; // 实体仍缺，继续等待
        this.staged.delete(id);
        this._commitApplied(stagedOp, r);
        drained.push({ op: stagedOp, effects: r.effects || [] });
        progress = true;
        break; // 状态已变化，重新扫描
      }
    }

    return { status: COLLAB_CODE.APPLIED, op, effects: first.effects, result: first, drained };
  }

  /** 归约成功后的统一提交：去重集合、因果尖端、效果事件（适配器据此渲染） */
  _commitApplied(op, reduced, origin = 'remote') {
    this.processed.add(op.opId);
    this.tipOpId = op.opId;
    this.emit('applied', { op, effects: reduced.effects || [], origin });
  }

  /* ---------------- 入口：本地操作 ---------------- */

  /**
   * 提交本地逻辑操作。由适配器的用户动作 / Drawflow 事件调用。
   * 自动补齐 opId / actorId / actorSeq / deps；立即归约并通过
   * 'applied' 与 'local-op' 事件通知适配器渲染与传输。
   * @param {object} body 操作体（不含路由字段），可含显式 deps
   * @param {{recordHistory?: boolean}} [options] recordHistory=false 用于撤销补偿操作
   */
  submitLocal(body, options = {}) {
    if (!body || !VALID_TYPES.has(body.type)) {
      throw new Error(`[Collab] invalid local op type: ${body?.type}`);
    }
    const recordHistory = options.recordHistory !== false;
    const beforePos = this._captureMoveBefore(body);
    const removeSnapshot = this._captureRemoveBefore(body);
    const opId = body.opId || uid('op');
    const actorSeq = ++this.localSeq;
    const deps = Array.isArray(body.deps)
      ? Array.from(new Set(body.deps.filter(Boolean)))
      : this.currentDeps(this._tipHints(body));
    // 路由字段以本 session 为准，body 中的同名字段不允许覆盖
    const op = { ...body, opId, actorId: this.actorId, actorSeq, deps };
    this.ops.set(op.opId, op);

    const reduced = this._reduceReady(op, 'local');
    if (reduced.waitFor) {
      // 本地动作理论上不会缺实体；若发生则暂存，避免静默丢失
      this.staged.set(op.opId, op);
      return { status: COLLAB_CODE.STAGED, op, missing: reduced.waitFor };
    }

    this._commitApplied(op, reduced, 'local');
    if (recordHistory) {
      this.localHistory.push({
        opId: op.opId,
        type: op.type,
        op,
        beforePos,
        removeSnapshot,
        at: Date.now(),
      });
    }

    this.emit('local-op', op);
    return { status: COLLAB_CODE.APPLIED, op, effects: reduced.effects };
  }

  /** 本地撤销：只撤回当前 actor 自己的最后一笔逻辑操作（见 docs/collab-api.md 冲突规则） */
  undoLocal() {
    const entry = this.localHistory[this.localHistory.length - 1];
    if (!entry) {
      return {
        ok: false,
        code: COLLAB_CODE.UNDO_NOTHING,
        reason: '当前用户没有可撤销的本地逻辑操作',
      };
    }

    const blockers = this.findRemoteDependents(entry.op);
    if (blockers.length > 0) {
      return {
        ok: false,
        code: COLLAB_CODE.UNDO_BLOCKED_REMOTE_DEPENDENCY,
        reason:
          '该操作创建的节点/端口已被其他参与者的已应用操作依赖（如连线登记）；' +
          '按公开冲突规则拒绝撤销，以避免留下悬挂连接。',
        opId: entry.opId,
        type: entry.type,
        blocking: blockers,
      };
    }

    const inverseBodies = this.buildInverseBatch(entry);
    // 先弹出被撤销的条目；反向补偿操作不再压入撤销栈，
    // 这样连续撤销会沿用户自己的历史逐笔回退。
    this.localHistory.pop();
    const inverseOps = [];
    let rejectedEffect = null;
    try {
      for (const body of inverseBodies) {
        const r = this.submitLocal(body, { recordHistory: false });
        inverseOps.push(r.op);
        const rejected = (r.effects || []).find((e) => e.kind === 'conn.rejected' || e.kind === 'node.move-rejected');
        if (rejected && !rejectedEffect) rejectedEffect = rejected;
      }
    } catch (err) {
      return { ok: false, code: COLLAB_CODE.UNDO_INVERSE_REJECTED, reason: String(err?.message || err), opId: entry.opId };
    }

    if (rejectedEffect) {
      return {
        ok: false,
        code: COLLAB_CODE.UNDO_INVERSE_REJECTED,
        reason: `反向操作被冲突规则拒绝：${rejectedEffect.reason || rejectedEffect.kind}`,
        undoneOpId: entry.opId,
        inverseOp: inverseOps[0],
        inverseOps,
        effect: rejectedEffect,
      };
    }
    return { ok: true, undoneOpId: entry.opId, inverseOp: inverseOps[0], inverseOps };
  }

  /**
   * 公开冲突规则：查找“远端（其他 actor）已应用且当前仍存活”的、
   * 依赖某本地操作所创建实体的结构引用。
   */
  findRemoteDependents(op) {
    const blockers = [];
    const actorOf = (opId) => this.ops.get(opId)?.actorId || null;
    const isRemote = (opId) => {
      const a = actorOf(opId);
      return a && a !== this.actorId;
    };
    const pushBlocker = (b) => blockers.push(b);

    if (op.type === OP_TYPE.NODE_ADD) {
      const nodeId = op.node?.id ?? op.nodeId;
      if (!nodeId) return blockers;
      for (const conn of this.graph.conns.values()) {
        if (conn.outNode === nodeId || conn.inNode === nodeId) {
          if (isRemote(conn.createdBy)) {
            pushBlocker({ kind: 'connection', id: conn.id, opId: conn.createdBy, actorId: actorOf(conn.createdBy), detail: { outPort: conn.outPort, inPort: conn.inPort } });
          }
        }
      }
      const node = this.graph.nodes.get(nodeId);
      if (node) {
        for (const pid of [...node.inputs, ...node.outputs]) {
          const port = this.graph.ports.get(pid);
          if (port && isRemote(port.createdBy)) {
            pushBlocker({ kind: 'port', id: pid, opId: port.createdBy, actorId: actorOf(port.createdBy) });
          }
        }
      }
    } else if (op.type === OP_TYPE.PORT_ADD) {
      const pid = op.portId ?? op.port?.id;
      for (const conn of this.graph.conns.values()) {
        if (conn.outPort === pid || conn.inPort === pid) {
          if (isRemote(conn.createdBy)) {
            pushBlocker({ kind: 'connection', id: conn.id, opId: conn.createdBy, actorId: actorOf(conn.createdBy) });
          }
        }
      }
    }
    return blockers;
  }

  /** 导出协同快照：共享身份 + 已处理操作日志 + 墓碑 */
  exportSnapshot() {
    return {
      format: COLLAB_FORMAT,
      roomId: this.roomId,
      actorId: this.actorId,
      exportedAt: new Date().toISOString(),
      localSeq: this.localSeq,
      graph: {
        nodes: Array.from(this.graph.nodes.values()).map(clone),
        ports: Array.from(this.graph.ports.values()).map(clone),
        connections: Array.from(this.graph.conns.values()).map(clone),
      },
      tombstones: {
        nodes: Array.from(this.tombstones.nodes.values()).map(clone),
        ports: Array.from(this.tombstones.ports.values()).map(clone),
        connections: Array.from(this.tombstones.conns.values()).map(clone),
      },
      ops: Array.from(this.ops.values()).map(clone),
      processed: Array.from(this.processed),
    };
  }

  /**
   * 重新导入快照。恢复规范图、墓碑、操作日志与去重集合；
   * 导入后再投递快照内的任何 opId 都按重复消息安全忽略。
   * 保留当前 session 的 actorId（同一页面里每个编辑器是不同参与者）。
   */
  loadSnapshot(bundle) {
    if (!bundle || bundle.format !== COLLAB_FORMAT) {
      throw new Error(`[Collab] 非法协同快照：format 应为 ${COLLAB_FORMAT}`);
    }
    this.ops = new Map((bundle.ops || []).map((op) => [op.opId, op]));
    this.processed = new Set(bundle.processed && bundle.processed.length ? bundle.processed : (bundle.ops || []).map((op) => op.opId));
    this.staged = new Map();

    this.graph = { nodes: new Map(), ports: new Map(), conns: new Map() };
    for (const n of bundle.graph?.nodes || []) this.graph.nodes.set(n.id, n);
    for (const p of bundle.graph?.ports || []) this.graph.ports.set(p.id, p);
    for (const c of bundle.graph?.connections || []) this.graph.conns.set(c.id, c);

    this.tombstones = { nodes: new Map(), ports: new Map(), conns: new Map() };
    for (const t of bundle.tombstones?.nodes || []) this.tombstones.nodes.set(t.id, t);
    for (const t of bundle.tombstones?.ports || []) this.tombstones.ports.set(t.id, t);
    for (const t of bundle.tombstones?.connections || []) this.tombstones.conns.set(t.id, t);

    // 恢复本 actor 的序号水位，避免导入后本地 opId/seq 回退
    let maxSeq = asInt(bundle.localSeq, 0);
    for (const op of this.ops.values()) {
      if (op.actorId === this.actorId) maxSeq = Math.max(maxSeq, asInt(op.actorSeq, 0));
    }
    this.localSeq = maxSeq;

    // 由节点当前获胜移动重建治理者
    this.moveGovernor = new Map();
    this.nodeTip = new Map();
    this.portTip = new Map();
    this.connTip = new Map();
    for (const node of this.graph.nodes.values()) {
      if (node.movedBy) {
        const op = this.ops.get(node.movedBy);
        if (op) {
          this.moveGovernor.set(node.id, { opId: op.opId, actorId: op.actorId, actorSeq: asInt(op.actorSeq), pos_x: node.pos_x, pos_y: node.pos_y });
        }
        this.nodeTip.set(node.id, node.movedBy);
      }
      if (node.createdBy) this.nodeTip.set(node.id, node.createdBy);
    }
    for (const port of this.graph.ports.values()) if (port.createdBy) this.portTip.set(port.id, port.createdBy);
    for (const conn of this.graph.conns.values()) if (conn.createdBy) this.connTip.set(conn.id, conn.createdBy);
    const processedOps = (bundle.ops || []).filter((op) => this.processed.has(op.opId));
    this.tipOpId = processedOps.length ? processedOps[processedOps.length - 1].opId : null;

    this.localHistory = [];
    this.emit('snapshot-loaded', { snapshot: bundle });
    return { ok: true, nodeCount: this.graph.nodes.size, portCount: this.graph.ports.size, connCount: this.graph.conns.size, opCount: this.ops.size };
  }

  /* ================= 内部：归一化 ================= */

  normalizeIncoming(raw) {
    if (!raw || typeof raw !== 'object') return null;
    const op = {
      opId: raw.opId,
      actorId: raw.actorId,
      actorSeq: asInt(raw.actorSeq, NaN),
      deps: Array.isArray(raw.deps) ? raw.deps.map(String) : [],
      type: raw.type,
    };
    if (typeof op.opId !== 'string' || !op.opId) return null;
    if (typeof op.actorId !== 'string' || !op.actorId) return null;
    if (!Number.isInteger(op.actorSeq)) return null;
    if (!VALID_TYPES.has(op.type)) return null;
    // 携带 payload（除信封外的字段原样保留）
    for (const key of Object.keys(raw)) {
      if (!['opId', 'actorId', 'actorSeq', 'deps', 'type'].includes(key)) op[key] = raw[key];
    }
    return op;
  }

  _tipHints(body) {
    const hints = [];
    if (body.type === OP_TYPE.NODE_MOVE) hints.push(body.nodeId);
    if (body.type === OP_TYPE.NODE_REMOVE) hints.push(body.nodeId);
    if (body.type === OP_TYPE.PORT_ADD || body.type === OP_TYPE.PORT_REMOVE) hints.push(body.nodeId);
    if (body.type === OP_TYPE.CONN_ADD || body.type === OP_TYPE.CONN_REMOVE) {
      if (body.connId) hints.push(body.connId);
      if (body.outPort) hints.push(body.outPort);
      if (body.inPort) hints.push(body.inPort);
    }
    return hints;
  }

  _captureMoveBefore(body) {
    if (body.type !== OP_TYPE.NODE_MOVE) return null;
    const node = this.graph.nodes.get(body.nodeId);
    return node ? { pos_x: node.pos_x, pos_y: node.pos_y } : null;
  }

  /** 删除类操作执行前快照被删子树，供撤销时完整恢复（节点+端口+级联连线） */
  _captureRemoveBefore(body) {
    if (body.type === OP_TYPE.NODE_REMOVE) {
      const node = this.graph.nodes.get(body.nodeId);
      if (!node) return null;
      const ports = [
        ...node.inputs.map((id) => this.graph.ports.get(id)).filter(Boolean).map(clone),
        ...node.outputs.map((id) => this.graph.ports.get(id)).filter(Boolean).map(clone),
      ];
      const conns = Array.from(this.graph.conns.values())
        .filter((c) => c.outNode === node.id || c.inNode === node.id)
        .map(clone);
      return { kind: 'node', node: clone(node), ports, conns };
    }
    if (body.type === OP_TYPE.PORT_REMOVE) {
      const portId = body.portId ?? body.port?.id;
      const port = this.graph.ports.get(portId);
      if (!port) return null;
      const conns = Array.from(this.graph.conns.values())
        .filter((c) => c.outPort === portId || c.inPort === portId)
        .map(clone);
      return { kind: 'port', port: clone(port), conns };
    }
    if (body.type === OP_TYPE.CONN_REMOVE) {
      const cid = body.connId || (body.outPort && body.inPort ? edgeKeyOf(body.outPort, body.inPort) : null);
      const conn = cid ? this.graph.conns.get(cid) : null;
      return conn ? { kind: 'conn', conn: clone(conn) } : null;
    }
    return null;
  }

  _recordTombstone(kind, id, op) {
    const t = { id, opId: op.opId, actorId: op.actorId, actorSeq: asInt(op.actorSeq) };
    this.tombstones[kind].set(id, t);
    return t;
  }

  /* ================= 内部：归约 ================= */

  _reduceReady(op, origin) {
    switch (op.type) {
      case OP_TYPE.NODE_ADD:
        return this._reduceNodeAdd(op);
      case OP_TYPE.NODE_MOVE:
        return this._reduceNodeMove(op);
      case OP_TYPE.NODE_REMOVE:
        return this._reduceNodeRemove(op);
      case OP_TYPE.PORT_ADD:
        return this._reducePortAdd(op);
      case OP_TYPE.PORT_REMOVE:
        return this._reducePortRemove(op);
      case OP_TYPE.CONN_ADD:
        return this._reduceConnAdd(op);
      case OP_TYPE.CONN_REMOVE:
        return this._reduceConnRemove(op);
      default:
        return { effects: [{ kind: 'noop', reason: 'unknown-type' }] };
    }
  }

  _portSpecId(spec) {
    if (spec == null) return null;
    if (typeof spec === 'string') return spec;
    return spec.id ?? spec.portId ?? null;
  }

  _addPortRecord(op, nodeId, kind, spec) {
    const id = this._portSpecId(spec);
    if (!id || typeof id !== 'string') return null;
    if (this.graph.ports.has(id)) return this.graph.ports.get(id);
    if (this.tombstones.ports.has(id)) this.tombstones.ports.delete(id); // 同身份重建（撤销反向）
    const port = {
      id,
      nodeId,
      kind: kind === 'in' ? 'in' : 'out',
      label: typeof spec === 'object' && spec?.label ? String(spec.label) : '',
      createdBy: op.opId,
    };
    this.graph.ports.set(id, port);
    this.portTip.set(id, op.opId);
    return port;
  }

  _reduceNodeAdd(op) {
    const n = op.node || {};
    const id = n.id ?? op.nodeId;
    if (!id) return { effects: [{ kind: 'reject', code: COLLAB_CODE.INVALID, reason: 'node.add 缺少 node.id' }] };

    const existing = this.graph.nodes.get(id);
    if (existing) {
      return { effects: [{ kind: 'noop', reason: 'node-exists', nodeId: id }] };
    }
    if (this.tombstones.nodes.has(id)) this.tombstones.nodes.delete(id);

    const node = {
      id,
      name: n.name || 'node',
      html: n.html ?? '',
      data: clone(n.data) || {},
      cls: n.class ?? n.cls ?? '',
      pos_x: asInt(n.pos_x, 0),
      pos_y: asInt(n.pos_y, 0),
      inputs: [],
      outputs: [],
      createdBy: op.opId,
      movedBy: null,
    };
    this.graph.nodes.set(id, node);
    this.nodeTip.set(id, op.opId);

    const effects = [{ kind: 'node.add', node: clone(node) }];
    for (const spec of n.inputs || []) {
      const port = this._addPortRecord(op, id, 'in', spec);
      if (port && !node.inputs.includes(port.id)) {
        node.inputs.push(port.id);
        effects.push({ kind: 'port.add', port: clone(port) });
      }
    }
    for (const spec of n.outputs || []) {
      const port = this._addPortRecord(op, id, 'out', spec);
      if (port && !node.outputs.includes(port.id)) {
        node.outputs.push(port.id);
        effects.push({ kind: 'port.add', port: clone(port) });
      }
    }
    return { effects };
  }

  _reduceNodeMove(op) {
    const nodeId = op.nodeId;
    const node = this.graph.nodes.get(nodeId);
    if (!node) {
      if (this.tombstones.nodes.has(nodeId)) {
        return { effects: [{ kind: 'node.move-rejected', nodeId, code: COLLAB_CODE.NODE_TOMBSTONED, reason: '节点已删除' }] };
      }
      return { waitFor: [`node:${nodeId}`] };
    }

    const nextPos = { pos_x: asInt(op.pos_x, node.pos_x), pos_y: asInt(op.pos_y, node.pos_y) };
    const governor = this.moveGovernor.get(nodeId);

    let shouldApply = true;
    let conflict = null;
    if (governor) {
      const causalAfter =
        this.isCausalAncestor(governor.opId, op) ||
        (op.actorId === governor.actorId && asInt(op.actorSeq) > asInt(governor.actorSeq));
      if (!causalAfter) {
        // 并发移动：固定次序决胜（actorSeq 再 actorId）
        const incomingRank = moveRank(op);
        const govRank = [asInt(governor.actorSeq), String(governor.actorId)];
        if (!rankGreater(incomingRank, govRank)) {
          shouldApply = false;
          conflict = { winnerOpId: governor.opId, winnerActorId: governor.actorId, winnerRank: govRank, incomingRank };
        }
      }
    }

    if (!shouldApply) {
      return {
        effects: [
          {
            kind: 'node.move-conflict',
            nodeId,
            pos_x: node.pos_x,
            pos_y: node.pos_y,
            opId: op.opId,
            ...conflict,
            reason: 'concurrent-move-loser',
          },
        ],
      };
    }

    node.pos_x = nextPos.pos_x;
    node.pos_y = nextPos.pos_y;
    node.movedBy = op.opId;
    this.moveGovernor.set(nodeId, { opId: op.opId, actorId: op.actorId, actorSeq: asInt(op.actorSeq), pos_x: node.pos_x, pos_y: node.pos_y });
    this.nodeTip.set(nodeId, op.opId);
    return {
      effects: [
        { kind: 'node.move', nodeId, pos_x: node.pos_x, pos_y: node.pos_y, opId: op.opId, actorId: op.actorId, actorSeq: asInt(op.actorSeq) },
      ],
    };
  }

  /** 删除一个端口并级联删除其所有连线；返回产生的 effects（顺序：先边后端口） */
  _cascadeRemovePort(op, portId) {
    const port = this.graph.ports.get(portId);
    const effects = [];
    const incident = Array.from(this.graph.conns.values()).filter((c) => c.outPort === portId || c.inPort === portId);
    for (const conn of incident) {
      this.graph.conns.delete(conn.id);
      this._recordTombstone('conns', conn.id, op);
      this.connTip.set(conn.id, op.opId);
      effects.push({ kind: 'conn.remove', conn: clone(conn), cascade: true });
    }
    if (port) {
      this.graph.ports.delete(portId);
      const node = this.graph.nodes.get(port.nodeId);
      if (node) {
        node.inputs = node.inputs.filter((id) => id !== portId);
        node.outputs = node.outputs.filter((id) => id !== portId);
      }
      this._recordTombstone('ports', portId, op);
      effects.push({ kind: 'port.remove', portId, nodeId: port.nodeId, portKind: port.kind, cascade: true });
    } else if (this.tombstones.ports.has(portId)) {
      // 已删除：幂等
    }
    return effects;
  }

  _reducePortAdd(op) {
    const portId = op.portId ?? op.port?.id;
    const nodeId = op.nodeId ?? op.port?.nodeId;
    const kind = op.kind ?? op.port?.kind ?? 'in';
    if (!portId || !nodeId) return { effects: [{ kind: 'reject', code: COLLAB_CODE.INVALID, reason: 'port.add 缺少 nodeId/portId' }] };
    const node = this.graph.nodes.get(nodeId);
    if (!node) {
      if (this.tombstones.nodes.has(nodeId)) {
        return { effects: [{ kind: 'port.rejected', portId, code: COLLAB_CODE.NODE_TOMBSTONED, reason: '节点已删除' }] };
      }
      return { waitFor: [`node:${nodeId}`] };
    }
    const existing = this.graph.ports.get(portId);
    if (existing) {
      if (existing.nodeId === nodeId && existing.kind === (kind === 'out' ? 'out' : 'in')) {
        return { effects: [{ kind: 'noop', reason: 'port-exists', portId }] };
      }
      return { effects: [{ kind: 'port.rejected', portId, code: COLLAB_CODE.PORT_ID_CONFLICT, reason: '端口身份已属于其他节点/方向' }] };
    }
    const port = this._addPortRecord(op, nodeId, kind, { id: portId, label: op.label });
    const bucket = port.kind === 'in' ? node.inputs : node.outputs;
    if (!bucket.includes(portId)) bucket.push(portId);
    return { effects: [{ kind: 'port.add', port: clone(port) }] };
  }

  _reducePortRemove(op) {
    const portId = op.portId ?? op.port?.id;
    if (!portId) return { effects: [{ kind: 'reject', code: COLLAB_CODE.INVALID, reason: 'port.remove 缺少 portId' }] };
    if (!this.graph.ports.has(portId)) {
      if (this.tombstones.ports.has(portId)) return { effects: [{ kind: 'noop', reason: 'port-already-removed', portId }] };
      return { waitFor: [`port:${portId}`] };
    }
    return { effects: this._cascadeRemovePort(op, portId) };
  }

  _reduceNodeRemove(op) {
    const nodeId = op.nodeId ?? op.node?.id;
    if (!nodeId) return { effects: [{ kind: 'reject', code: COLLAB_CODE.INVALID, reason: 'node.remove 缺少 nodeId' }] };
    const node = this.graph.nodes.get(nodeId);
    if (!node) {
      if (this.tombstones.nodes.has(nodeId)) return { effects: [{ kind: 'noop', reason: 'node-already-removed', nodeId }] };
      return { waitFor: [`node:${nodeId}`] };
    }
    const effects = [];
    // 先级联所有端口（内部会级联连线），顺序固定
    const portIds = [...node.inputs, ...node.outputs];
    for (const pid of portIds) effects.push(...this._cascadeRemovePort(op, pid));
    this.graph.nodes.delete(nodeId);
    this.moveGovernor.delete(nodeId);
    this._recordTombstone('nodes', nodeId, op);
    effects.push({ kind: 'node.remove', nodeId, cascade: true });
    return { effects };
  }

  _resolveConnEndpoints(op) {
    const outPort = op.outPort;
    const inPort = op.inPort;
    const out = this.graph.ports.get(outPort) || null;
    const input = this.graph.ports.get(inPort) || null;
    const outNodeId = op.outNode || out?.nodeId;
    const inNodeId = op.inNode || input?.nodeId;
    return { outPort, inPort, out, input, outNodeId, inNodeId };
  }

  _reduceConnAdd(op) {
    const { outPort, inPort, out, input, outNodeId, inNodeId } = this._resolveConnEndpoints(op);
    if (!outPort || !inPort) {
      return { effects: [{ kind: 'conn.rejected', code: COLLAB_CODE.INVALID, reason: 'conn.add 缺少两端端口身份' }] };
    }

    // 端点存活判定：删除端口 / 删除节点获胜，绝不产生幽灵边
    const outDead = this.tombstones.ports.has(outPort) || (outNodeId && this.tombstones.nodes.has(outNodeId));
    const inDead = this.tombstones.ports.has(inPort) || (inNodeId && this.tombstones.nodes.has(inNodeId));
    if (outDead || inDead) {
      const reason = outDead ? `输出端口 ${outPort} 已被删除（删除获胜）` : `输入端口 ${inPort} 已被删除（删除获胜）`;
      return {
        effects: [
          { kind: 'conn.rejected', code: COLLAB_CODE.ENDPOINT_DELETED, reason, outPort, inPort, outNode: outNodeId, inNode: inNodeId },
        ],
      };
    }
    if (!out || !input) {
      // 端点操作尚未到达：交给依赖暂存 / 实体等待
      const wait = [];
      if (!out) wait.push(`port:${outPort}`);
      if (!input) wait.push(`port:${inPort}`);
      return { waitFor: wait };
    }
    if (out.kind !== 'out') {
      return { effects: [{ kind: 'conn.rejected', code: COLLAB_CODE.INVALID, reason: `${outPort} 不是输出端口` }] };
    }
    if (input.kind !== 'in') {
      return { effects: [{ kind: 'conn.rejected', code: COLLAB_CODE.INVALID, reason: `${inPort} 不是输入端口` }] };
    }

    const edgeKey = edgeKeyOf(outPort, inPort);
    const cid = op.connId || edgeKey;
    const existing = this.graph.conns.get(cid) ||
      Array.from(this.graph.conns.values()).find((c) => c.edgeKey === edgeKey);
    if (existing) return { effects: [{ kind: 'noop', reason: 'connection-exists', connId: existing.id }] };
    if (this.tombstones.conns.has(cid)) this.tombstones.conns.delete(cid); // 同边重建（撤销反向）
    if (this.tombstones.conns.has(edgeKey)) this.tombstones.conns.delete(edgeKey);

    const conn = {
      id: cid,
      edgeKey,
      connId: cid,
      outNode: out.nodeId,
      outPort,
      inNode: input.nodeId,
      inPort,
      createdBy: op.opId,
    };
    this.graph.conns.set(cid, conn);
    this.connTip.set(cid, op.opId);
    return { effects: [{ kind: 'conn.add', conn: clone(conn) }] };
  }

  _reduceConnRemove(op) {
    const edgeKey = op.outPort && op.inPort ? edgeKeyOf(op.outPort, op.inPort) : null;
    const cid = op.connId || edgeKey;
    if (!cid) return { effects: [{ kind: 'reject', code: COLLAB_CODE.INVALID, reason: 'conn.remove 缺少 connId 或两端端口' }] };
    let conn = this.graph.conns.get(cid);
    if (!conn && edgeKey) conn = Array.from(this.graph.conns.values()).find((c) => c.edgeKey === edgeKey);
    if (!conn) {
      if (this.tombstones.conns.has(cid) || (edgeKey && this.tombstones.conns.has(edgeKey))) {
        return { effects: [{ kind: 'noop', reason: 'conn-already-removed', connId: cid }] };
      }
      return { waitFor: [`conn:${cid}`] };
    }
    this.graph.conns.delete(conn.id);
    this._recordTombstone('conns', conn.id, op);
    if (conn.edgeKey && conn.edgeKey !== conn.id) this._recordTombstone('conns', conn.edgeKey, op);
    this.connTip.set(conn.id, op.opId);
    return { effects: [{ kind: 'conn.remove', conn: clone(conn) }] };
  }

  /* ================= 内部：撤销反向操作构造 ================= */

  /** 撤销反向操作批：删除类操作可能需要“重建实体 + 重建级联连线”多笔补偿 */
  buildInverseBatch(entry) {
    const op = entry.op;
    const snap = entry.removeSnapshot;

    if (op.type === OP_TYPE.NODE_REMOVE && snap?.kind === 'node') {
      const n = snap.node;
      const bodies = [{
        type: OP_TYPE.NODE_ADD,
        node: {
          id: n.id, name: n.name, html: n.html, data: n.data, class: n.cls,
          pos_x: n.pos_x, pos_y: n.pos_y,
          inputs: snap.ports.filter((p) => p.kind === 'in').map((p) => ({ id: p.id })),
          outputs: snap.ports.filter((p) => p.kind === 'out').map((p) => ({ id: p.id })),
        },
        deps: [op.opId],
      }];
      for (const c of snap.conns) {
        bodies.push({
          type: OP_TYPE.CONN_ADD,
          connId: c.id, outNode: c.outNode, outPort: c.outPort, inNode: c.inNode, inPort: c.inPort,
          deps: [op.opId],
        });
      }
      return bodies;
    }

    if (op.type === OP_TYPE.PORT_REMOVE && snap?.kind === 'port') {
      const p = snap.port;
      const bodies = [{
        type: OP_TYPE.PORT_ADD, nodeId: p.nodeId, kind: p.kind, portId: p.id, label: p.label,
        deps: [op.opId],
      }];
      for (const c of snap.conns) {
        bodies.push({
          type: OP_TYPE.CONN_ADD,
          connId: c.id, outNode: c.outNode, outPort: c.outPort, inNode: c.inNode, inPort: c.inPort,
          deps: [op.opId],
        });
      }
      return bodies;
    }

    if (op.type === OP_TYPE.CONN_REMOVE && snap?.kind === 'conn') {
      const c = snap.conn;
      return [{
        type: OP_TYPE.CONN_ADD,
        connId: c.id, outNode: c.outNode, outPort: c.outPort, inNode: c.inNode, inPort: c.inPort,
        deps: [op.opId],
      }];
    }

    return [this.buildInverse(entry)];
  }

  buildInverse(entry) {
    const op = entry.op;
    switch (op.type) {
      case OP_TYPE.NODE_ADD:
        // 撤销节点新增 => 以同一稳定身份删除（策略检查已确认无远端依赖）
        return { type: OP_TYPE.NODE_REMOVE, nodeId: op.node?.id ?? op.nodeId, deps: [op.opId] };
      case OP_TYPE.PORT_ADD:
        return { type: OP_TYPE.PORT_REMOVE, nodeId: op.nodeId, portId: op.portId ?? op.port?.id, kind: op.kind, deps: [op.opId] };
      case OP_TYPE.CONN_ADD: {
        const c = this.graph.conns.get(op.connId || edgeKeyOf(op.outPort, op.inPort)) || {
          outNode: op.outNode, outPort: op.outPort, inNode: op.inNode, inPort: op.inPort,
        };
        return { type: OP_TYPE.CONN_REMOVE, connId: c.id || op.connId, outNode: c.outNode, outPort: c.outPort, inNode: c.inNode, inPort: c.inPort, deps: [op.opId] };
      }
      case OP_TYPE.NODE_MOVE: {
        const before = entry.beforePos || { pos_x: op.pos_x, pos_y: op.pos_y };
        return { type: OP_TYPE.NODE_MOVE, nodeId: op.nodeId, pos_x: before.pos_x, pos_y: before.pos_y, deps: [op.opId] };
      }
      case OP_TYPE.CONN_REMOVE:
        return { type: OP_TYPE.CONN_ADD, outNode: op.outNode, outPort: op.outPort, inNode: op.inNode, inPort: op.inPort, connId: op.connId, deps: [op.opId] };
      case OP_TYPE.PORT_REMOVE:
        return { type: OP_TYPE.PORT_ADD, nodeId: op.nodeId, portId: op.portId ?? op.port?.id, kind: op.kind, deps: [op.opId] };
      case OP_TYPE.NODE_REMOVE: {
        // 尽力恢复：以同一身份重建节点与其端口（级联删除的连线不自动恢复）
        const tomb = this.tombstones.nodes.get(op.nodeId);
        const saved = entry.removedNode || null;
        if (saved) {
          return {
            type: OP_TYPE.NODE_ADD,
            node: { id: saved.id, name: saved.name, html: saved.html, data: saved.data, class: saved.cls, pos_x: saved.pos_x, pos_y: saved.pos_y,
              inputs: saved.inputs.map((id) => ({ id })), outputs: saved.outputs.map((id) => ({ id })) },
            deps: [op.opId],
          };
        }
        return { type: OP_TYPE.NODE_ADD, node: { id: op.nodeId, pos_x: 0, pos_y: 0 }, deps: [op.opId] };
      }
      default:
        throw new Error(`[Collab] 不支持撤销的操作类型: ${op.type}`);
    }
  }
}

/* ===================================================================== */
/* DrawflowCollab —— 绑定真实 Drawflow 实例的适配层                        */
/* ===================================================================== */

/**
 * @typedef {Object} DrawflowLike 最小 Drawflow 实例结构（本模块只依赖这些成员）
 */

/**
 * 把 CollabSession 接到一个 Drawflow 实例上。
 *
 * const collab = new DrawflowCollab(editor, { actorId: 'actor-a' });
 * collab.onLocalOperation((op) => transport.send(op));
 * transport.on('message', (op) => collab.applyRemote(op));
 */
export class DrawflowCollab {
  /**
   * @param {object} df 已 start() 的 Drawflow 实例
   * @param {object} [options]
   * @param {string} [options.actorId] 本编辑器参与者稳定 id
   * @param {string} [options.roomId] 协同房间 id
   * @param {CollabSession} [options.session] 复用外部 session（测试 / 多适配器）
   */
  constructor(df, options = {}) {
    if (!df || typeof df !== 'object') throw new Error('[DrawflowCollab] 需要一个 Drawflow 实例');
    this.df = df;
    this.session = options.session || new CollabSession({ actorId: options.actorId || uid('actor'), roomId: options.roomId });
    this.actorId = this.session.actorId;

    /** @type {Set<(op:object)=>void>} 本地操作传输回调 */
    this.localOpHandlers = new Set();
    /** 程序化应用效果时的重入保护计数（抑制 Drawflow 事件回环） */
    this._applyingDepth = 0;
    this._bound = [];
    this._gestureCleanup = [];
    /** 原生删除手势的级联事件批处理（节点删除会先级联触发 connectionRemoved） */
    this._pendingConnRemovals = [];
    this._pendingNodeRemovals = [];
    this._connFlushScheduled = false;

    this._bindDrawflowEvents();

    // session 的 'applied' 事件是唯一的效果分发点；适配器与应用都通过
    // collab.on(...) / collab.session.on(...) 订阅同一事件总线，
    // 这里只负责把效果落到 Drawflow，绝不能再向同一总线 re-emit（回环）。
    this.session.on('applied', ({ op, effects }) => {
      this._executeEffects(op, effects || []);
    });
  }

  /* ---------------- 对外接口（任务要求的两个核心入口） ---------------- */

  /**
   * 接入一个来自传输层的远端操作。返回 session.applyRemote 的结构化结果。
   */
  applyRemote(op) {
    return this.session.applyRemote(op);
  }

  /**
   * 注册本地操作回调：本地用户动作产生的每个逻辑操作都会调用 handler(op)。
   * 应用负责把 op 投递给对端；返回取消注册函数。
   * @param {(op:object)=>void} handler
   * @returns {() => void}
   */
  onLocalOperation(handler) {
    if (typeof handler !== 'function') throw new TypeError('[DrawflowCollab] onLocalOperation 需要函数');
    this.localOpHandlers.add(handler);
    return () => this.localOpHandlers.delete(handler);
  }

  /** 透传 session 事件（applied / staged / snapshot-loaded / local-op …） */
  on(event, handler) {
    return this.session.on(event, handler);
  }

  /* ---------------- 本地动作（示例按钮 / 测试调用） ---------------- */

  /**
   * 新增节点。spec 可带稳定 id 与初始端口：
   *   collab.addNode({ id:'n1', name:'处理', html:'<div>x</div>', data:{},
   *                    pos_x:120, pos_y:80, inputs:[{id:'n1-in'}], outputs:[{id:'n1-out'}] })
   * 不传 id 时自动生成稳定身份。返回 submitLocal 结果（含 op）。
   */
  addNode(spec = {}) {
    const id = spec.id || uid('node');
    const node = {
      id,
      name: spec.name || 'node',
      html: spec.html ?? `<div>${spec.title ?? (spec.name || 'Node')}</div>`,
      data: spec.data || {},
      class: spec.class || spec.className || '',
      pos_x: asInt(spec.pos_x, 0),
      pos_y: asInt(spec.pos_y, 0),
      inputs: (spec.inputs || []).map((p) => (typeof p === 'string' ? { id: p } : p)),
      outputs: (spec.outputs || []).map((p) => (typeof p === 'string' ? { id: p } : p)),
    };
    return this.session.submitLocal({ type: OP_TYPE.NODE_ADD, node });
  }

  removeNode(nodeId) {
    return this.session.submitLocal({ type: OP_TYPE.NODE_REMOVE, nodeId });
  }

  /** 新增端口（稳定 portId；直接成为 Drawflow 端口 class/数据键） */
  addPort(nodeId, kind, portId) {
    const id = portId || uid(kind === 'out' ? 'pout' : 'pin');
    const safeId = isPortToken(id) ? id : uid(kind === 'out' ? 'pout' : 'pin');
    return this.session.submitLocal({ type: OP_TYPE.PORT_ADD, nodeId, kind: kind === 'out' ? 'out' : 'in', portId: safeId });
  }

  removePort(nodeId, portId) {
    return this.session.submitLocal({ type: OP_TYPE.PORT_REMOVE, nodeId, portId });
  }

  /** 程序化新增连线（用户从端口拖线由 Drawflow 事件自动翻译，无需调用） */
  addConnection(endpoints) {
    const { outNode, outPort, inNode, inPort } = endpoints;
    return this.session.submitLocal({ type: OP_TYPE.CONN_ADD, outNode, outPort, inNode, inPort });
  }

  removeConnection(target) {
    if (typeof target === 'string') {
      return this.session.submitLocal({ type: OP_TYPE.CONN_REMOVE, connId: target });
    }
    return this.session.submitLocal({
      type: OP_TYPE.CONN_REMOVE,
      connId: target.connId || edgeKeyOf(target.outPort, target.inPort),
      outNode: target.outNode, outPort: target.outPort, inNode: target.inNode, inPort: target.inPort,
    });
  }

  /**
   * 提交节点移动（拖动结束时由 nodeMoved 事件自动调用，也可在测试中直接调用）。
   * 依赖默认带上该节点最近已知操作 —— 拖动期间若应用过远端移动，
   * 新移动会显式依赖它，形成因果后继而非并发决胜。
   */
  commitLocalMove(nodeId, posX, posY, extraDeps = []) {
    const deps = this.session.currentDeps([this.session.nodeTip.get(nodeId), ...extraDeps].filter(Boolean));
    return this.session.submitLocal({
      type: OP_TYPE.NODE_MOVE,
      nodeId,
      pos_x: asInt(posX),
      pos_y: asInt(posY),
      deps,
    });
  }

  /** 本地撤销（见 CollabSession.undoLocal 的公开冲突规则） */
  undoLocal() {
    return this.session.undoLocal();
  }

  /* ---------------- 快照 ---------------- */

  exportSnapshot() {
    return this.session.exportSnapshot();
  }

  /** 导入快照并把 Drawflow 画布重建为快照中的共享图（不产生协同操作） */
  importSnapshot(bundle) {
    const result = this.session.loadSnapshot(bundle);
    this._rebuildCanvas();
    return result;
  }

  getGraph() {
    return this.session.getGraph();
  }

  /* ---------------- Drawflow 事件 -> 本地操作 ---------------- */

  _bindDrawflowEvents() {
    const df = this.df;
    const on = (event, handler) => {
      df.on(event, handler);
      this._bound.push({ event, handler });
    };

    // 原生拖动结束（Drawflow 仅在位置确实变化时派发 nodeMoved，detail 为裸 nodeId）
    on('nodeMoved', (nodeId) => {
      if (this._applyingDepth > 0) return;
      const dataNode = this._dfNodeData(nodeId);
      const posX = dataNode ? dataNode.pos_x : this._nodeDomPos(nodeId)?.left ?? 0;
      const posY = dataNode ? dataNode.pos_y : this._nodeDomPos(nodeId)?.top ?? 0;
      this.commitLocalMove(String(nodeId), posX, posY);
    });

    // 原生拖线成功：class 即稳定 portId
    on('connectionCreated', (d) => {
      if (this._applyingDepth > 0) return;
      const endpoints = {
        outNode: String(d.output_id),
        outPort: String(d.output_class),
        inNode: String(d.input_id),
        inPort: String(d.input_class),
      };
      const res = this.session.submitLocal({ type: OP_TYPE.CONN_ADD, ...endpoints });
      // 若归约因端点已删除而拒绝（理论上极少），回滚 Drawflow 已登记的原生边
      const rejected = (res.effects || []).some((e) => e.kind === 'conn.rejected');
      if (rejected) {
        this._guard(() => df.removeSingleConnection(endpoints.outNode, endpoints.inNode, endpoints.outPort, endpoints.inPort));
      }
    });

    // 原生删除连线（选中连线后 Delete / 删除按钮）。
    // 节点删除会在同一同步调用栈内先级联触发多条 connectionRemoved，
    // 而 nodeRemoved 在其后才派发；因此把边删除延迟到微任务批处理，
    // 若本批出现了节点删除，则级联边统一由 node.remove 一个逻辑操作表达。
    on('connectionRemoved', (d) => {
      if (this._applyingDepth > 0) return;
      this._pendingConnRemovals.push(d);
      if (!this._connFlushScheduled) {
        this._connFlushScheduled = true;
        queueMicrotask(() => this._flushNativeRemovals());
      }
    });

    // 原生删除节点（Delete 键 / 右键删除框）
    on('nodeRemoved', (nodeId) => {
      if (this._applyingDepth > 0) return;
      this._pendingNodeRemovals.push(String(nodeId));
      this.session.submitLocal({ type: OP_TYPE.NODE_REMOVE, nodeId: String(nodeId) });
    });

    // 本地操作 -> 传输回调
    this.session.on('local-op', (op) => {
      for (const handler of Array.from(this.localOpHandlers)) {
        try {
          handler(op);
        } catch (err) {
          // 传输回调失败不影响本地状态
          setTimeout(() => { throw err; }, 0);
        }
      }
    });
  }

  /** 微任务批次：提交非节点级联的原生连线删除 */
  _flushNativeRemovals() {
    this._connFlushScheduled = false;
    const connBatch = this._pendingConnRemovals.splice(0);
    const nodeBatch = new Set(this._pendingNodeRemovals.splice(0));
    for (const d of connBatch) {
      if (nodeBatch.has(String(d.output_id)) || nodeBatch.has(String(d.input_id))) continue;
      this.session.submitLocal({
        type: OP_TYPE.CONN_REMOVE,
        connId: edgeKeyOf(String(d.output_class), String(d.input_class)),
        outNode: String(d.output_id),
        outPort: String(d.output_class),
        inNode: String(d.input_id),
        inPort: String(d.input_class),
      });
    }
  }

  destroy() {
    for (const { event, handler } of this._bound) this.df.removeListener?.(event, handler);
    for (const cleanup of this._gestureCleanup) cleanup();
    this.localOpHandlers.clear();
  }

  /* ---------------- 效果应用到 Drawflow ---------------- */

  _guard(fn) {
    this._applyingDepth++;
    try {
      return fn();
    } finally {
      this._applyingDepth--;
    }
  }

  _executeEffects(op, effects) {
    this._guard(() => {
      for (const effect of effects) this._executeEffect(effect, op);
    });
  }

  _executeEffect(e) {
    switch (e.kind) {
      case 'node.add':
        this._mountNode(e.node);
        break;
      case 'node.move':
        this._applyNodeMove(e);
        break;
      case 'node.move-conflict':
      case 'node.move-rejected':
      case 'conn.rejected':
      case 'port.rejected':
      case 'noop':
      case 'reject':
        // 仅状态/事件层面的结果，画布无需变更
        break;
      case 'node.remove':
        this._removeNodeView(e.nodeId);
        break;
      case 'port.add':
        this._mountPort(e.port);
        break;
      case 'port.remove':
        this._removePortView(e.portId, e.nodeId);
        break;
      case 'conn.add':
        this._mountConnection(e.conn);
        break;
      case 'conn.remove':
        this._removeConnectionView(e.conn);
        break;
      default:
        // 未知效果不致命
        break;
    }
  }

  _moduleName() {
    return this.df.module || 'Home';
  }

  _dfData() {
    return this.df.drawflow.drawflow[this._moduleName()].data;
  }

  _dfNodeData(nodeId) {
    return this._dfData()[nodeId] || null;
  }

  _nodeEl(nodeId) {
    return this.df.container.querySelector(`#node-${cssId(nodeId)}`);
  }

  _nodeDomPos(nodeId) {
    const el = this._nodeEl(nodeId);
    if (!el) return null;
    return { left: parseFloat(el.style.left) || 0, top: parseFloat(el.style.top) || 0 };
  }

  /**
   * 挂载节点：复用 Drawflow.addNode 的内容/数据绑定逻辑（0 初始端口），
   * 然后把内部临时数字 id 重键为稳定 nodeId。此时尚无连线，重键安全。
   */
  _mountNode(node) {
    if (this._nodeEl(node.id) || this._dfNodeData(node.id)) return; // 幂等
    const tmpId = this.df.addNode(
      node.name || 'node',
      0, 0,
      node.pos_x || 0,
      node.pos_y || 0,
      node.cls || '',
      node.data || {},
      node.html ?? ''
    );
    const data = this._dfData()[tmpId];
    const el = this.df.container.querySelector(`#node-${tmpId}`);
    if (el) el.id = `node-${node.id}`;
    if (data) {
      data.id = node.id;
      this._dfData()[node.id] = data;
      delete this._dfData()[tmpId];
    }
    // 节点自带的稳定端口（规范记录里 inputs/outputs 是 portId 字符串数组；
    // 兼容 {id} 规格对象）。后续 port.add 效果对同一端口幂等。
    for (const p of node.inputs || []) {
      const pid = typeof p === 'string' ? p : p?.id;
      if (pid) this._mountPort({ id: pid, nodeId: node.id, kind: 'in' });
    }
    for (const p of node.outputs || []) {
      const pid = typeof p === 'string' ? p : p?.id;
      if (pid) this._mountPort({ id: pid, nodeId: node.id, kind: 'out' });
    }
  }

  /** 挂载稳定端口：base class（input/output）+ 稳定 token class，并登记数据键 */
  _mountPort(port) {
    const { id: portId, nodeId, kind } = port;
    const nodeEl = this._nodeEl(nodeId);
    const dataNode = this._dfNodeData(nodeId);
    if (!nodeEl || !dataNode) return;
    const bucketName = kind === 'out' ? 'outputs' : 'inputs';
    const wrap = nodeEl.querySelector(`.${bucketName}`);
    if (!wrap) return;

    if (!wrap.querySelector(`[data-port-id="${cssAttr(portId)}"]`)) {
      const el = this.df.container.ownerDocument.createElement('div');
      el.classList.add(kind === 'out' ? 'output' : 'input');
      el.classList.add(portId); // 稳定身份即 Drawflow class / 数据键
      el.setAttribute('data-port-id', portId);
      if (port.label) el.title = port.label;
      wrap.appendChild(el);
    }
    const bucket = dataNode[bucketName];
    if (!bucket[portId]) bucket[portId] = { connections: [] };
    this.df.updateConnectionNodes(`node-${nodeId}`);
  }

  _removePortView(portId, nodeId) {
    const port = this.session.graph.ports.get(portId) || null;
    const targetNode = nodeId || port?.nodeId;
    if (targetNode) {
      const nodeEl = this._nodeEl(targetNode);
      const el = nodeEl?.querySelector(`[data-port-id="${cssAttr(portId)}"]`);
      if (el) el.remove();
      const dataNode = this._dfNodeData(targetNode);
      if (dataNode) {
        if (dataNode.inputs[portId]) delete dataNode.inputs[portId];
        if (dataNode.outputs[portId]) delete dataNode.outputs[portId];
      }
      this.df.updateConnectionNodes(`node-${targetNode}`);
    }
  }

  _removeNodeView(nodeId) {
    const el = this._nodeEl(nodeId);
    if (el) el.remove();
    const data = this._dfData();
    if (data[nodeId]) delete data[nodeId];
  }

  _mountConnection(conn) {
    // Drawflow.addConnection 负责两端登记 + SVG 画布 + 路径计算；
    // 若原生拖线已先行登记（用户手势路径），其内部 existence 检查会变为 no-op。
    this.df.addConnection(conn.outNode, conn.inNode, conn.outPort, conn.inPort);
  }

  _removeConnectionView(conn) {
    this.df.removeSingleConnection(conn.outNode, conn.inNode, conn.outPort, conn.inPort);
  }

  /**
   * 应用远端/本地移动。
   * 关键交互保护：若本编辑器正由用户拖动该节点（Drawflow drag 状态），
   * 只更新共享 session 模型（归约器已更新）与 Drawflow 数据，不重写 DOM
   * 位置、不重建节点，保留本地拖动预览与交互句柄；松手提交的新移动会以
   * 因果依赖（deps 含本次远端移动 opId）取胜并同步画布。
   */
  _applyNodeMove(e) {
    const { nodeId, pos_x, pos_y } = e;
    const draggingHere = this._isLocalDragging(nodeId);
    const dataNode = this._dfNodeData(nodeId);
    if (draggingHere) {
      // 拖动中：不动 DOM、不动 Drawflow 位置数据（拖动循环自己维护），
      // 共享模型 CollabSession 已在归约阶段更新为远端决胜位置。
      return;
    }
    if (dataNode) {
      dataNode.pos_x = pos_x;
      dataNode.pos_y = pos_y;
    }
    const el = this._nodeEl(nodeId);
    if (el) {
      el.style.left = `${pos_x}px`;
      el.style.top = `${pos_y}px`;
    }
    this.df.updateConnectionNodes(`node-${nodeId}`);
  }

  _isLocalDragging(nodeId) {
    const df = this.df;
    return (
      df.drag === true &&
      !!df.ele_selected &&
      df.ele_selected.nodeType === 1 &&
      df.ele_selected.id === `node-${nodeId}`
    );
  }

  /** 快照导入后整画布重建（按固定顺序：节点 -> 端口 -> 连线） */
  _rebuildCanvas() {
    this.df.clear();
    const graph = this.session.getGraph();
    for (const node of graph.nodes) this._mountNode(node);
    for (const port of graph.ports) this._mountPort(port);
    for (const conn of graph.connections) this._mountConnection(conn);
  }

  /* ---------------- 一致性检查（验证 / 测试用） ---------------- */

  /**
   * 核对三层状态一致：
   *   1) CollabSession 共享图（数据）
   *   2) Drawflow 两端连接登记（outputs[*].connections 与 inputs[*].connections）
   *   3) 画布 DOM（节点 / 端口 / 连线 SVG 与 class）
   * 返回 { consistent, issues, counts }。
   */
  inspect() {
    const issues = [];
    const doc = this.df.container.ownerDocument;
    const data = this._dfData();
    const graph = this.session.getGraph();
    const portById = new Map(graph.ports.map((p) => [p.id, p]));

    const expect = (cond, message) => {
      if (!cond) issues.push(message);
    };

    // ---- 节点 ----
    for (const node of graph.nodes) {
      const el = this._nodeEl(node.id);
      expect(!!el, `节点 ${node.id} 缺少画布元素 #node-${node.id}`);
      const d = data[node.id];
      expect(!!d, `节点 ${node.id} 缺少 Drawflow 数据登记`);
      if (d) {
        expect(Number(d.pos_x) === Number(node.pos_x) && Number(d.pos_y) === Number(node.pos_y),
          `节点 ${node.id} 模型位置(${d.pos_x},${d.pos_y}) 与共享图(${node.pos_x},${node.pos_y}) 不一致`);
      }
      if (el && !this._isLocalDragging(node.id)) {
        const left = parseFloat(el.style.left);
        const top = parseFloat(el.style.top);
        expect(left === Number(node.pos_x) && top === Number(node.pos_y),
          `节点 ${node.id} 画布位置(${left},${top}) 与共享图(${node.pos_x},${node.pos_y}) 不一致`);
      }
    }

    // ---- 端口：数据键 + DOM class ----
    for (const port of graph.ports) {
      const nodeData = data[port.nodeId];
      expect(!!nodeData, `端口 ${port.id} 所属节点 ${port.nodeId} 无数据`);
      if (nodeData) {
        const bucket = port.kind === 'out' ? nodeData.outputs : nodeData.inputs;
        expect(!!bucket[port.id], `端口 ${port.id} 未登记到 ${port.kind==='out'?'outputs':'inputs'}["${port.id}"]`);
      }
      const nodeEl = this._nodeEl(port.nodeId);
      const portEl = nodeEl?.querySelector(`[data-port-id="${cssAttr(port.id)}"]`);
      expect(!!portEl, `端口 ${port.id} 缺少画布元素`);
      if (portEl) {
        expect(portEl.classList.contains(port.kind === 'out' ? 'output' : 'input'), `端口 ${port.id} 缺少基础 class`);
        expect(portEl.classList.contains(port.id), `端口 ${port.id} 的稳定 class 缺失`);
      }
    }

    // ---- 连线：共享图 -> 两端登记 -> DOM SVG ----
    const svgSelector = (c) =>
      `svg.connection.node_in_node-${cssId(c.inNode)}.node_out_node-${cssId(c.outNode)}.${cssClass(c.outPort)}.${cssClass(c.inPort)}`;
    for (const c of graph.connections) {
      const outNodeData = data[c.outNode];
      const inNodeData = data[c.inNode];
      expect(!!outNodeData, `连线 ${c.id} 输出节点 ${c.outNode} 无数据`);
      expect(!!inNodeData, `连线 ${c.id} 输入节点 ${c.inNode} 无数据`);
      const outArr = outNodeData?.outputs?.[c.outPort]?.connections;
      const inArr = inNodeData?.inputs?.[c.inPort]?.connections;
      expect(Array.isArray(outArr) && outArr.some((r) => String(r.node) === String(c.inNode) && String(r.output) === String(c.inPort)),
        `连线 ${c.id} 输出端登记缺失：outputs[${c.outPort}].connections 未指向 ${c.inNode}/${c.inPort}`);
      expect(Array.isArray(inArr) && inArr.some((r) => String(r.node) === String(c.outNode) && String(r.input) === String(c.outPort)),
        `连线 ${c.id} 输入端登记缺失：inputs[${c.inPort}].connections 未指向 ${c.outNode}/${c.outPort}`);
      const svg = this.df.container.querySelector(svgSelector(c));
      expect(!!svg, `连线 ${c.id} 缺少画布 SVG（${svgSelector(c)}）`);
      const svgs = this.df.container.querySelectorAll(svgSelector(c));
      expect(svgs.length === 1, `连线 ${c.id} 画布 SVG 数量应为 1，实际 ${svgs.length}`);
    }

    // ---- 反向扫描：Drawflow 模型里不得有幽灵登记 ----
    for (const [nodeId, nodeData] of Object.entries(data)) {
      for (const [portKey, portData] of Object.entries(nodeData.inputs || {})) {
        for (const ref of portData.connections || []) {
          const canonical = graph.connections.find(
            (c) => c.inNode === nodeId && c.inPort === portKey && c.outNode === String(ref.node) && c.outPort === String(ref.input)
          );
          expect(!!canonical, `幽灵输入登记：节点 ${nodeId} 端口 ${portKey} -> ${ref.node}/${ref.input} 不在共享图中`);
          const refPort = portById.get(portKey);
          expect(!!refPort, `端口 ${portKey} 在共享身份中不存在（可能使用了旧序号身份）`);
        }
      }
      for (const [portKey, portData] of Object.entries(nodeData.outputs || {})) {
        for (const ref of portData.connections || []) {
          const canonical = graph.connections.find(
            (c) => c.outNode === nodeId && c.outPort === portKey && c.inNode === String(ref.node) && c.inPort === String(ref.output)
          );
          expect(!!canonical, `幽灵输出登记：节点 ${nodeId} 端口 ${portKey} -> ${ref.node}/${ref.output} 不在共享图中`);
          expect(!!portById.get(portKey), `端口 ${portKey} 在共享身份中不存在（可能使用了旧序号身份）`);
        }
      }
    }

    // ---- 反向扫描：DOM 中不得有多余连线 / 端口 ----
    const domConns = this.df.container.querySelectorAll('svg.connection');
    for (const svg of Array.from(domConns)) {
      const cls = svg.classList;
      // 拖线进行中的临时橡皮筋 SVG 只有 'connection' 一个 class，跳过
      if (cls.length < 5) continue;
      // class 顺序：connection(0) node_in_node-X(1) node_out_node-Y(2) outPort(3) inPort(4)
      const inNode = cls[1]?.replace('node_in_node-', '');
      const outNode = cls[2]?.replace('node_out_node-', '');
      const outPort = cls[3];
      const inPort = cls[4];
      const canonical = graph.connections.find((c) => c.inNode === inNode && c.outNode === outNode && c.inPort === inPort && c.outPort === outPort);
      expect(!!canonical, `画布存在游离连线 SVG：${cls[1]} ${cls[2]} ${outPort} ${inPort}`);
    }
    const domPorts = this.df.container.querySelectorAll('.drawflow-node .input[data-port-id], .drawflow-node .output[data-port-id]');
    expect(domPorts.length === graph.ports.length, `画布端口数 ${domPorts.length} 与共享端口数 ${graph.ports.length} 不一致`);

    return {
      consistent: issues.length === 0,
      issues,
      counts: {
        nodes: graph.nodes.length,
        ports: graph.ports.length,
        connections: graph.connections.length,
        domNodes: this.df.container.querySelectorAll('.drawflow-node').length,
        domPorts: domPorts.length,
        domConnections: domConns.length,
        processedOps: this.session.processedCount(),
        stagedOps: this.session.stagedCount(),
      },
    };
  }
}

/* ---------------- 选择器转义辅助 ---------------- */

function cssId(id) {
  // 我们生成 / 约定的 id 均为安全 token；这里兜底处理特殊字符
  return String(id).replace(/([^A-Za-z0-9_-])/g, '\\$1');
}

function cssClass(token) {
  return cssId(token);
}

function cssAttr(value) {
  return String(value).replace(/"/g, '\\"');
}

export default DrawflowCollab;
