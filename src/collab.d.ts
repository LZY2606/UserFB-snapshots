/**
 * Drawflow 无服务端协同编辑适配层 —— 接口类型说明
 * ---------------------------------------------------------------
 * 运行时实现：src/collab.js（ESM，无第三方依赖，不修改 Drawflow 本体）
 * 浏览器打包产物：dist/drawflow-collab.js（全局 `DrawflowCollab`）
 *
 * 设计要点见 docs/collab-api.md。核心约定：
 *  - 节点 / 端口 / 连线均使用稳定身份，不使用 Drawflow 的 input_N 序号；
 *  - 每个操作信封带 opId / actorId / actorSeq / deps；
 *  - 重复 opId 只应用一次；缺 deps 或缺实体先暂存，补齐后按序释放；
 *  - 传输由应用负责：onLocalOperation 产出 -> 应用传输 -> 对端 applyRemote。
 */

export declare const COLLAB_FORMAT = 'drawflow-collab-snapshot/1';

export declare const OP_TYPE: {
  readonly NODE_ADD: 'node.add';
  readonly NODE_MOVE: 'node.move';
  readonly NODE_REMOVE: 'node.remove';
  readonly PORT_ADD: 'port.add';
  readonly PORT_REMOVE: 'port.remove';
  readonly CONN_ADD: 'conn.add';
  readonly CONN_REMOVE: 'conn.remove';
};
export type OpType = (typeof OP_TYPE)[keyof typeof OP_TYPE];

/** 公开结果码 / 拒绝原因码（字符串稳定，应用可据此做 UI 文案与分支） */
export declare const COLLAB_CODE: {
  readonly APPLIED: 'applied';
  readonly DUPLICATE: 'duplicate';
  readonly STAGED: 'staged';
  readonly INVALID: 'invalid';
  readonly ENDPOINT_DELETED: 'endpoint-deleted';
  readonly PORT_ID_CONFLICT: 'port-id-conflict';
  readonly NODE_TOMBSTONED: 'node-tombstoned';
  readonly UNDO_NOTHING: 'nothing-to-undo';
  readonly UNDO_BLOCKED_REMOTE_DEPENDENCY: 'undo-blocked-remote-dependency';
  readonly UNDO_INVERSE_REJECTED: 'undo-inverse-rejected';
};
export type CollabCode = (typeof COLLAB_CODE)[keyof typeof COLLAB_CODE];

/** 端口规格：id 为稳定身份（建议 CSS class 安全字符：字母开头 + 字母数字 _-） */
export interface PortSpec {
  id: string;
  label?: string;
}

/** 节点规格（node.add 的 payload.node） */
export interface NodeSpec {
  /** 稳定节点身份；不传时由适配器生成 */
  id: string;
  name?: string;
  /** 节点内容 HTML（与 Drawflow addNode 的 html 参数一致） */
  html?: string;
  /** 绑定到 [df-xxx] 元素的数据 */
  data?: Record<string, unknown>;
  /** 额外 CSS class（对应 Drawflow classoverride） */
  class?: string;
  className?: string;
  pos_x?: number;
  pos_y?: number;
  /** 初始输入端口（稳定 id）；也可以后续用 port.add 新增 */
  inputs?: Array<PortSpec | string>;
  /** 初始输出端口（稳定 id） */
  outputs?: Array<PortSpec | string>;
}

/** 端口记录（共享规范图） */
export interface PortRecord {
  id: string;
  nodeId: string;
  kind: 'in' | 'out';
  label?: string;
  createdBy: string;
}

/** 节点记录（共享规范图） */
export interface NodeRecord {
  id: string;
  name: string;
  html: string;
  data: Record<string, unknown>;
  cls: string;
  pos_x: number;
  pos_y: number;
  /** 有序的输入端口稳定 id */
  inputs: string[];
  /** 有序的输出端口稳定 id */
  outputs: string[];
  createdBy: string;
  movedBy: string | null;
}

/** 连线记录：id 为稳定连线身份（默认 edgeKey），端点全部是稳定端口 id */
export interface ConnectionRecord {
  id: string;
  /** `conn:${outPort}>${inPort}` */
  edgeKey: string;
  connId?: string;
  outNode: string;
  outPort: string;
  inNode: string;
  inPort: string;
  createdBy: string;
}

export interface Tombstone {
  id: string;
  opId: string;
  actorId: string;
  actorSeq: number;
}

