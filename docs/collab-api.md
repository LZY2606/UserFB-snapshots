# Drawflow 协同编辑适配层（无服务端）

`src/collab.js` 是 Drawflow 之上的**可选**协同编辑适配层：让同一张流程图的两个
浏览器实例交换操作并最终收敛。它**不修改 `src/drawflow.js` 本体**，也不内置任何
网络服务——传输由应用负责（页面内队列、`BroadcastChannel`、WebSocket 均可）。

- 类型声明：[`src/collab.d.ts`](../src/collab.d.ts)（完整接口类型）
- 两实例示例：[`examples/collab-two-editors.html`](../examples/collab-two-editors.html)
  （配套 [`collab-example.js`](../examples/collab-example.js) / [`collab-example.css`](../examples/collab-example.css)）
- 固定序列验证：[`test/collab.verify.cjs`](../test/collab.verify.cjs)（`npm test`，10 个场景）
- 示例页面冒烟：[`test/example.smoke.cjs`](../test/example.smoke.cjs)（`npm run test:example`）
- 浏览器产物：`dist/drawflow-collab.js`（`npm run build:collab`，全局 `window.DrawflowCollab`）

---

## 1. 架构

```
┌─────────────────────────────┐        ┌─────────────────────────────┐
│ 浏览器实例 A                │        │ 浏览器实例 B                │
│  Drawflow (真实画布/模型)    │        │  Drawflow (真实画布/模型)    │
│      ▲  effects（渲染）      │        │      ▲  effects（渲染）      │
│  DrawflowCollab（适配器）    │        │  DrawflowCollab（适配器）    │
│      ▲ 本地事件/动作         │        │      ▲ 本地事件/动作         │
│  CollabSession（纯状态机）  │        │  CollabSession（纯状态机）  │
│  去重/暂存/冲突/墓碑/撤销   │        │  去重/暂存/冲突/墓碑/撤销   │
└──────────────┬──────────────┘        └──────────────▲──────────────┘
               │ onLocalOperation(op)                  │ applyRemote(op)
               ▼                                       │
        应用负责的传输（示例：页面内手动释放队列；        │
        真实应用：WebSocket / BroadcastChannel / …）────┘
```

- **`CollabSession`**：与 DOM 无关的操作日志与归约器。维护共享规范图
  （nodes / ports / connections）、已处理集合、暂存队列、墓碑、移动治理者、
  本地撤销栈、快照。可在 Node 中直接单测。
- **`DrawflowCollab`**：绑定一个已 `start()` 的 Drawflow 实例。把归约产生的
  *effects* 落到 Drawflow 的数据模型与 SVG 画布；同时把 Drawflow 原生交互
  （`nodeMoved` / `connectionCreated` / `connectionRemoved` / `nodeRemoved`）
  翻译成本地协同操作。程序化应用效果期间用重入计数抑制事件回环。

> 单人模式不受影响：不 `new DrawflowCollab(df)` 就不会产生任何协同操作；
> `src/drawflow.js` 中没有任何 collab 引用（验证 S0 断言）。

---

## 2. 快速开始

### 2.1 浏览器直接引入（示例所用方式）

```html
<link rel="stylesheet" href="dist/drawflow.min.css" />
<div id="editor"></div>
<script src="dist/drawflow.min.js"></script>
<script src="dist/drawflow-collab.js"></script>
<script>
  const df = new Drawflow(document.getElementById('editor'));
  df.start();
  const { DrawflowCollab } = window.DrawflowCollab;
  const collab = new DrawflowCollab(df, { actorId: 'actor-a' });

  // 核心接口 1：本地操作 -> 交给应用的传输层
  collab.onLocalOperation((op) => {
    // 例如：ws.send(JSON.stringify(op));  或示例中的手动队列
    myTransport.send(op);
  });

  // 核心接口 2：传输层收到对端消息 -> 接入
  myTransport.onMessage((op) => collab.applyRemote(op));
</script>
```

`dist/drawflow-collab.js` 由 `npm run build:collab`（esbuild，IIFE）从
`src/collab.js` 生成；命名空间导出 `DrawflowCollab`（默认导出同类）、
`CollabSession`、`OP_TYPE`、`COLLAB_CODE`、`uid`、`edgeKeyOf`、
`rankGreater`、`moveRank`、`COLLAB_FORMAT`。

### 2.2 ESM / 打包器

```js
import Drawflow from './src/drawflow.js';
import { DrawflowCollab, CollabSession, OP_TYPE } from './src/collab.js';

const df = new Drawflow(document.querySelector('#editor'));
df.start();
const collab = new DrawflowCollab(df, { actorId: 'actor-a', roomId: 'room-1' });
```

