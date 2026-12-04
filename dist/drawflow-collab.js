/*! Drawflow 协同编辑适配层（无服务端 / 传输无关）— 从 src/collab.js 构建，请勿手改产物 */
var DrawflowCollab = (() => {
  var __defProp = Object.defineProperty;
  var __getOwnPropDesc = Object.getOwnPropertyDescriptor;
  var __getOwnPropNames = Object.getOwnPropertyNames;
  var __hasOwnProp = Object.prototype.hasOwnProperty;
  var __export = (target, all) => {
    for (var name in all)
      __defProp(target, name, { get: all[name], enumerable: true });
  };
  var __copyProps = (to, from, except, desc) => {
    if (from && typeof from === "object" || typeof from === "function") {
      for (let key of __getOwnPropNames(from))
        if (!__hasOwnProp.call(to, key) && key !== except)
          __defProp(to, key, { get: () => from[key], enumerable: !(desc = __getOwnPropDesc(from, key)) || desc.enumerable });
    }
    return to;
  };
  var __toCommonJS = (mod) => __copyProps(__defProp({}, "__esModule", { value: true }), mod);

  // src/collab.js
  var collab_exports = {};
  __export(collab_exports, {
    COLLAB_CODE: () => COLLAB_CODE,
    COLLAB_FORMAT: () => COLLAB_FORMAT,
    CollabSession: () => CollabSession,
    DrawflowCollab: () => DrawflowCollab,
    OP_TYPE: () => OP_TYPE,
    default: () => collab_default,
    edgeKeyOf: () => edgeKeyOf,
    moveRank: () => moveRank,
    rankGreater: () => rankGreater,
    uid: () => uid
  });
  var COLLAB_FORMAT = "drawflow-collab-snapshot/1";
  var OP_TYPE = Object.freeze({
    NODE_ADD: "node.add",
    NODE_MOVE: "node.move",
    NODE_REMOVE: "node.remove",
    PORT_ADD: "port.add",
    PORT_REMOVE: "port.remove",
    CONN_ADD: "conn.add",
    CONN_REMOVE: "conn.remove"
  });
  var COLLAB_CODE = Object.freeze({
    APPLIED: "applied",
    DUPLICATE: "duplicate",
    STAGED: "staged",
    INVALID: "invalid",
    // 并发“删端口 + 加连线”：删除获胜，连线因端点已墓碑被拒绝
    ENDPOINT_DELETED: "endpoint-deleted",
    PORT_ID_CONFLICT: "port-id-conflict",
    NODE_TOMBSTONED: "node-tombstoned",
    // 本地撤销被公开冲突规则拒绝
    UNDO_NOTHING: "nothing-to-undo",
    UNDO_BLOCKED_REMOTE_DEPENDENCY: "undo-blocked-remote-dependency",
    UNDO_INVERSE_REJECTED: "undo-inverse-rejected"
  });
  var VALID_TYPES = new Set(Object.values(OP_TYPE));
  function uid(prefix = "op") {
    const rand = typeof globalThis !== "undefined" && globalThis.crypto && typeof globalThis.crypto.randomUUID === "function" ? globalThis.crypto.randomUUID().replace(/-/g, "") : `${Date.now().toString(36)}${Math.random().toString(36).slice(2, 12)}`;
    return `${prefix}_${rand}`;
  }
  function clone(value) {
    return value === void 0 ? void 0 : JSON.parse(JSON.stringify(value));
  }
  function asInt(value, fallback = 0) {
    const n = Number(value);
    return Number.isFinite(n) ? n : fallback;
  }
  function isPortToken(id) {
    return typeof id === "string" && /^[A-Za-z][A-Za-z0-9_-]*$/.test(id);
  }
  function moveRank(op) {
    return [asInt(op.actorSeq), String(op.actorId)];
  }
  function rankGreater(a, b) {
    if (a[0] !== b[0]) return a[0] > b[0];
    return a[1] > b[1];
  }
  function edgeKeyOf(outPort, inPort) {
    return `conn:${outPort}>${inPort}`;
  }
  var CollabSession = class {
    constructor(options = {}) {
      this.actorId = String(options.actorId || uid("actor"));
      this.roomId = options.roomId || "default-room";
      this.localSeq = asInt(options.localSeq, 0);
      this.ops = /* @__PURE__ */ new Map();
      this.processed = /* @__PURE__ */ new Set();
      this.staged = /* @__PURE__ */ new Map();
      this.graph = {
        nodes: /* @__PURE__ */ new Map(),
        // nodeId -> NodeRecord
        ports: /* @__PURE__ */ new Map(),
        // portId -> PortRecord
        conns: /* @__PURE__ */ new Map()
        // edgeKey -> ConnectionRecord
      };
      this.tombstones = {
        nodes: /* @__PURE__ */ new Map(),
        // nodeId -> Tombstone
        ports: /* @__PURE__ */ new Map(),
        // portId -> Tombstone
        conns: /* @__PURE__ */ new Map()
        // edgeKey -> Tombstone
      };
      this.moveGovernor = /* @__PURE__ */ new Map();
      this.nodeTip = /* @__PURE__ */ new Map();
      this.portTip = /* @__PURE__ */ new Map();
      this.connTip = /* @__PURE__ */ new Map();
      this.tipOpId = null;
      this.localHistory = [];
      this._listeners = /* @__PURE__ */ new Map();
    }
    /* ---------------- 轻量事件 ---------------- */
    on(event, handler) {
      if (!this._listeners.has(event)) this._listeners.set(event, /* @__PURE__ */ new Set());
      this._listeners.get(event).add(handler);
      return () => {
        var _a;
        return (_a = this._listeners.get(event)) == null ? void 0 : _a.delete(handler);
      };
    }
    emit(event, payload) {
      const set = this._listeners.get(event);
      if (!set) return;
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
        connections: Array.from(this.graph.conns.values()).map(clone)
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
      const seen = /* @__PURE__ */ new Set();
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
        return { status: COLLAB_CODE.INVALID, reason: "malformed-op", op: rawOp };
      }
      if (this.ops.has(op.opId)) {
        return { status: COLLAB_CODE.DUPLICATE, opId: op.opId, type: op.type };
      }
      this.ops.set(op.opId, op);
      const missingDeps = (op.deps || []).filter((d) => !this.processed.has(d));
      if (missingDeps.length > 0) {
        this.staged.set(op.opId, op);
        this.emit("staged", { op, missing: missingDeps });
        return { status: COLLAB_CODE.STAGED, op, missing: missingDeps };
      }
      const first = this._reduceReady(op, "remote");
      if (first.waitFor) {
        this.staged.set(op.opId, op);
        this.emit("staged", { op, missing: first.waitFor, reason: "missing-entity" });
        return { status: COLLAB_CODE.STAGED, op, missing: first.waitFor, reason: "missing-entity" };
      }
      this._commitApplied(op, first);
      const drained = [];
      let progress = true;
      while (progress) {
        progress = false;
        for (const [id, stagedOp] of Array.from(this.staged.entries())) {
          const depMissing = (stagedOp.deps || []).filter((d) => !this.processed.has(d));
          if (depMissing.length > 0) continue;
          const r = this._reduceReady(stagedOp, "remote");
          if (r.waitFor) continue;
          this.staged.delete(id);
          this._commitApplied(stagedOp, r);
          drained.push({ op: stagedOp, effects: r.effects || [] });
          progress = true;
          break;
        }
      }
      return { status: COLLAB_CODE.APPLIED, op, effects: first.effects, result: first, drained };
    }
    /** 归约成功后的统一提交：去重集合、因果尖端、效果事件（适配器据此渲染） */
    _commitApplied(op, reduced, origin = "remote") {
      this.processed.add(op.opId);
      this.tipOpId = op.opId;
      this.emit("applied", { op, effects: reduced.effects || [], origin });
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
        throw new Error(`[Collab] invalid local op type: ${body == null ? void 0 : body.type}`);
      }
      const recordHistory = options.recordHistory !== false;
      const beforePos = this._captureMoveBefore(body);
      const removeSnapshot = this._captureRemoveBefore(body);
      const opId = body.opId || uid("op");
      const actorSeq = ++this.localSeq;
      const deps = Array.isArray(body.deps) ? Array.from(new Set(body.deps.filter(Boolean))) : this.currentDeps(this._tipHints(body));
      const op = { ...body, opId, actorId: this.actorId, actorSeq, deps };
      this.ops.set(op.opId, op);
      const reduced = this._reduceReady(op, "local");
      if (reduced.waitFor) {
        this.staged.set(op.opId, op);
        return { status: COLLAB_CODE.STAGED, op, missing: reduced.waitFor };
      }
      this._commitApplied(op, reduced, "local");
      if (recordHistory) {
        this.localHistory.push({
          opId: op.opId,
          type: op.type,
          op,
          beforePos,
          removeSnapshot,
          at: Date.now()
        });
      }
      this.emit("local-op", op);
      return { status: COLLAB_CODE.APPLIED, op, effects: reduced.effects };
    }
    /** 本地撤销：只撤回当前 actor 自己的最后一笔逻辑操作（见 docs/collab-api.md 冲突规则） */
    undoLocal() {
      const entry = this.localHistory[this.localHistory.length - 1];
      if (!entry) {
        return {
          ok: false,
          code: COLLAB_CODE.UNDO_NOTHING,
          reason: "\u5F53\u524D\u7528\u6237\u6CA1\u6709\u53EF\u64A4\u9500\u7684\u672C\u5730\u903B\u8F91\u64CD\u4F5C"
        };
      }
      const blockers = this.findRemoteDependents(entry.op);
      if (blockers.length > 0) {
        return {
          ok: false,
          code: COLLAB_CODE.UNDO_BLOCKED_REMOTE_DEPENDENCY,
          reason: "\u8BE5\u64CD\u4F5C\u521B\u5EFA\u7684\u8282\u70B9/\u7AEF\u53E3\u5DF2\u88AB\u5176\u4ED6\u53C2\u4E0E\u8005\u7684\u5DF2\u5E94\u7528\u64CD\u4F5C\u4F9D\u8D56\uFF08\u5982\u8FDE\u7EBF\u767B\u8BB0\uFF09\uFF1B\u6309\u516C\u5F00\u51B2\u7A81\u89C4\u5219\u62D2\u7EDD\u64A4\u9500\uFF0C\u4EE5\u907F\u514D\u7559\u4E0B\u60AC\u6302\u8FDE\u63A5\u3002",
          opId: entry.opId,
          type: entry.type,
          blocking: blockers
        };
      }
      const inverseBodies = this.buildInverseBatch(entry);
      this.localHistory.pop();
      const inverseOps = [];
      let rejectedEffect = null;
      try {
        for (const body of inverseBodies) {
          const r = this.submitLocal(body, { recordHistory: false });
          inverseOps.push(r.op);
          const rejected = (r.effects || []).find((e) => e.kind === "conn.rejected" || e.kind === "node.move-rejected");
          if (rejected && !rejectedEffect) rejectedEffect = rejected;
        }
      } catch (err) {
        return { ok: false, code: COLLAB_CODE.UNDO_INVERSE_REJECTED, reason: String((err == null ? void 0 : err.message) || err), opId: entry.opId };
      }
      if (rejectedEffect) {
        return {
          ok: false,
          code: COLLAB_CODE.UNDO_INVERSE_REJECTED,
          reason: `\u53CD\u5411\u64CD\u4F5C\u88AB\u51B2\u7A81\u89C4\u5219\u62D2\u7EDD\uFF1A${rejectedEffect.reason || rejectedEffect.kind}`,
          undoneOpId: entry.opId,
          inverseOp: inverseOps[0],
          inverseOps,
          effect: rejectedEffect
        };
      }
      return { ok: true, undoneOpId: entry.opId, inverseOp: inverseOps[0], inverseOps };
    }
    /**
     * 公开冲突规则：查找“远端（其他 actor）已应用且当前仍存活”的、
     * 依赖某本地操作所创建实体的结构引用。
     */
    findRemoteDependents(op) {
      var _a, _b, _c, _d;
      const blockers = [];
      const actorOf = (opId) => {
        var _a2;
        return ((_a2 = this.ops.get(opId)) == null ? void 0 : _a2.actorId) || null;
      };
      const isRemote = (opId) => {
        const a = actorOf(opId);
        return a && a !== this.actorId;
      };
      const pushBlocker = (b) => blockers.push(b);
      if (op.type === OP_TYPE.NODE_ADD) {
        const nodeId = (_b = (_a = op.node) == null ? void 0 : _a.id) != null ? _b : op.nodeId;
        if (!nodeId) return blockers;
        for (const conn of this.graph.conns.values()) {
          if (conn.outNode === nodeId || conn.inNode === nodeId) {
            if (isRemote(conn.createdBy)) {
              pushBlocker({ kind: "connection", id: conn.id, opId: conn.createdBy, actorId: actorOf(conn.createdBy), detail: { outPort: conn.outPort, inPort: conn.inPort } });
            }
          }
        }
        const node = this.graph.nodes.get(nodeId);
        if (node) {
          for (const pid of [...node.inputs, ...node.outputs]) {
            const port = this.graph.ports.get(pid);
            if (port && isRemote(port.createdBy)) {
              pushBlocker({ kind: "port", id: pid, opId: port.createdBy, actorId: actorOf(port.createdBy) });
            }
          }
        }
      } else if (op.type === OP_TYPE.PORT_ADD) {
        const pid = (_d = op.portId) != null ? _d : (_c = op.port) == null ? void 0 : _c.id;
        for (const conn of this.graph.conns.values()) {
          if (conn.outPort === pid || conn.inPort === pid) {
            if (isRemote(conn.createdBy)) {
              pushBlocker({ kind: "connection", id: conn.id, opId: conn.createdBy, actorId: actorOf(conn.createdBy) });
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
        exportedAt: (/* @__PURE__ */ new Date()).toISOString(),
        localSeq: this.localSeq,
        graph: {
          nodes: Array.from(this.graph.nodes.values()).map(clone),
          ports: Array.from(this.graph.ports.values()).map(clone),
          connections: Array.from(this.graph.conns.values()).map(clone)
        },
        tombstones: {
          nodes: Array.from(this.tombstones.nodes.values()).map(clone),
          ports: Array.from(this.tombstones.ports.values()).map(clone),
          connections: Array.from(this.tombstones.conns.values()).map(clone)
        },
        ops: Array.from(this.ops.values()).map(clone),
        processed: Array.from(this.processed)
      };
    }
    /**
     * 重新导入快照。恢复规范图、墓碑、操作日志与去重集合；
     * 导入后再投递快照内的任何 opId 都按重复消息安全忽略。
     * 保留当前 session 的 actorId（同一页面里每个编辑器是不同参与者）。
     */
    loadSnapshot(bundle) {
      var _a, _b, _c, _d, _e, _f;
      if (!bundle || bundle.format !== COLLAB_FORMAT) {
        throw new Error(`[Collab] \u975E\u6CD5\u534F\u540C\u5FEB\u7167\uFF1Aformat \u5E94\u4E3A ${COLLAB_FORMAT}`);
      }
      this.ops = new Map((bundle.ops || []).map((op) => [op.opId, op]));
      this.processed = new Set(bundle.processed && bundle.processed.length ? bundle.processed : (bundle.ops || []).map((op) => op.opId));
      this.staged = /* @__PURE__ */ new Map();
      this.graph = { nodes: /* @__PURE__ */ new Map(), ports: /* @__PURE__ */ new Map(), conns: /* @__PURE__ */ new Map() };
      for (const n of ((_a = bundle.graph) == null ? void 0 : _a.nodes) || []) this.graph.nodes.set(n.id, n);
      for (const p of ((_b = bundle.graph) == null ? void 0 : _b.ports) || []) this.graph.ports.set(p.id, p);
      for (const c of ((_c = bundle.graph) == null ? void 0 : _c.connections) || []) this.graph.conns.set(c.id, c);
      this.tombstones = { nodes: /* @__PURE__ */ new Map(), ports: /* @__PURE__ */ new Map(), conns: /* @__PURE__ */ new Map() };
      for (const t of ((_d = bundle.tombstones) == null ? void 0 : _d.nodes) || []) this.tombstones.nodes.set(t.id, t);
      for (const t of ((_e = bundle.tombstones) == null ? void 0 : _e.ports) || []) this.tombstones.ports.set(t.id, t);
      for (const t of ((_f = bundle.tombstones) == null ? void 0 : _f.connections) || []) this.tombstones.conns.set(t.id, t);
      let maxSeq = asInt(bundle.localSeq, 0);
      for (const op of this.ops.values()) {
        if (op.actorId === this.actorId) maxSeq = Math.max(maxSeq, asInt(op.actorSeq, 0));
      }
      this.localSeq = maxSeq;
      this.moveGovernor = /* @__PURE__ */ new Map();
      this.nodeTip = /* @__PURE__ */ new Map();
      this.portTip = /* @__PURE__ */ new Map();
      this.connTip = /* @__PURE__ */ new Map();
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
      this.emit("snapshot-loaded", { snapshot: bundle });
      return { ok: true, nodeCount: this.graph.nodes.size, portCount: this.graph.ports.size, connCount: this.graph.conns.size, opCount: this.ops.size };
    }
    /* ================= 内部：归一化 ================= */
    normalizeIncoming(raw) {
      if (!raw || typeof raw !== "object") return null;
      const op = {
        opId: raw.opId,
        actorId: raw.actorId,
        actorSeq: asInt(raw.actorSeq, NaN),
        deps: Array.isArray(raw.deps) ? raw.deps.map(String) : [],
        type: raw.type
      };
      if (typeof op.opId !== "string" || !op.opId) return null;
      if (typeof op.actorId !== "string" || !op.actorId) return null;
      if (!Number.isInteger(op.actorSeq)) return null;
      if (!VALID_TYPES.has(op.type)) return null;
      for (const key of Object.keys(raw)) {
        if (!["opId", "actorId", "actorSeq", "deps", "type"].includes(key)) op[key] = raw[key];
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
      var _a, _b;
      if (body.type === OP_TYPE.NODE_REMOVE) {
        const node = this.graph.nodes.get(body.nodeId);
        if (!node) return null;
        const ports = [
          ...node.inputs.map((id) => this.graph.ports.get(id)).filter(Boolean).map(clone),
          ...node.outputs.map((id) => this.graph.ports.get(id)).filter(Boolean).map(clone)
        ];
        const conns = Array.from(this.graph.conns.values()).filter((c) => c.outNode === node.id || c.inNode === node.id).map(clone);
        return { kind: "node", node: clone(node), ports, conns };
      }
      if (body.type === OP_TYPE.PORT_REMOVE) {
        const portId = (_b = body.portId) != null ? _b : (_a = body.port) == null ? void 0 : _a.id;
        const port = this.graph.ports.get(portId);
        if (!port) return null;
        const conns = Array.from(this.graph.conns.values()).filter((c) => c.outPort === portId || c.inPort === portId).map(clone);
        return { kind: "port", port: clone(port), conns };
      }
      if (body.type === OP_TYPE.CONN_REMOVE) {
        const cid = body.connId || (body.outPort && body.inPort ? edgeKeyOf(body.outPort, body.inPort) : null);
        const conn = cid ? this.graph.conns.get(cid) : null;
        return conn ? { kind: "conn", conn: clone(conn) } : null;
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
          return { effects: [{ kind: "noop", reason: "unknown-type" }] };
      }
    }
    _portSpecId(spec) {
      var _a, _b;
      if (spec == null) return null;
      if (typeof spec === "string") return spec;
      return (_b = (_a = spec.id) != null ? _a : spec.portId) != null ? _b : null;
    }
    _addPortRecord(op, nodeId, kind, spec) {
      const id = this._portSpecId(spec);
      if (!id || typeof id !== "string") return null;
      if (this.graph.ports.has(id)) return this.graph.ports.get(id);
      if (this.tombstones.ports.has(id)) this.tombstones.ports.delete(id);
      const port = {
        id,
        nodeId,
        kind: kind === "in" ? "in" : "out",
        label: typeof spec === "object" && (spec == null ? void 0 : spec.label) ? String(spec.label) : "",
        createdBy: op.opId
      };
      this.graph.ports.set(id, port);
      this.portTip.set(id, op.opId);
      return port;
    }
    _reduceNodeAdd(op) {
      var _a, _b, _c, _d;
      const n = op.node || {};
      const id = (_a = n.id) != null ? _a : op.nodeId;
      if (!id) return { effects: [{ kind: "reject", code: COLLAB_CODE.INVALID, reason: "node.add \u7F3A\u5C11 node.id" }] };
      const existing = this.graph.nodes.get(id);
      if (existing) {
        return { effects: [{ kind: "noop", reason: "node-exists", nodeId: id }] };
      }
      if (this.tombstones.nodes.has(id)) this.tombstones.nodes.delete(id);
      const node = {
        id,
        name: n.name || "node",
        html: (_b = n.html) != null ? _b : "",
        data: clone(n.data) || {},
        cls: (_d = (_c = n.class) != null ? _c : n.cls) != null ? _d : "",
        pos_x: asInt(n.pos_x, 0),
        pos_y: asInt(n.pos_y, 0),
        inputs: [],
        outputs: [],
        createdBy: op.opId,
        movedBy: null
      };
      this.graph.nodes.set(id, node);
      this.nodeTip.set(id, op.opId);
      const effects = [{ kind: "node.add", node: clone(node) }];
      for (const spec of n.inputs || []) {
        const port = this._addPortRecord(op, id, "in", spec);
        if (port && !node.inputs.includes(port.id)) {
          node.inputs.push(port.id);
          effects.push({ kind: "port.add", port: clone(port) });
        }
      }
      for (const spec of n.outputs || []) {
        const port = this._addPortRecord(op, id, "out", spec);
        if (port && !node.outputs.includes(port.id)) {
          node.outputs.push(port.id);
          effects.push({ kind: "port.add", port: clone(port) });
        }
      }
      return { effects };
    }
    _reduceNodeMove(op) {
      const nodeId = op.nodeId;
      const node = this.graph.nodes.get(nodeId);
      if (!node) {
        if (this.tombstones.nodes.has(nodeId)) {
          return { effects: [{ kind: "node.move-rejected", nodeId, code: COLLAB_CODE.NODE_TOMBSTONED, reason: "\u8282\u70B9\u5DF2\u5220\u9664" }] };
        }
        return { waitFor: [`node:${nodeId}`] };
      }
      const nextPos = { pos_x: asInt(op.pos_x, node.pos_x), pos_y: asInt(op.pos_y, node.pos_y) };
      const governor = this.moveGovernor.get(nodeId);
      let shouldApply = true;
      let conflict = null;
      if (governor) {
        const causalAfter = this.isCausalAncestor(governor.opId, op) || op.actorId === governor.actorId && asInt(op.actorSeq) > asInt(governor.actorSeq);
        if (!causalAfter) {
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
              kind: "node.move-conflict",
              nodeId,
              pos_x: node.pos_x,
              pos_y: node.pos_y,
              opId: op.opId,
              ...conflict,
              reason: "concurrent-move-loser"
            }
          ]
        };
      }
      node.pos_x = nextPos.pos_x;
      node.pos_y = nextPos.pos_y;
      node.movedBy = op.opId;
      this.moveGovernor.set(nodeId, { opId: op.opId, actorId: op.actorId, actorSeq: asInt(op.actorSeq), pos_x: node.pos_x, pos_y: node.pos_y });
      this.nodeTip.set(nodeId, op.opId);
      return {
        effects: [
          { kind: "node.move", nodeId, pos_x: node.pos_x, pos_y: node.pos_y, opId: op.opId, actorId: op.actorId, actorSeq: asInt(op.actorSeq) }
        ]
      };
    }
    /** 删除一个端口并级联删除其所有连线；返回产生的 effects（顺序：先边后端口） */
    _cascadeRemovePort(op, portId) {
      const port = this.graph.ports.get(portId);
      const effects = [];
      const incident = Array.from(this.graph.conns.values()).filter((c) => c.outPort === portId || c.inPort === portId);
      for (const conn of incident) {
        this.graph.conns.delete(conn.id);
        this._recordTombstone("conns", conn.id, op);
        this.connTip.set(conn.id, op.opId);
        effects.push({ kind: "conn.remove", conn: clone(conn), cascade: true });
      }
      if (port) {
        this.graph.ports.delete(portId);
        const node = this.graph.nodes.get(port.nodeId);
        if (node) {
          node.inputs = node.inputs.filter((id) => id !== portId);
          node.outputs = node.outputs.filter((id) => id !== portId);
        }
        this._recordTombstone("ports", portId, op);
        effects.push({ kind: "port.remove", portId, nodeId: port.nodeId, portKind: port.kind, cascade: true });
      } else if (this.tombstones.ports.has(portId)) {
      }
      return effects;
    }
    _reducePortAdd(op) {
      var _a, _b, _c, _d, _e, _f, _g;
      const portId = (_b = op.portId) != null ? _b : (_a = op.port) == null ? void 0 : _a.id;
      const nodeId = (_d = op.nodeId) != null ? _d : (_c = op.port) == null ? void 0 : _c.nodeId;
      const kind = (_g = (_f = op.kind) != null ? _f : (_e = op.port) == null ? void 0 : _e.kind) != null ? _g : "in";
      if (!portId || !nodeId) return { effects: [{ kind: "reject", code: COLLAB_CODE.INVALID, reason: "port.add \u7F3A\u5C11 nodeId/portId" }] };
      const node = this.graph.nodes.get(nodeId);
      if (!node) {
        if (this.tombstones.nodes.has(nodeId)) {
          return { effects: [{ kind: "port.rejected", portId, code: COLLAB_CODE.NODE_TOMBSTONED, reason: "\u8282\u70B9\u5DF2\u5220\u9664" }] };
        }
        return { waitFor: [`node:${nodeId}`] };
      }
      const existing = this.graph.ports.get(portId);
      if (existing) {
        if (existing.nodeId === nodeId && existing.kind === (kind === "out" ? "out" : "in")) {
          return { effects: [{ kind: "noop", reason: "port-exists", portId }] };
        }
        return { effects: [{ kind: "port.rejected", portId, code: COLLAB_CODE.PORT_ID_CONFLICT, reason: "\u7AEF\u53E3\u8EAB\u4EFD\u5DF2\u5C5E\u4E8E\u5176\u4ED6\u8282\u70B9/\u65B9\u5411" }] };
      }
      const port = this._addPortRecord(op, nodeId, kind, { id: portId, label: op.label });
      const bucket = port.kind === "in" ? node.inputs : node.outputs;
      if (!bucket.includes(portId)) bucket.push(portId);
      return { effects: [{ kind: "port.add", port: clone(port) }] };
    }
    _reducePortRemove(op) {
      var _a, _b;
      const portId = (_b = op.portId) != null ? _b : (_a = op.port) == null ? void 0 : _a.id;
      if (!portId) return { effects: [{ kind: "reject", code: COLLAB_CODE.INVALID, reason: "port.remove \u7F3A\u5C11 portId" }] };
      if (!this.graph.ports.has(portId)) {
        if (this.tombstones.ports.has(portId)) return { effects: [{ kind: "noop", reason: "port-already-removed", portId }] };
        return { waitFor: [`port:${portId}`] };
      }
      return { effects: this._cascadeRemovePort(op, portId) };
    }
    _reduceNodeRemove(op) {
      var _a, _b;
      const nodeId = (_b = op.nodeId) != null ? _b : (_a = op.node) == null ? void 0 : _a.id;
      if (!nodeId) return { effects: [{ kind: "reject", code: COLLAB_CODE.INVALID, reason: "node.remove \u7F3A\u5C11 nodeId" }] };
      const node = this.graph.nodes.get(nodeId);
      if (!node) {
        if (this.tombstones.nodes.has(nodeId)) return { effects: [{ kind: "noop", reason: "node-already-removed", nodeId }] };
        return { waitFor: [`node:${nodeId}`] };
      }
      const effects = [];
      const portIds = [...node.inputs, ...node.outputs];
      for (const pid of portIds) effects.push(...this._cascadeRemovePort(op, pid));
      this.graph.nodes.delete(nodeId);
      this.moveGovernor.delete(nodeId);
      this._recordTombstone("nodes", nodeId, op);
      effects.push({ kind: "node.remove", nodeId, cascade: true });
      return { effects };
    }
    _resolveConnEndpoints(op) {
      const outPort = op.outPort;
      const inPort = op.inPort;
      const out = this.graph.ports.get(outPort) || null;
      const input = this.graph.ports.get(inPort) || null;
      const outNodeId = op.outNode || (out == null ? void 0 : out.nodeId);
      const inNodeId = op.inNode || (input == null ? void 0 : input.nodeId);
      return { outPort, inPort, out, input, outNodeId, inNodeId };
    }
    _reduceConnAdd(op) {
      const { outPort, inPort, out, input, outNodeId, inNodeId } = this._resolveConnEndpoints(op);
      if (!outPort || !inPort) {
        return { effects: [{ kind: "conn.rejected", code: COLLAB_CODE.INVALID, reason: "conn.add \u7F3A\u5C11\u4E24\u7AEF\u7AEF\u53E3\u8EAB\u4EFD" }] };
      }
      const outDead = this.tombstones.ports.has(outPort) || outNodeId && this.tombstones.nodes.has(outNodeId);
      const inDead = this.tombstones.ports.has(inPort) || inNodeId && this.tombstones.nodes.has(inNodeId);
      if (outDead || inDead) {
        const reason = outDead ? `\u8F93\u51FA\u7AEF\u53E3 ${outPort} \u5DF2\u88AB\u5220\u9664\uFF08\u5220\u9664\u83B7\u80DC\uFF09` : `\u8F93\u5165\u7AEF\u53E3 ${inPort} \u5DF2\u88AB\u5220\u9664\uFF08\u5220\u9664\u83B7\u80DC\uFF09`;
        return {
          effects: [
            { kind: "conn.rejected", code: COLLAB_CODE.ENDPOINT_DELETED, reason, outPort, inPort, outNode: outNodeId, inNode: inNodeId }
          ]
        };
      }
      if (!out || !input) {
        const wait = [];
        if (!out) wait.push(`port:${outPort}`);
        if (!input) wait.push(`port:${inPort}`);
        return { waitFor: wait };
      }
      if (out.kind !== "out") {
        return { effects: [{ kind: "conn.rejected", code: COLLAB_CODE.INVALID, reason: `${outPort} \u4E0D\u662F\u8F93\u51FA\u7AEF\u53E3` }] };
      }
      if (input.kind !== "in") {
        return { effects: [{ kind: "conn.rejected", code: COLLAB_CODE.INVALID, reason: `${inPort} \u4E0D\u662F\u8F93\u5165\u7AEF\u53E3` }] };
      }
      const edgeKey = edgeKeyOf(outPort, inPort);
      const cid = op.connId || edgeKey;
      const existing = this.graph.conns.get(cid) || Array.from(this.graph.conns.values()).find((c) => c.edgeKey === edgeKey);
      if (existing) return { effects: [{ kind: "noop", reason: "connection-exists", connId: existing.id }] };
      if (this.tombstones.conns.has(cid)) this.tombstones.conns.delete(cid);
      if (this.tombstones.conns.has(edgeKey)) this.tombstones.conns.delete(edgeKey);
      const conn = {
        id: cid,
        edgeKey,
        connId: cid,
        outNode: out.nodeId,
        outPort,
        inNode: input.nodeId,
        inPort,
        createdBy: op.opId
      };
      this.graph.conns.set(cid, conn);
      this.connTip.set(cid, op.opId);
      return { effects: [{ kind: "conn.add", conn: clone(conn) }] };
    }
    _reduceConnRemove(op) {
      const edgeKey = op.outPort && op.inPort ? edgeKeyOf(op.outPort, op.inPort) : null;
      const cid = op.connId || edgeKey;
      if (!cid) return { effects: [{ kind: "reject", code: COLLAB_CODE.INVALID, reason: "conn.remove \u7F3A\u5C11 connId \u6216\u4E24\u7AEF\u7AEF\u53E3" }] };
      let conn = this.graph.conns.get(cid);
      if (!conn && edgeKey) conn = Array.from(this.graph.conns.values()).find((c) => c.edgeKey === edgeKey);
      if (!conn) {
        if (this.tombstones.conns.has(cid) || edgeKey && this.tombstones.conns.has(edgeKey)) {
          return { effects: [{ kind: "noop", reason: "conn-already-removed", connId: cid }] };
        }
        return { waitFor: [`conn:${cid}`] };
      }
      this.graph.conns.delete(conn.id);
      this._recordTombstone("conns", conn.id, op);
      if (conn.edgeKey && conn.edgeKey !== conn.id) this._recordTombstone("conns", conn.edgeKey, op);
      this.connTip.set(conn.id, op.opId);
      return { effects: [{ kind: "conn.remove", conn: clone(conn) }] };
    }
    /* ================= 内部：撤销反向操作构造 ================= */
    /** 撤销反向操作批：删除类操作可能需要“重建实体 + 重建级联连线”多笔补偿 */
    buildInverseBatch(entry) {
      const op = entry.op;
      const snap = entry.removeSnapshot;
      if (op.type === OP_TYPE.NODE_REMOVE && (snap == null ? void 0 : snap.kind) === "node") {
        const n = snap.node;
        const bodies = [{
          type: OP_TYPE.NODE_ADD,
          node: {
            id: n.id,
            name: n.name,
            html: n.html,
            data: n.data,
            class: n.cls,
            pos_x: n.pos_x,
            pos_y: n.pos_y,
            inputs: snap.ports.filter((p) => p.kind === "in").map((p) => ({ id: p.id })),
            outputs: snap.ports.filter((p) => p.kind === "out").map((p) => ({ id: p.id }))
          },
          deps: [op.opId]
        }];
        for (const c of snap.conns) {
          bodies.push({
            type: OP_TYPE.CONN_ADD,
            connId: c.id,
            outNode: c.outNode,
            outPort: c.outPort,
            inNode: c.inNode,
            inPort: c.inPort,
            deps: [op.opId]
          });
        }
        return bodies;
      }
      if (op.type === OP_TYPE.PORT_REMOVE && (snap == null ? void 0 : snap.kind) === "port") {
        const p = snap.port;
        const bodies = [{
          type: OP_TYPE.PORT_ADD,
          nodeId: p.nodeId,
          kind: p.kind,
          portId: p.id,
          label: p.label,
          deps: [op.opId]
        }];
        for (const c of snap.conns) {
          bodies.push({
            type: OP_TYPE.CONN_ADD,
            connId: c.id,
            outNode: c.outNode,
            outPort: c.outPort,
            inNode: c.inNode,
            inPort: c.inPort,
            deps: [op.opId]
          });
        }
        return bodies;
      }
      if (op.type === OP_TYPE.CONN_REMOVE && (snap == null ? void 0 : snap.kind) === "conn") {
        const c = snap.conn;
        return [{
          type: OP_TYPE.CONN_ADD,
          connId: c.id,
          outNode: c.outNode,
          outPort: c.outPort,
          inNode: c.inNode,
          inPort: c.inPort,
          deps: [op.opId]
        }];
      }
      return [this.buildInverse(entry)];
    }
    buildInverse(entry) {
      var _a, _b, _c, _d, _e, _f;
      const op = entry.op;
      switch (op.type) {
        case OP_TYPE.NODE_ADD:
          return { type: OP_TYPE.NODE_REMOVE, nodeId: (_b = (_a = op.node) == null ? void 0 : _a.id) != null ? _b : op.nodeId, deps: [op.opId] };
        case OP_TYPE.PORT_ADD:
          return { type: OP_TYPE.PORT_REMOVE, nodeId: op.nodeId, portId: (_d = op.portId) != null ? _d : (_c = op.port) == null ? void 0 : _c.id, kind: op.kind, deps: [op.opId] };
        case OP_TYPE.CONN_ADD: {
          const c = this.graph.conns.get(op.connId || edgeKeyOf(op.outPort, op.inPort)) || {
            outNode: op.outNode,
            outPort: op.outPort,
            inNode: op.inNode,
            inPort: op.inPort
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
          return { type: OP_TYPE.PORT_ADD, nodeId: op.nodeId, portId: (_f = op.portId) != null ? _f : (_e = op.port) == null ? void 0 : _e.id, kind: op.kind, deps: [op.opId] };
        case OP_TYPE.NODE_REMOVE: {
          const tomb = this.tombstones.nodes.get(op.nodeId);
          const saved = entry.removedNode || null;
          if (saved) {
            return {
              type: OP_TYPE.NODE_ADD,
              node: {
                id: saved.id,
                name: saved.name,
                html: saved.html,
                data: saved.data,
                class: saved.cls,
                pos_x: saved.pos_x,
                pos_y: saved.pos_y,
                inputs: saved.inputs.map((id) => ({ id })),
                outputs: saved.outputs.map((id) => ({ id }))
              },
              deps: [op.opId]
            };
          }
          return { type: OP_TYPE.NODE_ADD, node: { id: op.nodeId, pos_x: 0, pos_y: 0 }, deps: [op.opId] };
        }
        default:
          throw new Error(`[Collab] \u4E0D\u652F\u6301\u64A4\u9500\u7684\u64CD\u4F5C\u7C7B\u578B: ${op.type}`);
      }
    }
  };
  var DrawflowCollab = class {
    /**
     * @param {object} df 已 start() 的 Drawflow 实例
     * @param {object} [options]
     * @param {string} [options.actorId] 本编辑器参与者稳定 id
     * @param {string} [options.roomId] 协同房间 id
     * @param {CollabSession} [options.session] 复用外部 session（测试 / 多适配器）
     */
    constructor(df, options = {}) {
      if (!df || typeof df !== "object") throw new Error("[DrawflowCollab] \u9700\u8981\u4E00\u4E2A Drawflow \u5B9E\u4F8B");
      this.df = df;
      this.session = options.session || new CollabSession({ actorId: options.actorId || uid("actor"), roomId: options.roomId });
      this.actorId = this.session.actorId;
      this.localOpHandlers = /* @__PURE__ */ new Set();
      this._applyingDepth = 0;
      this._bound = [];
      this._gestureCleanup = [];
      this._pendingConnRemovals = [];
      this._pendingNodeRemovals = [];
      this._connFlushScheduled = false;
      this._bindDrawflowEvents();
      this.session.on("applied", ({ op, effects }) => {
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
      if (typeof handler !== "function") throw new TypeError("[DrawflowCollab] onLocalOperation \u9700\u8981\u51FD\u6570");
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
      var _a, _b;
      const id = spec.id || uid("node");
      const node = {
        id,
        name: spec.name || "node",
        html: (_b = spec.html) != null ? _b : `<div>${(_a = spec.title) != null ? _a : spec.name || "Node"}</div>`,
        data: spec.data || {},
        class: spec.class || spec.className || "",
        pos_x: asInt(spec.pos_x, 0),
        pos_y: asInt(spec.pos_y, 0),
        inputs: (spec.inputs || []).map((p) => typeof p === "string" ? { id: p } : p),
        outputs: (spec.outputs || []).map((p) => typeof p === "string" ? { id: p } : p)
      };
      return this.session.submitLocal({ type: OP_TYPE.NODE_ADD, node });
    }
    removeNode(nodeId) {
      return this.session.submitLocal({ type: OP_TYPE.NODE_REMOVE, nodeId });
    }
    /** 新增端口（稳定 portId；直接成为 Drawflow 端口 class/数据键） */
    addPort(nodeId, kind, portId) {
      const id = portId || uid(kind === "out" ? "pout" : "pin");
      const safeId = isPortToken(id) ? id : uid(kind === "out" ? "pout" : "pin");
      return this.session.submitLocal({ type: OP_TYPE.PORT_ADD, nodeId, kind: kind === "out" ? "out" : "in", portId: safeId });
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
      if (typeof target === "string") {
        return this.session.submitLocal({ type: OP_TYPE.CONN_REMOVE, connId: target });
      }
      return this.session.submitLocal({
        type: OP_TYPE.CONN_REMOVE,
        connId: target.connId || edgeKeyOf(target.outPort, target.inPort),
        outNode: target.outNode,
        outPort: target.outPort,
        inNode: target.inNode,
        inPort: target.inPort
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
        deps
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
      on("nodeMoved", (nodeId) => {
        var _a, _b, _c, _d;
        if (this._applyingDepth > 0) return;
        const dataNode = this._dfNodeData(nodeId);
        const posX = dataNode ? dataNode.pos_x : (_b = (_a = this._nodeDomPos(nodeId)) == null ? void 0 : _a.left) != null ? _b : 0;
        const posY = dataNode ? dataNode.pos_y : (_d = (_c = this._nodeDomPos(nodeId)) == null ? void 0 : _c.top) != null ? _d : 0;
        this.commitLocalMove(String(nodeId), posX, posY);
      });
      on("connectionCreated", (d) => {
        if (this._applyingDepth > 0) return;
        const endpoints = {
          outNode: String(d.output_id),
          outPort: String(d.output_class),
          inNode: String(d.input_id),
          inPort: String(d.input_class)
        };
        const res = this.session.submitLocal({ type: OP_TYPE.CONN_ADD, ...endpoints });
        const rejected = (res.effects || []).some((e) => e.kind === "conn.rejected");
        if (rejected) {
          this._guard(() => df.removeSingleConnection(endpoints.outNode, endpoints.inNode, endpoints.outPort, endpoints.inPort));
        }
      });
      on("connectionRemoved", (d) => {
        if (this._applyingDepth > 0) return;
        this._pendingConnRemovals.push(d);
        if (!this._connFlushScheduled) {
          this._connFlushScheduled = true;
          queueMicrotask(() => this._flushNativeRemovals());
        }
      });
      on("nodeRemoved", (nodeId) => {
        if (this._applyingDepth > 0) return;
        this._pendingNodeRemovals.push(String(nodeId));
        this.session.submitLocal({ type: OP_TYPE.NODE_REMOVE, nodeId: String(nodeId) });
      });
      this.session.on("local-op", (op) => {
        for (const handler of Array.from(this.localOpHandlers)) {
          try {
            handler(op);
          } catch (err) {
            setTimeout(() => {
              throw err;
            }, 0);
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
          inPort: String(d.input_class)
        });
      }
    }
    destroy() {
      var _a, _b;
      for (const { event, handler } of this._bound) (_b = (_a = this.df).removeListener) == null ? void 0 : _b.call(_a, event, handler);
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
        case "node.add":
          this._mountNode(e.node);
          break;
        case "node.move":
          this._applyNodeMove(e);
          break;
        case "node.move-conflict":
        case "node.move-rejected":
        case "conn.rejected":
        case "port.rejected":
        case "noop":
        case "reject":
          break;
        case "node.remove":
          this._removeNodeView(e.nodeId);
          break;
        case "port.add":
          this._mountPort(e.port);
          break;
        case "port.remove":
          this._removePortView(e.portId, e.nodeId);
          break;
        case "conn.add":
          this._mountConnection(e.conn);
          break;
        case "conn.remove":
          this._removeConnectionView(e.conn);
          break;
        default:
          break;
      }
    }
    _moduleName() {
      return this.df.module || "Home";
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
      var _a;
      if (this._nodeEl(node.id) || this._dfNodeData(node.id)) return;
      const tmpId = this.df.addNode(
        node.name || "node",
        0,
        0,
        node.pos_x || 0,
        node.pos_y || 0,
        node.cls || "",
        node.data || {},
        (_a = node.html) != null ? _a : ""
      );
      const data = this._dfData()[tmpId];
      const el = this.df.container.querySelector(`#node-${tmpId}`);
      if (el) el.id = `node-${node.id}`;
      if (data) {
        data.id = node.id;
        this._dfData()[node.id] = data;
        delete this._dfData()[tmpId];
      }
      for (const p of node.inputs || []) {
        const pid = typeof p === "string" ? p : p == null ? void 0 : p.id;
        if (pid) this._mountPort({ id: pid, nodeId: node.id, kind: "in" });
      }
      for (const p of node.outputs || []) {
        const pid = typeof p === "string" ? p : p == null ? void 0 : p.id;
        if (pid) this._mountPort({ id: pid, nodeId: node.id, kind: "out" });
      }
    }
    /** 挂载稳定端口：base class（input/output）+ 稳定 token class，并登记数据键 */
    _mountPort(port) {
      const { id: portId, nodeId, kind } = port;
      const nodeEl = this._nodeEl(nodeId);
      const dataNode = this._dfNodeData(nodeId);
      if (!nodeEl || !dataNode) return;
      const bucketName = kind === "out" ? "outputs" : "inputs";
      const wrap = nodeEl.querySelector(`.${bucketName}`);
      if (!wrap) return;
      if (!wrap.querySelector(`[data-port-id="${cssAttr(portId)}"]`)) {
        const el = this.df.container.ownerDocument.createElement("div");
        el.classList.add(kind === "out" ? "output" : "input");
        el.classList.add(portId);
        el.setAttribute("data-port-id", portId);
        if (port.label) el.title = port.label;
        wrap.appendChild(el);
      }
      const bucket = dataNode[bucketName];
      if (!bucket[portId]) bucket[portId] = { connections: [] };
      this.df.updateConnectionNodes(`node-${nodeId}`);
    }
    _removePortView(portId, nodeId) {
      const port = this.session.graph.ports.get(portId) || null;
      const targetNode = nodeId || (port == null ? void 0 : port.nodeId);
      if (targetNode) {
        const nodeEl = this._nodeEl(targetNode);
        const el = nodeEl == null ? void 0 : nodeEl.querySelector(`[data-port-id="${cssAttr(portId)}"]`);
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
      return df.drag === true && !!df.ele_selected && df.ele_selected.nodeType === 1 && df.ele_selected.id === `node-${nodeId}`;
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
      var _a, _b, _c, _d, _e, _f;
      const issues = [];
      const doc = this.df.container.ownerDocument;
      const data = this._dfData();
      const graph = this.session.getGraph();
      const portById = new Map(graph.ports.map((p) => [p.id, p]));
      const expect = (cond, message) => {
        if (!cond) issues.push(message);
      };
      for (const node of graph.nodes) {
        const el = this._nodeEl(node.id);
        expect(!!el, `\u8282\u70B9 ${node.id} \u7F3A\u5C11\u753B\u5E03\u5143\u7D20 #node-${node.id}`);
        const d = data[node.id];
        expect(!!d, `\u8282\u70B9 ${node.id} \u7F3A\u5C11 Drawflow \u6570\u636E\u767B\u8BB0`);
        if (d) {
          expect(
            Number(d.pos_x) === Number(node.pos_x) && Number(d.pos_y) === Number(node.pos_y),
            `\u8282\u70B9 ${node.id} \u6A21\u578B\u4F4D\u7F6E(${d.pos_x},${d.pos_y}) \u4E0E\u5171\u4EAB\u56FE(${node.pos_x},${node.pos_y}) \u4E0D\u4E00\u81F4`
          );
        }
        if (el && !this._isLocalDragging(node.id)) {
          const left = parseFloat(el.style.left);
          const top = parseFloat(el.style.top);
          expect(
            left === Number(node.pos_x) && top === Number(node.pos_y),
            `\u8282\u70B9 ${node.id} \u753B\u5E03\u4F4D\u7F6E(${left},${top}) \u4E0E\u5171\u4EAB\u56FE(${node.pos_x},${node.pos_y}) \u4E0D\u4E00\u81F4`
          );
        }
      }
      for (const port of graph.ports) {
        const nodeData = data[port.nodeId];
        expect(!!nodeData, `\u7AEF\u53E3 ${port.id} \u6240\u5C5E\u8282\u70B9 ${port.nodeId} \u65E0\u6570\u636E`);
        if (nodeData) {
          const bucket = port.kind === "out" ? nodeData.outputs : nodeData.inputs;
          expect(!!bucket[port.id], `\u7AEF\u53E3 ${port.id} \u672A\u767B\u8BB0\u5230 ${port.kind === "out" ? "outputs" : "inputs"}["${port.id}"]`);
        }
        const nodeEl = this._nodeEl(port.nodeId);
        const portEl = nodeEl == null ? void 0 : nodeEl.querySelector(`[data-port-id="${cssAttr(port.id)}"]`);
        expect(!!portEl, `\u7AEF\u53E3 ${port.id} \u7F3A\u5C11\u753B\u5E03\u5143\u7D20`);
        if (portEl) {
          expect(portEl.classList.contains(port.kind === "out" ? "output" : "input"), `\u7AEF\u53E3 ${port.id} \u7F3A\u5C11\u57FA\u7840 class`);
          expect(portEl.classList.contains(port.id), `\u7AEF\u53E3 ${port.id} \u7684\u7A33\u5B9A class \u7F3A\u5931`);
        }
      }
      const svgSelector = (c) => `svg.connection.node_in_node-${cssId(c.inNode)}.node_out_node-${cssId(c.outNode)}.${cssClass(c.outPort)}.${cssClass(c.inPort)}`;
      for (const c of graph.connections) {
        const outNodeData = data[c.outNode];
        const inNodeData = data[c.inNode];
        expect(!!outNodeData, `\u8FDE\u7EBF ${c.id} \u8F93\u51FA\u8282\u70B9 ${c.outNode} \u65E0\u6570\u636E`);
        expect(!!inNodeData, `\u8FDE\u7EBF ${c.id} \u8F93\u5165\u8282\u70B9 ${c.inNode} \u65E0\u6570\u636E`);
        const outArr = (_b = (_a = outNodeData == null ? void 0 : outNodeData.outputs) == null ? void 0 : _a[c.outPort]) == null ? void 0 : _b.connections;
        const inArr = (_d = (_c = inNodeData == null ? void 0 : inNodeData.inputs) == null ? void 0 : _c[c.inPort]) == null ? void 0 : _d.connections;
        expect(
          Array.isArray(outArr) && outArr.some((r) => String(r.node) === String(c.inNode) && String(r.output) === String(c.inPort)),
          `\u8FDE\u7EBF ${c.id} \u8F93\u51FA\u7AEF\u767B\u8BB0\u7F3A\u5931\uFF1Aoutputs[${c.outPort}].connections \u672A\u6307\u5411 ${c.inNode}/${c.inPort}`
        );
        expect(
          Array.isArray(inArr) && inArr.some((r) => String(r.node) === String(c.outNode) && String(r.input) === String(c.outPort)),
          `\u8FDE\u7EBF ${c.id} \u8F93\u5165\u7AEF\u767B\u8BB0\u7F3A\u5931\uFF1Ainputs[${c.inPort}].connections \u672A\u6307\u5411 ${c.outNode}/${c.outPort}`
        );
        const svg = this.df.container.querySelector(svgSelector(c));
        expect(!!svg, `\u8FDE\u7EBF ${c.id} \u7F3A\u5C11\u753B\u5E03 SVG\uFF08${svgSelector(c)}\uFF09`);
        const svgs = this.df.container.querySelectorAll(svgSelector(c));
        expect(svgs.length === 1, `\u8FDE\u7EBF ${c.id} \u753B\u5E03 SVG \u6570\u91CF\u5E94\u4E3A 1\uFF0C\u5B9E\u9645 ${svgs.length}`);
      }
      for (const [nodeId, nodeData] of Object.entries(data)) {
        for (const [portKey, portData] of Object.entries(nodeData.inputs || {})) {
          for (const ref of portData.connections || []) {
            const canonical = graph.connections.find(
              (c) => c.inNode === nodeId && c.inPort === portKey && c.outNode === String(ref.node) && c.outPort === String(ref.input)
            );
            expect(!!canonical, `\u5E7D\u7075\u8F93\u5165\u767B\u8BB0\uFF1A\u8282\u70B9 ${nodeId} \u7AEF\u53E3 ${portKey} -> ${ref.node}/${ref.input} \u4E0D\u5728\u5171\u4EAB\u56FE\u4E2D`);
            const refPort = portById.get(portKey);
            expect(!!refPort, `\u7AEF\u53E3 ${portKey} \u5728\u5171\u4EAB\u8EAB\u4EFD\u4E2D\u4E0D\u5B58\u5728\uFF08\u53EF\u80FD\u4F7F\u7528\u4E86\u65E7\u5E8F\u53F7\u8EAB\u4EFD\uFF09`);
          }
        }
        for (const [portKey, portData] of Object.entries(nodeData.outputs || {})) {
          for (const ref of portData.connections || []) {
            const canonical = graph.connections.find(
              (c) => c.outNode === nodeId && c.outPort === portKey && c.inNode === String(ref.node) && c.inPort === String(ref.output)
            );
            expect(!!canonical, `\u5E7D\u7075\u8F93\u51FA\u767B\u8BB0\uFF1A\u8282\u70B9 ${nodeId} \u7AEF\u53E3 ${portKey} -> ${ref.node}/${ref.output} \u4E0D\u5728\u5171\u4EAB\u56FE\u4E2D`);
            expect(!!portById.get(portKey), `\u7AEF\u53E3 ${portKey} \u5728\u5171\u4EAB\u8EAB\u4EFD\u4E2D\u4E0D\u5B58\u5728\uFF08\u53EF\u80FD\u4F7F\u7528\u4E86\u65E7\u5E8F\u53F7\u8EAB\u4EFD\uFF09`);
          }
        }
      }
      const domConns = this.df.container.querySelectorAll("svg.connection");
      for (const svg of Array.from(domConns)) {
        const cls = svg.classList;
        if (cls.length < 5) continue;
        const inNode = (_e = cls[1]) == null ? void 0 : _e.replace("node_in_node-", "");
        const outNode = (_f = cls[2]) == null ? void 0 : _f.replace("node_out_node-", "");
        const outPort = cls[3];
        const inPort = cls[4];
        const canonical = graph.connections.find((c) => c.inNode === inNode && c.outNode === outNode && c.inPort === inPort && c.outPort === outPort);
        expect(!!canonical, `\u753B\u5E03\u5B58\u5728\u6E38\u79BB\u8FDE\u7EBF SVG\uFF1A${cls[1]} ${cls[2]} ${outPort} ${inPort}`);
      }
      const domPorts = this.df.container.querySelectorAll(".drawflow-node .input[data-port-id], .drawflow-node .output[data-port-id]");
      expect(domPorts.length === graph.ports.length, `\u753B\u5E03\u7AEF\u53E3\u6570 ${domPorts.length} \u4E0E\u5171\u4EAB\u7AEF\u53E3\u6570 ${graph.ports.length} \u4E0D\u4E00\u81F4`);
      return {
        consistent: issues.length === 0,
        issues,
        counts: {
          nodes: graph.nodes.length,
          ports: graph.ports.length,
          connections: graph.connections.length,
          domNodes: this.df.container.querySelectorAll(".drawflow-node").length,
          domPorts: domPorts.length,
          domConnections: domConns.length,
          processedOps: this.session.processedCount(),
          stagedOps: this.session.stagedCount()
        }
      };
    }
  };
  function cssId(id) {
    return String(id).replace(/([^A-Za-z0-9_-])/g, "\\$1");
  }
  function cssClass(token) {
    return cssId(token);
  }
  function cssAttr(value) {
    return String(value).replace(/"/g, '\\"');
  }
  var collab_default = DrawflowCollab;
  return __toCommonJS(collab_exports);
})();