/**
 * 协同操作信封。除四个路由字段与 type 外，类型专属字段平铺在同一对象上
 * （node / nodeId / portId / kind / pos_x / pos_y / outPort / inPort …）。
 * 所有字段均为 JSON 可序列化数据，可直接经任意传输通道发送。
 */
export interface CollabOp {
  /** 全局唯一操作 id（建议 `${actorId}:${actorSeq}` 或 UUID） */
  opId: string;
  /** 操作者（浏览器实例）稳定身份 */
  actorId: string;
  /** 同一 actorId 内单调递增的逻辑序号 */
  actorSeq: number;
  /** 因果依赖的 opId 列表；缺失时接收端暂存 */
  deps: string[];
  type: OpType;

  // node.add
  node?: NodeSpec;
  // node.move / node.remove / port.* 的目标节点
  nodeId?: string;
  // node.move
  pos_x?: number;
  pos_y?: number;
  // port.add / port.remove
  portId?: string;
  kind?: 'in' | 'out';
  port?: PortSpec & { nodeId?: string; kind?: 'in' | 'out' };
  label?: string;
  // conn.add / conn.remove
  connId?: string;
  outNode?: string;
  outPort?: string;
  inNode?: string;
  inPort?: string;
  /** 允许携带任意附加元数据 */
  [key: string]: unknown;
}

/** 归约产生、交给 Drawflow 适配器执行的效果 */
export type CollabEffect =
  | { kind: 'node.add'; node: NodeRecord }
  | { kind: 'node.move'; nodeId: string; pos_x: number; pos_y: number; opId: string; actorId: string; actorSeq: number }
  | { kind: 'node.move-conflict'; nodeId: string; pos_x: number; pos_y: number; opId: string; winnerOpId: string; reason: string }
  | { kind: 'node.move-rejected'; nodeId: string; code: CollabCode; reason: string }
  | { kind: 'node.remove'; nodeId: string; cascade?: boolean }
  | { kind: 'port.add'; port: PortRecord }
  | { kind: 'port.remove'; portId: string; nodeId: string; portKind?: 'in' | 'out'; cascade?: boolean }
  | { kind: 'port.rejected'; portId: string; code: CollabCode; reason: string }
  | { kind: 'conn.add'; conn: ConnectionRecord }
  | { kind: 'conn.remove'; conn: ConnectionRecord; cascade?: boolean }
  | { kind: 'conn.rejected'; code: CollabCode; reason: string; outPort?: string; inPort?: string }
  | { kind: 'noop'; reason: string }
  | { kind: 'reject'; code?: CollabCode; reason?: string };

export interface DrainRecord {
  op: CollabOp;
  effects: CollabEffect[];
}

/** applyRemote 的结构化结果 */
export interface ApplyRemoteResult {
  status: typeof COLLAB_CODE.APPLIED | typeof COLLAB_CODE.DUPLICATE | typeof COLLAB_CODE.STAGED | typeof COLLAB_CODE.INVALID;
  opId?: string;
  op?: CollabOp;
  effects?: CollabEffect[];
  /** 暂存原因：缺失的 deps opId，或等待中的实体键（如 `port:p1`） */
  missing?: string[];
  reason?: string;
  /** 本次应用后连带释放的暂存操作（按应用顺序） */
  drained?: DrainRecord[];
  result?: { effects: CollabEffect[] };
}

/** 撤销被拒绝时的依赖方描述 */
export interface UndoBlocker {
  kind: 'connection' | 'port';
  id: string;
  opId: string;
  actorId: string | null;
  detail?: { outPort: string; inPort: string };
}

export type UndoResult =
  | {
      ok: true;
      undoneOpId: string;
      inverseOp: CollabOp;
      /** 删除类撤销可能产生多笔补偿（重建实体 + 级联连线） */
      inverseOps?: CollabOp[];
    }
  | {
      ok: false;
      code: typeof COLLAB_CODE.UNDO_NOTHING | typeof COLLAB_CODE.UNDO_BLOCKED_REMOTE_DEPENDENCY | typeof COLLAB_CODE.UNDO_INVERSE_REJECTED;
      reason: string;
      opId?: string;
      type?: OpType;
      blocking?: UndoBlocker[];
      inverseOp?: CollabOp;
      inverseOps?: CollabOp[];
      effect?: CollabEffect;
    };

/** 共享规范图（全部为存活实体；删除实体进入 tombstones） */
export interface CollabGraph {
  nodes: NodeRecord[];
  ports: PortRecord[];
  connections: ConnectionRecord[];
}