### 2.3 打开两实例示例

```bash
npm run build:collab
# 直接用浏览器打开 examples/collab-two-editors.html 即可（经典 script，file:// 可用）；
# 或用任意静态服务器：npx serve .
```

页面内两个编辑器 + 两个方向的**手动释放队列**：本地动作进入队列后，点击
“释放 A→B 下一条 / 全部”才调用对端 `applyRemote`；队列项会显示
`已应用 / 重复忽略 / 已暂存`，并可“重发此消息”验证去重。顶部还注入了与
自动化测试同构的固定序列（乱序依赖、删端口+加边两种到达顺序）。

---

## 3. 操作信封（接口类型）

完整 TypeScript 声明见 [`src/collab.d.ts`](../src/collab.d.ts)。每个操作是
纯 JSON 对象，可直接序列化传输：

```ts
interface CollabOp {
  opId: string;        // 全局唯一；重复投递只应用一次（建议 `${actorId}:${actorSeq}` 或 UUID）
  actorId: string;     // 浏览器实例 / 参与者稳定身份
  actorSeq: number;    // 同一 actorId 内单调递增的逻辑序号
  deps: string[];      // 因果依赖的 opId；接收端缺任一已处理依赖则暂存
  type: OpType;        // 见下表
  // 类型专属字段平铺：
  node?: NodeSpec;     // node.add
  nodeId?: string;     // node.move / node.remove / port.* 的目标节点
  pos_x?: number; pos_y?: number; // node.move
  portId?: string; kind?: 'in' | 'out'; // port.add / port.remove
  connId?: string;     // conn.add / conn.remove（可省略，默认由两端端口推导）
  outNode?: string; outPort?: string;  // conn.add / conn.remove
  inNode?: string;  inPort?: string;
}
```

| `type` | 载荷关键字段 | 语义 |
| --- | --- | --- |
| `node.add` | `node: { id, name?, html?, data?, class?, pos_x, pos_y, inputs?: PortSpec[], outputs?: PortSpec[] }` | 新增节点；可携带初始稳定端口 |
| `node.move` | `nodeId, pos_x, pos_y` | 移动节点到绝对坐标（拖动结束一笔逻辑操作） |
| `node.remove` | `nodeId` | 删除节点，级联删除其全部端口与连线 |
| `port.add` | `nodeId, kind: 'in'\|'out', portId` | 新增输入/输出端口（稳定身份） |
| `port.remove` | `portId`（可带 `nodeId`） | 删除端口，级联删除所有挂在该端口的连线 |
| `conn.add` | `outNode, outPort, inNode, inPort`（`connId?`） | 新增连线；两端必须是存活的 out/in 端口 |
| `conn.remove` | `connId` 或两端端口 | 删除连线 |

结果码（`COLLAB_CODE`）：`applied` / `duplicate` / `staged` / `invalid`；
冲突拒绝码：`endpoint-deleted`、`port-id-conflict`、`node-tombstoned`、
`undo-blocked-remote-dependency`、`nothing-to-undo`、`undo-inverse-rejected`。

`applyRemote(op)` 返回：

```ts
{
  status: 'applied' | 'duplicate' | 'staged' | 'invalid',
  op?: CollabOp,
  effects?: CollabEffect[],   // 本操作产生的画布效果（适配器内部消费）
  missing?: string[],         // staged 时：缺失的 deps opId 或等待实体键（如 'port:p1'）
  drained?: Array<{ op: CollabOp; effects: CollabEffect[] }>, // 本次连带释放的暂存操作
}
```

---

## 4. 稳定身份（不把端口序号当身份）

Drawflow 原生用 `input_1 / output_1` 这类**当前序号**作为端口键与 class，
且 `removeNodeInput/Output` 会重排后续序号——不能直接作为协同身份。本适配层：

1. **节点**使用稳定 `nodeId`（适配器挂载时通过 `Drawflow.addNode` 建内容，
   再把内部临时数字 id 重键为稳定 id；此时尚无连线，重键安全）。
2. **端口**使用稳定 `portId`，并让它**直接成为 Drawflow 的端口 class 与
   数据键**（端口元素同时带基础 class `input`/`output` 与稳定 token class，
   以及 `data-port-id`）。因此 Drawflow 原生拖线、`updateConnectionNodes`、
   两端登记与 SVG class 全部以稳定身份运转；删除端口走适配层原语，
   **不触发序号重排**。`portId` 要求 CSS 标识符安全（字母开头，含字母数字 `_-`）；
   自动生成的 id 形如 `pin_<16hex>`。