export interface CollabSnapshot {
  format: typeof COLLAB_FORMAT;
  roomId: string;
  actorId: string;
  exportedAt: string;
  localSeq: number;
  graph: {
    nodes: NodeRecord[];
    ports: PortRecord[];
    connections: ConnectionRecord[];
  };
  tombstones: {
    nodes: Tombstone[];
    ports: Tombstone[];
    connections: Tombstone[];
  };
  /** 完整操作日志（含已处理与曾暂存的操作），用于因果判定与重放 */
  ops: CollabOp[];
  /** 已处理 opId 集合（重复消息安全） */
  processed: string[];
}

/** 三层一致性检查报告（图数据 / 两端登记 / 画布） */
export interface ConsistencyReport {
  consistent: boolean;
  issues: string[];
  counts: {
    nodes: number;
    ports: number;
    connections: number;
    domNodes: number;
    domPorts: number;
    domConnections: number;
    processedOps: number;
    stagedOps: number;
  };
}

export interface CollabSessionOptions {
  /** 本 session 所属参与者 id（缺省自动生成） */
  actorId?: string;
  roomId?: string;
  /** 导入快照时可从快照恢复序号水位 */
  localSeq?: number;
}

/**
 * 与 DOM / Drawflow 无关的协同状态机。可在 Node 中直接使用与测试。
 * 通常不直接使用，而是通过 DrawflowCollab 间接使用。
 */
export declare class CollabSession {
  actorId: string;
  roomId: string;
  localSeq: number;
  ops: Map<string, CollabOp>;
  processed: Set<string>;
  staged: Map<string, CollabOp>;
  graph: {
    nodes: Map<string, NodeRecord>;
    ports: Map<string, PortRecord>;
    conns: Map<string, ConnectionRecord>;
  };
  tombstones: {
    nodes: Map<string, Tombstone>;
    ports: Map<string, Tombstone>;
    conns: Map<string, Tombstone>;
  };
  localHistory: Array<{ opId: string; type: OpType; op: CollabOp; beforePos: { pos_x: number; pos_y: number } | null; at: number }>;

  constructor(options?: CollabSessionOptions);

  on(event: 'applied', handler: (payload: { op: CollabOp; effects: CollabEffect[]; origin: 'local' | 'remote' }) => void): () => void;
  on(event: 'local-op', handler: (op: CollabOp) => void): () => void;
  on(event: 'staged', handler: (payload: { op: CollabOp; missing: string[]; reason?: string }) => void): () => void;
  on(event: 'snapshot-loaded', handler: (payload: { snapshot: CollabSnapshot }) => void): () => void;
  on(event: string, handler: (payload?: unknown) => void): () => void;
  emit(event: string, payload?: unknown): void;

  /** 接入远端操作：去重 -> 依赖暂存 -> 归约 -> 释放暂存队列 */
  applyRemote(op: CollabOp | Record<string, unknown>): ApplyRemoteResult;
  /** 提交本地操作（自动补 opId/actorId/actorSeq/deps），立即归约并发出 local-op */
  submitLocal(
    body: Partial<CollabOp> & { type: OpType },
    options?: { recordHistory?: boolean }
  ): { status: 'applied' | 'staged'; op: CollabOp; effects?: CollabEffect[]; missing?: string[] };
  /** 撤销当前 actor 最后一笔本地逻辑操作；触发公开冲突规则，拒绝时返回原因 */
  undoLocal(): UndoResult;
  /** 构造单笔反向操作（新增/移动类）；删除类请用 buildInverseBatch */
  buildInverse(entry: { op: CollabOp; beforePos?: { pos_x: number; pos_y: number } | null }): Partial<CollabOp> & { type: OpType };
  /** 构造反向操作批（删除节点/端口时恢复子树与级联连线） */
  buildInverseBatch(entry: {
    op: CollabOp;
    beforePos?: { pos_x: number; pos_y: number } | null;
    removeSnapshot?: unknown;
  }): Array<Partial<CollabOp> & { type: OpType }>;
  /** 查找依赖某操作所创建实体的远端存活引用（撤销冲突规则） */
  findRemoteDependents(op: CollabOp): UndoBlocker[];
  isCausalAncestor(maybeAncestorId: string, op: CollabOp): boolean;
  currentDeps(extraTipIds?: string[]): string[];
  getGraph(): CollabGraph;
  processedCount(): number;
  stagedCount(): number;
  exportSnapshot(): CollabSnapshot;
  loadSnapshot(bundle: CollabSnapshot): { ok: true; nodeCount: number; portCount: number; connCount: number; opCount: number };
}

/** Drawflow 实例的最小结构（适配器只依赖这些成员；兼容 0.0.60 的 Drawflow） */
export interface DrawflowLike {
  container: HTMLElement;
  module: string;
  drawflow: { drawflow: Record<string, { data: Record<string, any> }> };
  drag: boolean;
  ele_selected: HTMLElement | null;
  nodeId: number;
  addNode(
    name: string,
    num_in: number,
    num_out: number,
    pos_x: number,
    pos_y: number,
    classoverride: string,
    data: Record<string, unknown>,
    html: string,
    typenode?: boolean
  ): string | number;
  addConnection(outNode: string, inNode: string, outputClass: string, inputClass: string): void;
  removeSingleConnection(outNode: string, inNode: string, outputClass: string, inputClass: string): boolean;
  updateConnectionNodes(id: string): void;
  clear(): void;
  on(event: string, callback: (...args: any[]) => void): void;
  removeListener(event: string, callback: (...args: any[]) => void): boolean;
}

export interface DrawflowCollabOptions extends CollabSessionOptions {
  /** 复用已有 session（例如把同一 session 挂到多个视图） */
  session?: CollabSession;
}

/**
 * Drawflow 协同适配器：绑定一个已 start() 的 Drawflow 实例。
 *
 * 最小接入：
 * ```ts
 * const collab = new DrawflowCollab(editor, { actorId: 'actor-a' });
 * const off = collab.onLocalOperation((op) => channel.send(op)); // 传输由应用负责
 * channel.on('message', (op) => collab.applyRemote(op));
 * ```
 */
export declare class DrawflowCollab {
  constructor(df: DrawflowLike, options?: DrawflowCollabOptions);

  df: DrawflowLike;
  session: CollabSession;
  actorId: string;

  /** 接入远端操作（核心接口 1） */
  applyRemote(op: CollabOp | Record<string, unknown>): ApplyRemoteResult;
  /** 注册本地操作回调（核心接口 2）；返回取消注册函数 */
  onLocalOperation(handler: (op: CollabOp) => void): () => void;
  /** 透传 session 事件（applied / staged / snapshot-loaded …） */
  on(event: string, handler: (payload?: unknown) => void): () => void;

  /** 本地动作（示例按钮与测试使用；用户原生拖线/拖动/删除会自动翻译） */
  addNode(spec?: NodeSpec): { status: string; op: CollabOp; effects?: CollabEffect[] };
  removeNode(nodeId: string): { status: string; op: CollabOp; effects?: CollabEffect[] };
  addPort(nodeId: string, kind: 'in' | 'out', portId?: string): { status: string; op: CollabOp; effects?: CollabEffect[] };
  removePort(nodeId: string, portId: string): { status: string; op: CollabOp; effects?: CollabEffect[] };
  addConnection(endpoints: { outNode: string; outPort: string; inNode: string; inPort: string }): { status: string; op: CollabOp; effects?: CollabEffect[] };
  removeConnection(target: { connId?: string; outNode?: string; outPort?: string; inNode?: string; inPort?: string } | string): { status: string; op: CollabOp; effects?: CollabEffect[] };
  /** 拖动结束提交移动；deps 默认包含该节点当前已知尖端（含拖动期间到达的远端移动） */
  commitLocalMove(nodeId: string, posX: number, posY: number, extraDeps?: string[]): { status: string; op: CollabOp; effects?: CollabEffect[] };
  /** 本地撤销（带公开冲突规则） */
  undoLocal(): UndoResult;

  exportSnapshot(): CollabSnapshot;
  /** 导入快照并重建 Drawflow 画布（不产生协同操作） */
  importSnapshot(bundle: CollabSnapshot): { ok: true; nodeCount: number; portCount: number; connCount: number; opCount: number };
  getGraph(): CollabGraph;
  /** 核对共享图 / 两端连接登记 / 画布 DOM 三者一致 */
  inspect(): ConsistencyReport;

  /** 解绑 Drawflow 事件与手势监听 */
  destroy(): void;
}

/** 生成稳定随机 id */
export declare function uid(prefix?: string): string;
/** 连线稳定身份 */
export declare function edgeKeyOf(outPort: string, inPort: string): string;
/** 并发移动决胜键比较：a 是否严格大于 b（actorSeq 再 actorId） */
export declare function rankGreater(a: [number, string], b: [number, string]): boolean;
export declare function moveRank(op: CollabOp): [number, string];

export default DrawflowCollab;