3. **连线**身份默认为 `edgeKey = conn:${outPort}>${inPort}`（由两端稳定端口
   唯一确定），也可在 `conn.add` 时显式给 `connId`。

一致性检查 `collab.inspect()` 会反向扫描 Drawflow 模型与 DOM，任何使用旧
序号身份或只有一端登记的“幽灵”引用都会报为 issue。

---

## 5. 协议语义

### 5.1 去重

- 每个见过的 `opId` 都存于 `session.ops`；`applyRemote` 发现 `ops.has(opId)`
  立即返回 `duplicate`——无论该消息此前已应用还是仍在暂存。
- 快照重放时 `processed`/`ops` 随快照恢复，旧消息全部安全去重（验证 S1/S7）。

### 5.2 依赖暂存与链式释放

- 操作的显式 `deps` 中任一 opId 不在 `processed`，操作进入 `staged`，
  返回 `staged + missing`。
- 归约时若发现引用的节点/端口实体尚未到达（即使 deps 未声明），也进入
  实体等待（`waitFor: ['node:N1']` / `['port:P1']`）。
- 每应用一笔操作后，状态机反复扫描暂存队列，依赖/实体齐备者按到达顺序
  释放，支持任意长度的乱序链。例如固定序列 S2 的投递顺序为
  `conn → outPort → inPort → dstNode → srcNode`，最终仍得到
  2 节点 / 2 端口 / 1 连线且三层一致。

### 5.3 确定性冲突规则（所有副本同一结论）

**并发移动同一节点**：两笔移动互不为因果前驱（deps 闭包互不包含，且非同
actor 的更新序号）时，按固定次序决胜——

```
rank(op) = (actorSeq 数值, actorId 字典序)
rank 更大者生效（actorSeq 优先；相等时 actorId 字典序更大者胜）
```

败者归约为 `node.move-conflict` 效果，不覆盖位置。无论两笔操作以何种顺序
到达，两个副本的最终位置相同（S4 对 `seq` 优先与 `seq 相等比 actorId`
两种情形、正反到达顺序都做了断言）。若后到移动在因果上依赖当前治理移动
（例如拖动松手提交显式依赖了拖动期间到达的远端移动），则作为**因果后继**
无条件生效，不参与 rank 决胜。

**并发“删端口 + 加连线”（删除获胜）**：

- `port.remove` / `node.remove` 先写墓碑并级联删除所有挂接连线（两端登记
  与 SVG 一并移除）。
- `conn.add` 归约前检查两端端口与所属节点的存活/墓碑状态：任一端已删除
  即返回 `conn.rejected { code: 'endpoint-deleted' }`，**不创建任何登记或
  SVG**。
- 因此两种到达顺序收敛到同一存活图：
  - 边先到：边正常登记上画布；删端口时级联删边（两端 + DOM 清干净）。
  - 删先到：端口墓碑落地；后到的加边被拒绝。
- 不存在“只有一端登记”的幽灵边；`inspect()` 的双向扫描保证
  outputs/inputs 两套登记、SVG 数量与共享图完全一致（S3 在两个副本上
  分别验证两种顺序并比较收敛签名）。

### 5.4 拖动中的远端更新与本地预览

Drawflow 的节点拖动是高频本地交互：`mousemove` 直接改 DOM `style` 与
Drawflow 模型，`mouseup` 时若位置变化派发 `nodeMoved`。适配层的协调策略：

- 远端 `node.move` 归约先更新 **CollabSession 共享模型**（按冲突规则得出
  决胜位置）。
- 适配器执行 `node.move` 效果时，若检测到 `df.drag === true` 且
  `df.ele_selected` 正是该节点（即本实例用户正在拖它），则**只更新共享
  模型，不重写 DOM 位置、不调用 `updateConnectionNodes`、不重建节点**——
  本地拖动预览与交互句柄完整保留（测试断言同一 DOM 元素引用不变、
  `style.left` 保持本地预览值）。
- 松手时 Drawflow 派发 `nodeMoved`，适配器以最终预览位置调用
  `commitLocalMove(nodeId, x, y)`；其 `deps` 默认包含全局尖端与该节点
  `nodeTip`——拖动期间应用的远端移动 opId 必然在依赖中，于是这笔新移动是
  因果后继，在所有副本上胜出并把画布同步到松手位置（S5 用两个真实
  Drawflow + 手动队列验证：远端 300,260 先更新共享模型而本地预览保持
  140,120；松手提交 150,130 且 `deps` 含远端 op；队列释放后 A/B 均收敛
  到 150,130，DOM/模型/共享图一致，节点元素从未被重建）。

---

## 6. 本地撤销与公开冲突规则

`collab.undoLocal()` 只操作**当前 actor 自己的撤销栈**（由本实例的本地
逻辑操作按提交顺序压栈；拖动的一次松手是一笔 `node.move`，不是每个
mousemove）。

1. 栈空 → `{ ok:false, code:'nothing-to-undo', reason }`。
2. 对栈顶操作做公开依赖检查 `findRemoteDependents(op)`：若该操作创建的
   节点/端口当前存在**其他 actor 已应用且仍存活**的结构依赖（典型：远端
   在该节点端口上建立的连线；或远端向该节点新增的端口），则拒绝撤销：

   ```ts
   { ok:false,
     code:'undo-blocked-remote-dependency',
     reason:'该操作创建的节点/端口已被其他参与者的已应用操作依赖（如连线登记）；…',
     opId, type,
     blocking: [{ kind:'connection'|'port', id, opId, actorId, detail? }] }
   ```

   此时**不产生任何补偿操作、不出栈、画布不变**。这保证远端已经依赖的
   节点新增不会被物理抹掉而留下悬挂连接（S6 固定序列：A 新增 N_U →
   B 新增 N_U2 并连 `PO_U2→PI_U` → A 撤销 N_U 被拒，blocking 精确定位
   到 B 的连线 op；随后 A 撤销自己的移动成功回到 (50,50)；A 新增并撤销
   一条连线成功同步；再次撤销 N_U 仍被拒绝）。
3. 检查通过后弹出栈顶并构造**反向补偿操作**，经同一 `submitLocal` 管道
   应用并通过 `onLocalOperation` 广播给对端：
   - `node.add` → `node.remove`（同稳定 id，级联由归约器统一处理）；
   - `port.add` → `port.remove`；
   - `conn.add` → `conn.remove`；
   - `node.move` → 恢复操作前记录的 `pos_x/pos_y`；
   - `conn.remove` / `port.remove` / `node.remove` → 依据执行前快照生成
     反向批（删除节点时为 `node.add`（含原端口身份）+ 每条级联连线的
     `conn.add`；删除端口时为 `port.add` + 级联连线恢复），保证删除撤销后
     图与画布完整复原（S9）。
   补偿操作本身不压入撤销栈，因此连续撤销会沿用户自己的历史逐笔回退。

返回值：

```ts
{ ok:true, undoneOpId:string, inverseOp:CollabOp, inverseOps?:CollabOp[] }
```

---

## 7. 快照导出 / 导入

`collab.exportSnapshot()` 返回可 `JSON.stringify` 的协同快照：

```ts
interface CollabSnapshot {
  format: 'drawflow-collab-snapshot/1';
  roomId: string; actorId: string; exportedAt: string; localSeq: number;
  graph: { nodes: NodeRecord[]; ports: PortRecord[]; connections: ConnectionRecord[] }; // 仅存活实体（共享身份）
  tombstones: { nodes: Tombstone[]; ports: Tombstone[]; connections: Tombstone[] };     // 必要墓碑
  ops: CollabOp[];      // 完整操作日志（含曾暂存操作），用于因果判定与重放
  processed: string[];  // 已处理 opId（去重集合）
}
```

`collab.importSnapshot(bundle)`（适配器方法）/ `session.loadSnapshot(bundle)`
（纯状态机）恢复规范图、墓碑、操作日志、`processed` 去重集合、本 actor
序号水位与移动治理者，并由适配器按 **节点 → 端口 → 连线** 顺序重建 Drawflow
画布（不产生协同操作）。导入后把快照内任意旧消息重新 `applyRemote` 都得到
`duplicate`，图不变；之后仍可接收全新操作（S7）。示例页提供“导出 A 协同
快照 / 导入快照到 A+B”的文本框按钮。

---

## 8. 一致性自检

```ts
const report = collab.inspect();
// report.consistent === true 时 report.issues 为空
```

`inspect()` 核对三层：

1. **共享图数据**：每个节点/端口/连线在 `CollabSession` 中存在且位置一致；
2. **Drawflow 两端登记**：`data[outNode].outputs[outPort].connections` 含
   `{node:inNode, output:inPort}`，且
   `data[inNode].inputs[inPort].connections` 含
   `{node:outNode, input:outPort}`——两端缺一即 issue；
3. **画布 DOM**：节点 `#node-<id>`、端口 `[data-port-id]`（含基础 class 与
   稳定 token class）、连线
   `svg.connection.node_in_node-<in>.node_out_node-<out>.<outPort>.<inPort>`
   唯一存在；并反向扫描全部 Drawflow 登记与全部 `svg.connection`，揪出
   幽灵登记 / 游离 SVG / 多余端口。

返回 `counts`（nodes/ports/connections 与 dom* 数量、processed/staged）。
验证套件在每个固定序列步骤后都调用它。

---

## 9. 接入真实传输

适配层对传输无要求，只要保证**每条 op 至少送达一次**且不要求有序
（乱序由 deps/暂存处理；重复由 opId 去重）。例如 BroadcastChannel：

```js
const channel = new BroadcastChannel('drawflow-collab-room');
collab.onLocalOperation((op) => channel.postMessage(op)); // 本地 -> 通道
channel.onmessage = (e) => collab.applyRemote(e.data);    // 通道 -> 对端
```

WebSocket 同理：`onLocalOperation` 里 `ws.send(JSON.stringify(op))`；
`ws.onmessage` 里 `collab.applyRemote(JSON.parse(evt.data))`。若传输层会
回环自己的消息，直接忽略 `op.actorId === collab.actorId` 即可（本地操作
已乐观应用，回环也会被 opId 去重）。

---

## 10. 验证

```bash
npm run build:collab          # 生成 dist/drawflow-collab.js
npm test                      # node test/collab.verify.cjs（jsdom + 真实 src/drawflow.js）
npm run test:example          # node test/example.smoke.cjs（jsdom 加载示例 HTML 全链路）
node task_support/runtime_smoke.cjs   # 仓库原有基线冒烟（应输出 normal smoke passed）
```

`test/collab.verify.cjs` 的固定序列（全部使用固定 id 与固定到达顺序，
可重复）：

| 场景 | 验证点 |
| --- | --- |
| S0 | 纯单人 Drawflow 增删连正常，`drawflow.js` 无 collab 引用，不生成协同操作 |
| S1 | 同 opId 重复（含深拷贝同 id）只应用一次，画布无重复元素 |
| S2 | 乱序 5 操作（连线先到）→ 全部暂存 → 依赖补齐链式释放 → 三层一致；暂存消息重复亦去重 |
| S3 | 并发删端口+加边，edge-first / delete-first 两副本收敛；删除获胜码 `endpoint-deleted`；无幽灵边/无单端登记 |
| S4 | 并发移动 rank 决胜：seq 优先、同 seq 比 actorId；正反顺序同结果；败者有 conflict 效果 |
| S5 | 真实双 Drawflow + 手动队列：拖动中远端移动更新共享模型、DOM 预览与节点引用保留；松手提交 deps 含远端 op；双实例收敛 |
| S6 | 撤销序列：远端依赖拒绝（码 + blocking 定位）→ 移动撤销恢复并同步 → 连线撤销删除并同步 → 再撤节点仍拒绝；空栈码 |
| S7 | 快照含身份/ops/processed/墓碑；全新编辑器导入重建一致；重放全部 op 均 duplicate；导入后新操作可继续 |
| S8 | Drawflow 事件总线接线：`nodeMoved`/`connectionCreated` 翻译；节点删除级联的多条 `connectionRemoved` 经微任务批处理被 `node.remove` 统一表达，不产生重复 conn.remove |
| S9 | 删除节点/端口后撤销：反向批完整恢复稳定身份、端口与级联连线，画布一致，补偿 op 经 `onLocalOperation` 可传输 |

测试依赖 jsdom / esbuild，优先从仓库 `.runtime-tools/node_modules`
解析（与 `task_support/runtime_smoke.cjs` 的约定一致），也可在该目录或
`node_modules` 中提供。

---

## 11. 边界与约定

- 当前协同层面向 Drawflow 的**单模块（默认 `Home`）单画布**；多模块切换
  不在本适配层范围内（操作均作用于当前 `df.module`）。
- 协同操作只覆盖题目要求的七类：节点增/移/删、端口增/删、连线增/删。
  节点数据（`[df-*]` 表单）编辑、reroute 折点、缩放/平移等不纳入协同；
  这些是本地视图状态。
- 移动操作载荷是**绝对坐标**（与 Drawflow 的 `pos_x/pos_y` 一致）；
  并发决胜规则是公开、确定、与到达顺序无关的。
- 无头 jsdom 不做布局，`offsetWidth/getBoundingClientRect` 为 0，路径
  几何计算退化为零值但不报错；真实浏览器中连线曲线路径由 Drawflow
  原有 `updateConnectionNodes` 计算。
- 本层不做鉴权、加密、在线成员管理与服务端持久化；这些属于应用传输/
  宿主的职责，快照可作为持久化载体（例如保存到服务端或 localStorage）。
