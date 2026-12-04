#!/usr/bin/env node
/**
 * Drawflow 协同适配层 —— 固定序列验证套件
 * ==================================================================
 * 运行：node test/collab.verify.cjs   （或 npm test）
 *
 * 使用 jsdom + 真实 src/drawflow.js（esbuild 内存打包）+ src/collab.js，
 * 覆盖任务要求的固定序列：
 *   S0 原单人模式不生成协同操作
 *   S1 重复消息只应用一次
 *   S2 乱序 + 缺依赖暂存 + 依赖补齐后链式释放（含重复暂存消息）
 *   S3 并发“删端口 + 加连线”：两种到达顺序都收敛为删除获胜、无幽灵边
 *   S4 并发移动同一节点：actorSeq 再 actorId 固定决胜（两种顺序同结果）
 *   S5 拖动中远端移动先更新共享模型、本地预览保留、不重建节点；
 *      松手新移动基于已知依赖提交，两实例最终收敛且画布一致
 *   S6 本地撤销序列：远端已依赖的节点新增被公开规则拒绝并返回原因；
 *      移动/连线撤销成功并同步；再次撤销节点新增仍被拒绝
 *   S7 快照导出（共享身份/已处理操作/墓碑）→ 重新导入 → 重复消息安全
 *   S8 Drawflow 原生事件翻译（nodeMoved / connectionCreated /
 *      connectionRemoved / nodeRemoved 级联压制）端到端接线
 *
 * 每个场景后都调用 collab.inspect() 核对：共享图数据、Drawflow 两端
 * 连接登记、画布 DOM（节点/端口/连线 SVG）三者一致。
 */

'use strict';

const path = require('path');
const assert = require('assert');

const repoRoot = path.join(__dirname, '..');

function loadTool(name, relPath) {
  const candidates = [
    relPath ? path.join(repoRoot, relPath) : null,
    path.join(repoRoot, '.runtime-tools', 'node_modules', name),
    path.join(process.env.TMPDIR || '/tmp', 'collab-tools', 'node_modules', name),
    name,
  ].filter(Boolean);
  let lastErr;
  for (const c of candidates) {
    try {
      return require(c);
    } catch (err) {
      lastErr = err;
    }
  }
  throw new Error(`无法加载 ${name}（尝试过 ${candidates.join(', ')}）：${lastErr && lastErr.message}`);
}

const { JSDOM } = loadTool('jsdom', '.runtime-tools/node_modules/jsdom');
const esbuild = loadTool('esbuild', '.runtime-tools/node_modules/esbuild');

/* ---------------- jsdom 环境（与 task_support/runtime_smoke.cjs 同法） ---------------- */

const dom = new JSDOM(
  '<!doctype html><html><body></body></html>',
  { url: 'https://collab-verify.test/', pretendToBeVisual: true }
);
for (const k of [
  'window', 'document', 'navigator', 'Element', 'HTMLElement', 'HTMLInputElement',
  'HTMLSelectElement', 'HTMLTextAreaElement', 'Node', 'Event', 'CustomEvent', 'MouseEvent',
  'KeyboardEvent', 'MutationObserver', 'getComputedStyle', 'requestAnimationFrame',
  'cancelAnimationFrame', 'ShadowRoot', 'NodeList', 'HTMLCollection', 'SVGElement',
  'DOMParser', 'addEventListener', 'removeEventListener',
]) {
  if (dom.window[k]) {
    Object.defineProperty(globalThis, k, {
      value: typeof dom.window[k] === 'function' &&
        ['getComputedStyle', 'requestAnimationFrame', 'cancelAnimationFrame', 'addEventListener', 'removeEventListener'].includes(k)
        ? dom.window[k].bind(dom.window)
        : dom.window[k],
      configurable: true,
      writable: true,
    });
  }
}
global.ResizeObserver = class { observe() {} unobserve() {} disconnect() {} };
dom.window.matchMedia = () => ({ matches: false, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {} });
dom.window.scrollTo = () => {};

/* ---------------- 打包真实 Drawflow + 协同层 ---------------- */

const bundle = esbuild.buildSync({
  stdin: {
    contents: [
      `export { default as Drawflow } from ${JSON.stringify(path.join(repoRoot, 'src', 'drawflow.js'))};`,
      `export * from ${JSON.stringify(path.join(repoRoot, 'src', 'collab.js'))};`,
    ].join('\n'),
    resolveDir: repoRoot,
    sourcefile: 'collab-verify-entry.js',
    loader: 'js',
  },
  bundle: true,
  platform: 'node',
  format: 'cjs',
  write: false,
  target: 'es2018',
  logLevel: 'silent',
});
const moduleExports = { exports: {} };
new Function('module', 'exports', 'require', bundle.outputFiles[0].text)(
  moduleExports, moduleExports.exports,
  (id) => { throw new Error(`验证打包产物出现意外 require: ${id}`); }
);
const { Drawflow, DrawflowCollab, CollabSession, OP_TYPE, COLLAB_CODE, edgeKeyOf } = moduleExports.exports;

/* ---------------- 测试小框架 ---------------- */

const results = [];
async function scenario(name, fn) {
  const started = Date.now();
  try {
    await fn();
    results.push({ name, ok: true, ms: Date.now() - started });
    console.log(`  ✅ ${name} (${Date.now() - started}ms)`);
  } catch (err) {
    results.push({ name, ok: false, ms: Date.now() - started, err });
    console.log(`  ❌ ${name}`);
    console.log(String(err && err.stack || err).split('\n').slice(0, 6).map((l) => `     ${l}`).join('\n'));
  }
}
const tick = () => new Promise((resolve) => setTimeout(resolve, 0));

function makeOp(opId, actorId, actorSeq, type, payload = {}, deps = []) {
  return { opId, actorId, actorSeq, deps: deps.slice(), type, ...payload };
}

function makeEditor(actorId) {
  const container = document.createElement('div');
  container.style.width = '900px';
  container.style.height = '640px';
  document.body.appendChild(container);
  const df = new Drawflow(container);
  df.start();
  const collab = new DrawflowCollab(df, { actorId });
  return { actorId, container, df, collab };
}

/** 手动释放队列：from 的本地操作进入 queue，由测试决定何时投递给 to */
function link(from, to) {
  const queue = [];
  from.collab.onLocalOperation((op) => queue.push(op));
  return {
    queue,
    flushOne() {
      const op = queue.shift();
      if (!op) return null;
      return { op, res: to.collab.applyRemote(op) };
    },
    flushAll() {
      const out = [];
      while (queue.length) {
        const op = queue.shift();
        out.push({ op, res: to.collab.applyRemote(op) });
      }
      return out;
    },
  };
}

function assertConsistent(ed, label) {
  const report = ed.collab.inspect();
  assert(report.consistent,
    `[${label}] 三层一致性失败：\n  - ${report.issues.join('\n  - ')}\n  counts=${JSON.stringify(report.counts)}`);
  return report;
}

function signature(ed) {
  const g = ed.collab.session.getGraph();
  return JSON.stringify({
    nodes: g.nodes.map((n) => [n.id, n.pos_x, n.pos_y, n.inputs.join('|'), n.outputs.join('|')]).sort(),
    ports: g.ports.map((p) => [p.id, p.nodeId, p.kind]).sort(),
    conns: g.connections.map((c) => [c.id, c.outPort, c.inPort]).sort(),
    tombNodes: [...ed.collab.session.tombstones.nodes.keys()].sort(),
    tombPorts: [...ed.collab.session.tombstones.ports.keys()].sort(),
    tombConns: [...ed.collab.session.tombstones.conns.keys()].sort(),
  });
}

/** 收敛判定只看存活图与冲突相关的节点/端口墓碑（连线墓碑是否产生取决于到达顺序） */
function convergenceSignature(ed) {
  const g = ed.collab.session.getGraph();
  return JSON.stringify({
    nodes: g.nodes.map((n) => [n.id, n.pos_x, n.pos_y, n.inputs.join('|'), n.outputs.join('|')]).sort(),
    ports: g.ports.map((p) => [p.id, p.nodeId, p.kind]).sort(),
    conns: g.connections.map((c) => [c.id, c.outPort, c.inPort]).sort(),
    tombNodes: [...ed.collab.session.tombstones.nodes.keys()].sort(),
    tombPorts: [...ed.collab.session.tombstones.ports.keys()].sort(),
  });
}

const edgeSelector = (c) =>
  `.connection.node_in_node-${c.inNode}.node_out_node-${c.outNode}.${c.outPort}.${c.inPort}`;

async function main() {
/* ================================================================== */
/* S0 原单人模式不生成协同操作                                          */
/* ================================================================== */
await scenario('S0 单人模式：纯 Drawflow 增删连不产生任何协同操作', () => {
  // 适配层是显式组合的：src/drawflow.js 不引用 collab
  const drawflowSource = require('fs').readFileSync(path.join(repoRoot, 'src', 'drawflow.js'), 'utf8');
  assert(!/collab/i.test(drawflowSource), 'src/drawflow.js 不应包含 collab 引用（单人路径保持原样）');

  const container = document.createElement('div');
  document.body.appendChild(container);
  const df = new Drawflow(container);
  df.start();

  const n1 = df.addNode('single', 1, 1, 10, 10, '', '<div class="solo">A</div>', { label: 'A' });
  const n2 = df.addNode('single', 1, 1, 240, 10, '', '<div class="solo">B</div>', { label: 'B' });
  df.addConnection(n1, n2, 'output_1', 'input_1');
  assert.strictEqual(df.container.querySelectorAll('svg.connection').length, 1, '单人模式应画出 1 条连线');

  df.removeNodeId(`node-${n2}`);
  const exported = df.export();
  const data = exported.drawflow.Home.data;
  assert(!data[n2], '被删除节点不应在导出数据中');
  assert(data[n1], '保留节点应存在');
  assert.strictEqual(data[n1].outputs.output_1.connections.length, 0, '级联删除后输出端登记应清空');
  assert.strictEqual(df.container.querySelectorAll('svg.connection').length, 0, '级联删除后画布连线应移除');

  // 未挂载 DrawflowCollab 的实例上不存在协同接口，也没有任何 session 被创建
  assert.strictEqual(typeof df.applyRemote, 'undefined');
  assert.strictEqual(typeof df.onLocalOperation, 'undefined');
});

/* ================================================================== */
/* S1 重复消息                                                          */
/* ================================================================== */
await scenario('S1 重复到达：同一 opId 只应用一次（含跨对象同 id）', () => {
  const ed = makeEditor('receiver-dup');
  const opAdd = makeOp('dup-node-1', 'actor-a', 1, OP_TYPE.NODE_ADD, {
    node: { id: 'N_DUP', name: 'Dup', html: '<div>DUP</div>', pos_x: 10, pos_y: 20,
      inputs: [{ id: 'P_DUP_IN' }], outputs: [{ id: 'P_DUP_OUT' }] },
  });

  const r1 = ed.collab.applyRemote(opAdd);
  assert.strictEqual(r1.status, COLLAB_CODE.APPLIED);
  const r2 = ed.collab.applyRemote(opAdd);
  assert.strictEqual(r2.status, COLLAB_CODE.DUPLICATE);
  const r3 = ed.collab.applyRemote(JSON.parse(JSON.stringify(opAdd)));
  assert.strictEqual(r3.status, COLLAB_CODE.DUPLICATE, '深拷贝的同 opId 仍应去重');

  assert.strictEqual(ed.collab.session.processedCount(), 1);
  assert.strictEqual(ed.container.querySelectorAll('#node-N_DUP').length, 1, '画布只能有一个节点');
  assert.strictEqual(ed.container.querySelectorAll('[data-port-id="P_DUP_IN"]').length, 1);
  assert.strictEqual(ed.container.querySelectorAll('[data-port-id="P_DUP_OUT"]').length, 1);
  assertConsistent(ed, 'S1');
});

/* ================================================================== */
/* S2 乱序 + 依赖暂存                                                   */
/* ================================================================== */
await scenario('S2 乱序到达：缺依赖暂存，补齐后链式释放，最终图一致', () => {
  const ed = makeEditor('receiver-ooo');

  const nSrc = makeOp('oo-n-src', 'actor-a', 1, OP_TYPE.NODE_ADD, {
    node: { id: 'N_OO_S', name: 'Src', html: '<div>S</div>', pos_x: 0, pos_y: 0 },
  });
  const nDst = makeOp('oo-n-dst', 'actor-a', 2, OP_TYPE.NODE_ADD, {
    node: { id: 'N_OO_D', name: 'Dst', html: '<div>D</div>', pos_x: 260, pos_y: 0 },
  });
  const pOut = makeOp('oo-p-out', 'actor-a', 3, OP_TYPE.PORT_ADD,
    { nodeId: 'N_OO_S', kind: 'out', portId: 'POUT_OO' }, ['oo-n-src']);
  const pIn = makeOp('oo-p-in', 'actor-a', 4, OP_TYPE.PORT_ADD,
    { nodeId: 'N_OO_D', kind: 'in', portId: 'PIN_OO' }, ['oo-n-dst']);
  const conn = makeOp('oo-c1', 'actor-b', 1, OP_TYPE.CONN_ADD,
    { outNode: 'N_OO_S', outPort: 'POUT_OO', inNode: 'N_OO_D', inPort: 'PIN_OO' },
    ['oo-p-out', 'oo-p-in']);

  // 固定乱序投递：连线 -> 输出端口 -> 输入端口 -> 目的节点 -> 源节点
  const rConnFirst = ed.collab.applyRemote(conn);
  assert.strictEqual(rConnFirst.status, COLLAB_CODE.STAGED, '连线缺端口依赖应暂存');
  assert.deepStrictEqual(rConnFirst.missing.sort(), ['oo-p-in', 'oo-p-out']);

  // 暂存中的消息重复到达也算重复，不重复入队
  const connDup = ed.collab.applyRemote(conn);
  assert.strictEqual(connDup.status, COLLAB_CODE.DUPLICATE);

  const rPOut = ed.collab.applyRemote(pOut);
  assert.strictEqual(rPOut.status, COLLAB_CODE.STAGED, '端口缺节点依赖应暂存');
  const rPIn = ed.collab.applyRemote(pIn);
  assert.strictEqual(rPIn.status, COLLAB_CODE.STAGED);

  const rNDst = ed.collab.applyRemote(nDst);
  assert.strictEqual(rNDst.status, COLLAB_CODE.APPLIED);
  assert.ok(rNDst.drained.some((d) => d.op.opId === 'oo-p-in'), '目的节点到达后应释放其端口');

  const rNSrc = ed.collab.applyRemote(nSrc);
  assert.strictEqual(rNSrc.status, COLLAB_CODE.APPLIED);
  const drainedIds = rNSrc.drained.map((d) => d.op.opId);
  assert.ok(drainedIds.includes('oo-p-out'), '源节点到达后应释放输出端口');
  assert.ok(drainedIds.includes('oo-c1'), '两端口齐备后应释放连线');
  assert.strictEqual(ed.collab.session.stagedCount(), 0, '暂存队列最终应清空');
  assert.strictEqual(ed.collab.session.processedCount(), 5);

  const g = ed.collab.session.getGraph();
  assert.strictEqual(g.nodes.length, 2);
  assert.strictEqual(g.ports.length, 2);
  assert.strictEqual(g.connections.length, 1);
  const c = g.connections[0];
  assert.strictEqual(c.outPort, 'POUT_OO');
  assert.strictEqual(c.inPort, 'PIN_OO');

  // 两端登记 + 画布 SVG
  const data = ed.df.drawflow.drawflow.Home.data;
  assert.ok(data['N_OO_S'].outputs.POUT_OO.connections.some((r) => r.node === 'N_OO_D' && r.output === 'PIN_OO'),
    '输出端登记缺失');
  assert.ok(data['N_OO_D'].inputs.PIN_OO.connections.some((r) => r.node === 'N_OO_S' && r.input === 'POUT_OO'),
    '输入端登记缺失');
  assert.ok(ed.container.querySelector(edgeSelector(c)), '画布连线 SVG 缺失');
  assertConsistent(ed, 'S2');
});

/* ================================================================== */
/* S3 并发删端口 + 加连线（删除获胜，两种顺序收敛）                       */
/* ================================================================== */
await scenario('S3 并发冲突：删端口 vs 加连线，删除获胜且无幽灵边（两种到达顺序）', () => {
  const setup = (ed, prefix) => {
    const n1 = makeOp(`${prefix}-n1`, 'actor-a', 1, OP_TYPE.NODE_ADD, {
      node: { id: 'N_CF1', name: 'CF1', html: '<div>CF1</div>', pos_x: 0, pos_y: 0,
        outputs: [{ id: 'PO_CF1' }] },
    });
    const n2 = makeOp(`${prefix}-n2`, 'actor-a', 2, OP_TYPE.NODE_ADD, {
      node: { id: 'N_CF2', name: 'CF2', html: '<div>CF2</div>', pos_x: 220, pos_y: 0,
        inputs: [{ id: 'PI_CF2' }] },
    });
    ed.collab.applyRemote(n1);
    ed.collab.applyRemote(n2);
  };

  const delPort = (prefix) => makeOp(`${prefix}-del`, 'actor-a', 10, OP_TYPE.PORT_REMOVE,
    { nodeId: 'N_CF2', portId: 'PI_CF2' }, [`${prefix}-n2`]);
  const addEdge = (prefix) => makeOp(`${prefix}-edge`, 'actor-b', 11, OP_TYPE.CONN_ADD,
    { outNode: 'N_CF1', outPort: 'PO_CF1', inNode: 'N_CF2', inPort: 'PI_CF2' },
    [`${prefix}-n1`, `${prefix}-n2`]);

  // 副本 1：先加边（边登记 + 上画布），后删端口（级联删边）
  const ed1 = makeEditor('cf-order-edge-first');
  setup(ed1, 'cf1');
  const edgeOp1 = addEdge('cf1');
  const delOp1 = delPort('cf1');
  const rEdge = ed1.collab.applyRemote(edgeOp1);
  assert.strictEqual(rEdge.status, COLLAB_CODE.APPLIED);
  assert.strictEqual(ed1.collab.session.getGraph().connections.length, 1, '加边后应有 1 条连接');
  assertConsistent(ed1, 'S3-edge-first-before-delete');

  const rDel = ed1.collab.applyRemote(delOp1);
  assert.strictEqual(rDel.status, COLLAB_CODE.APPLIED);
  assert.ok(rDel.effects.some((e) => e.kind === 'conn.remove'), '删端口应级联产生 conn.remove 效果');

  // 副本 2：先删端口（墓碑），后加边（必须被拒绝）
  const ed2 = makeEditor('cf-order-delete-first');
  setup(ed2, 'cf2');
  const rDel2 = ed2.collab.applyRemote(delPort('cf2'));
  assert.strictEqual(rDel2.status, COLLAB_CODE.APPLIED);
  const rEdge2 = ed2.collab.applyRemote(addEdge('cf2'));
  assert.strictEqual(rEdge2.status, COLLAB_CODE.APPLIED, '操作本身已处理（去重集合）');
  const rejectEffect = rEdge2.effects[0];
  assert.strictEqual(rejectEffect.kind, 'conn.rejected');
  assert.strictEqual(rejectEffect.code, COLLAB_CODE.ENDPOINT_DELETED, '应返回公开冲突码 endpoint-deleted');

  // 两个副本的存活图与冲突墓碑必须完全收敛（操作乱序最终得到同样图）
  const sig1 = convergenceSignature(ed1);
  const sig2 = convergenceSignature(ed2);
  assert.strictEqual(sig1, sig2, `两种到达顺序最终图不一致：\n${sig1}\nvs\n${sig2}`);

  for (const [ed, label] of [[ed1, 'S3-order-edge-first'], [ed2, 'S3-order-delete-first']]) {
    const g = ed.collab.session.getGraph();
    assert.strictEqual(g.connections.length, 0, `${label}: 冲突后不应有存活连线`);
    assert.strictEqual(g.ports.some((p) => p.id === 'PI_CF2'), false, `${label}: 被删端口不应存活`);
    assert.ok(ed.collab.session.tombstones.ports.has('PI_CF2'), `${label}: 应保留端口墓碑（删除获胜依据）`);

    const data = ed.df.drawflow.drawflow.Home.data;
    assert.strictEqual(data['N_CF1'].outputs.PO_CF1.connections.length, 0, `${label}: 输出端不得有残留登记`);
    assert(!data['N_CF2'].inputs.PI_CF2, `${label}: 被删输入端口数据键应移除`);
    assert.strictEqual(ed.container.querySelectorAll(edgeSelector({ outNode: 'N_CF1', outPort: 'PO_CF1', inNode: 'N_CF2', inPort: 'PI_CF2' })).length, 0,
      `${label}: 画布不得存在幽灵连线 SVG`);
    assert.strictEqual(ed.container.querySelectorAll('[data-port-id="PI_CF2"]').length, 0, `${label}: 被删端口 DOM 应移除`);
    assertConsistent(ed, label);
  }
  // 先加边后删端口的副本：边曾登记，级联删除后应留下连线墓碑
  assert.ok(ed1.collab.session.tombstones.conns.has(edgeKeyOf('PO_CF1', 'PI_CF2')), 'edge-first 副本应保留级联删除的连线墓碑');
});

/* ================================================================== */
/* S4 并发移动决胜（纯 session，两种顺序）                              */
/* ================================================================== */
await scenario('S4 并发移动同一节点：actorSeq 再 actorId 固定决胜，乱序同结果', () => {
  /**
   * 对一组并发移动（low rank / high rank，均只依赖节点新增）验证：
   *  - 无论谁先到达，最终位置都是 rank 胜者；
   *  - 败者后到时其归约结果带 node.move-conflict 且不覆盖位置；
   *  - 胜者后到时直接覆盖先到的低位移动（同样收敛）。
   */
  const runRankCase = (caseName, lowOp, highOp, expectedPos) => {
    const nodeId = 'NM_' + caseName;
    const addOp = makeOp('r-add-' + caseName, 'seed', 1, OP_TYPE.NODE_ADD, {
      node: { id: nodeId, pos_x: 0, pos_y: 0 },
    });

    // 顺序 A：low 先到（生效），high 后到（rank 更高，覆盖）
    const s1 = new CollabSession({ actorId: 'rank-tester-a' });
    s1.applyRemote(addOp);
    const rLowFirst = s1.applyRemote(lowOp);
    const rHighSecond = s1.applyRemote(highOp);
    assert.strictEqual(s1.graph.nodes.get(nodeId).pos_x, expectedPos, `${caseName} low->high 顺序应收敛到 ${expectedPos}`);
    assert.ok(!(rLowFirst.effects || []).some((e) => e.kind === 'node.move-conflict'), '先到的低位移动在当时应生效');
    assert.ok(!(rHighSecond.effects || []).some((e) => e.kind === 'node.move-conflict'), 'rank 更高的后到移动应直接取胜');

    // 顺序 B：high 先到（治理者），low 后到（并发决胜落败，冲突效果且不改位置）
    const s2 = new CollabSession({ actorId: 'rank-tester-b' });
    s2.applyRemote(addOp);
    s2.applyRemote(highOp);
    const rLowSecond = s2.applyRemote(lowOp);
    assert.strictEqual(s2.graph.nodes.get(nodeId).pos_x, expectedPos, `${caseName} high->low 顺序应收敛到 ${expectedPos}`);
    const conflict = (rLowSecond.effects || []).find((e) => e.kind === 'node.move-conflict');
    assert.ok(conflict, `${caseName} 败者后到应产生 node.move-conflict`);
    assert.strictEqual(conflict.winnerOpId, highOp.opId, '冲突效果应指明胜者 opId');
  };

  // seq 优先：act-z seq1(pos10) vs act-a seq2(pos20) => actorSeq 大者胜（与 actorId 字典序无关）
  runRankCase(
    'seq',
    makeOp('r-mz', 'act-z', 1, OP_TYPE.NODE_MOVE, { nodeId: 'NM_seq', pos_x: 10, pos_y: 1 }, ['r-add-seq']),
    makeOp('r-ma', 'act-a', 2, OP_TYPE.NODE_MOVE, { nodeId: 'NM_seq', pos_x: 20, pos_y: 2 }, ['r-add-seq']),
    20
  );

  // seq 相同 => actorId 字典序大者胜：actor-b(pos22) > actor-a(pos11)
  runRankCase(
    'id',
    makeOp('t-a', 'actor-a', 1, OP_TYPE.NODE_MOVE, { nodeId: 'NM_id', pos_x: 11, pos_y: 1 }, ['r-add-id']),
    makeOp('t-b', 'actor-b', 1, OP_TYPE.NODE_MOVE, { nodeId: 'NM_id', pos_x: 22, pos_y: 2 }, ['r-add-id']),
    22
  );
});

/* ================================================================== */
/* S5 拖动中远端更新 + 松手提交依赖 + 两实例收敛                          */
/* ================================================================== */
await scenario('S5 拖动中收到远端移动：共享模型先更新、本地预览保留、节点不重建；松手提交带依赖并收敛', () => {
  const A = makeEditor('actor-a');
  const B = makeEditor('actor-b');
  const linkAB = link(A, B); // A 本地操作 -> 手动队列 -> B
  const linkBA = link(B, A); // B 本地操作 -> 手动队列 -> A

  const addRes = A.collab.addNode({
    id: 'N_DRAG', name: 'Drag', html: '<div>DragNode</div>', pos_x: 100, pos_y: 100,
    inputs: [{ id: 'PI_DRAG' }], outputs: [{ id: 'PO_DRAG' }],
  });
  const addOp = addRes.op;
  assert.strictEqual(addOp.actorId, 'actor-a');
  linkAB.flushAll();
  assertConsistent(A, 'S5-A-after-add');
  assertConsistent(B, 'S5-B-after-add');

  const nodeEl = A.container.querySelector('#node-N_DRAG');
  assert.ok(nodeEl, 'A 画布应存在被拖动节点');
  const elBefore = nodeEl;

  // 模拟用户在 A 上按下并拖动到 (140,120)（Drawflow 拖动循环会写 style 与模型）
  A.df.drag = true;
  A.df.ele_selected = nodeEl;
  nodeEl.style.left = '140px';
  nodeEl.style.top = '120px';
  A.df.drawflow.drawflow.Home.data['N_DRAG'].pos_x = 140;
  A.df.drawflow.drawflow.Home.data['N_DRAG'].pos_y = 120;

  // B 端产生一个远端移动并经“手动队列”投递给 A（拖动进行中到达）
  const bMove = B.collab.commitLocalMove('N_DRAG', 300, 260);
  const bMoveOp = bMove.op;
  assert.ok(bMoveOp.deps.includes(addOp.opId), 'B 的移动应基于已知 add 依赖');
  const delivered = linkBA.flushAll();
  assert.strictEqual(delivered.length, 1);
  assert.strictEqual(delivered[0].res.status, COLLAB_CODE.APPLIED);

  // 共享模型已先更新为远端决胜位置
  const shared = A.collab.session.graph.nodes.get('N_DRAG');
  assert.strictEqual(shared.pos_x, 300, '拖动中远端移动应更新共享模型 x');
  assert.strictEqual(shared.pos_y, 260, '拖动中远端移动应更新共享模型 y');
  // 本地预览保留：DOM 位置与 Drawflow 拖动模型不被远端改写
  assert.strictEqual(nodeEl.style.left, '140px', '本地拖动预览 left 不应被远端覆盖');
  assert.strictEqual(nodeEl.style.top, '120px', '本地拖动预览 top 不应被远端覆盖');
  assert.strictEqual(A.df.drawflow.drawflow.Home.data['N_DRAG'].pos_x, 140, '拖动中的 Drawflow 模型保持本地预览');
  assert.strictEqual(A.container.querySelector('#node-N_DRAG'), elBefore, '不得重建节点 DOM（交互句柄必须保留）');

  // 松手前最后一次 mousemove 已把预览带到 (150,130)；nodeMoved -> commitLocalMove
  nodeEl.style.left = '150px';
  nodeEl.style.top = '130px';
  A.df.drawflow.drawflow.Home.data['N_DRAG'].pos_x = 150;
  A.df.drawflow.drawflow.Home.data['N_DRAG'].pos_y = 130;
  const commit = A.collab.commitLocalMove('N_DRAG', 150, 130);
  const commitOp = commit.op;
  assert.ok(commitOp.deps.includes(bMoveOp.opId),
    '松手提交的新移动必须依赖拖动期间已知的远端移动 opId（因果后继，而非并发决胜）');
  // 模拟 dragEnd 复位
  A.df.drag = false;
  A.df.ele_selected = null;

  // A 的松手移动经队列释放到 B
  const toB = linkAB.flushAll();
  assert.ok(toB.some((d) => d.op.opId === commitOp.opId));
  for (const d of toB) assert.strictEqual(d.res.status, COLLAB_CODE.APPLIED, `A->B 操作应应用：${d.op.opId}`);

  // 两实例收敛到 A 的因果后继位置 (150,130)
  assert.strictEqual(A.collab.session.graph.nodes.get('N_DRAG').pos_x, 150);
  assert.strictEqual(B.collab.session.graph.nodes.get('N_DRAG').pos_x, 150);
  assert.strictEqual(B.collab.session.graph.nodes.get('N_DRAG').pos_y, 130);
  assert.strictEqual(B.df.drawflow.drawflow.Home.data['N_DRAG'].pos_x, 150, 'B 的 Drawflow 模型应同步');
  assert.strictEqual(B.container.querySelector('#node-N_DRAG').style.left, '150px', 'B 画布位置应同步');
  assert.strictEqual(A.container.querySelector('#node-N_DRAG'), elBefore, 'A 节点元素始终未被重建');
  assert.strictEqual(A.container.querySelector('#node-N_DRAG').style.left, '150px');

  assertConsistent(A, 'S5-A-final');
  assertConsistent(B, 'S5-B-final');
  assert.strictEqual(signature(A), signature(B), 'S5 两实例规范图应完全一致');
});

/* ================================================================== */
/* S6 本地撤销序列                                                       */
/* ================================================================== */
await scenario('S6 本地撤销：远端依赖拒绝并返回原因；安全撤销成功同步；重复拒绝', () => {
  const A = makeEditor('u-a');
  const B = makeEditor('u-b');
  const AtoB = link(A, B);
  const BtoA = link(B, A);

  // 1) A 新增节点 N_U（带两个稳定端口）——A 栈顶最后一笔
  const uAdd = A.collab.addNode({
    id: 'N_U', name: 'UndoNode', html: '<div>U</div>', pos_x: 50, pos_y: 50,
    inputs: [{ id: 'PI_U' }], outputs: [{ id: 'PO_U' }],
  });
  assert.strictEqual(uAdd.op.actorSeq, 1);
  AtoB.flushAll();
  assertConsistent(A, 'S6-A-add');
  assertConsistent(B, 'S6-B-add');

  // 2) B 新增 N_U2（带 PI_U2 / PO_U2）并与 A 的 PI_U 连线（远端依赖 N_U）
  B.collab.addNode({
    id: 'N_U2', name: 'UndoPeer', html: '<div>U2</div>', pos_x: 260, pos_y: 50,
    inputs: [{ id: 'PI_U2' }], outputs: [{ id: 'PO_U2' }],
  });
  BtoA.flushAll();
  const remoteConn = B.collab.addConnection({
    outNode: 'N_U2', outPort: 'PO_U2', inNode: 'N_U', inPort: 'PI_U',
  });
  BtoA.flushAll();
  assertConsistent(A, 'S6-A-remote-conn');
  assertConsistent(B, 'S6-B-remote-conn');

  // 3) A 尝试撤销最后一笔（node.add N_U）-> 必须被公开规则拒绝
  const undoBlocked = A.collab.undoLocal();
  assert.strictEqual(undoBlocked.ok, false);
  assert.strictEqual(undoBlocked.code, COLLAB_CODE.UNDO_BLOCKED_REMOTE_DEPENDENCY);
  assert.ok(Array.isArray(undoBlocked.blocking) && undoBlocked.blocking.length >= 1, '应返回阻塞依赖列表');
  const blocker = undoBlocked.blocking.find((b) => b.kind === 'connection');
  assert.ok(blocker, '阻塞原因应包含连线依赖');
  assert.strictEqual(blocker.actorId, 'u-b', '阻塞方应为远端参与者 u-b');
  assert.strictEqual(blocker.opId, remoteConn.op.opId, '阻塞应定位到远端连线操作');
  assert.ok(/依赖|悬挂/.test(undoBlocked.reason), '拒绝原因应为可读中文说明');

  // 拒绝后什么都没改：节点、连线、两端登记、画布依旧
  assert.ok(A.collab.session.graph.nodes.has('N_U'), '拒绝撤销后 N_U 仍在共享图');
  assert.ok(A.container.querySelector('#node-N_U'), '拒绝撤销后节点画布仍在');
  assert.ok(A.collab.session.getGraph().connections.some((c) => c.id === edgeKeyOf('PO_U2', 'PI_U')), '远端连线仍在');
  assertConsistent(A, 'S6-A-after-blocked-undo');
  assertConsistent(B, 'S6-B-after-blocked-undo');
  assert.strictEqual(A.collab.session.localHistory.length, 1, '被拒绝的撤销不应弹出历史栈');

  // 4) A 自己移动 N_U 到 (120,90)，然后撤销这笔移动 -> 成功回到 (50,50)
  A.collab.commitLocalMove('N_U', 120, 90);
  AtoB.flushAll();
  assert.strictEqual(A.collab.session.graph.nodes.get('N_U').pos_x, 120);
  const undoMove = A.collab.undoLocal();
  assert.strictEqual(undoMove.ok, true, `移动撤销应成功：${JSON.stringify(undoMove)}`);
  assert.strictEqual(A.collab.session.localHistory.length, 1, '移动条目弹出后栈顶应回到节点新增');
  assert.strictEqual(A.collab.session.localHistory[0].opId, uAdd.op.opId, '栈顶应仍是 N_U 的新增操作');
  assert.strictEqual(undoMove.inverseOp.type, OP_TYPE.NODE_MOVE);
  assert.strictEqual(undoMove.inverseOp.pos_x, 50, '移动撤销应恢复到操作前 x');
  assert.strictEqual(undoMove.inverseOp.pos_y, 50);
  const invToB = AtoB.flushAll();
  assert.ok(invToB.some((d) => d.op.opId === undoMove.inverseOp.opId), '撤销补偿操作应经队列同步到 B');
  assert.strictEqual(A.collab.session.graph.nodes.get('N_U').pos_x, 50, 'A 位置恢复');
  assert.strictEqual(B.collab.session.graph.nodes.get('N_U').pos_x, 50, 'B 位置同步恢复');
  assert.strictEqual(B.container.querySelector('#node-N_U').style.left, '50px');
  assertConsistent(A, 'S6-A-after-move-undo');
  assertConsistent(B, 'S6-B-after-move-undo');

  // 5) A 新增一条自己的连线 PO_U -> PI_U2，随后撤销 -> 成功删除并同步
  const aConn = A.collab.addConnection({
    outNode: 'N_U', outPort: 'PO_U', inNode: 'N_U2', inPort: 'PI_U2',
  });
  AtoB.flushAll();
  const edgeA = edgeKeyOf('PO_U', 'PI_U2');
  assert.ok(A.collab.session.getGraph().connections.some((c) => c.id === edgeA));
  assertConsistent(A, 'S6-A-before-conn-undo');
  assertConsistent(B, 'S6-B-before-conn-undo');

  const undoConn = A.collab.undoLocal();
  assert.strictEqual(undoConn.ok, true, `连线撤销应成功：${JSON.stringify(undoConn)}`);
  assert.strictEqual(undoConn.inverseOp.type, OP_TYPE.CONN_REMOVE);
  AtoB.flushAll();
  assert.strictEqual(A.collab.session.getGraph().connections.some((c) => c.id === edgeA), false, 'A 的连线应已撤销');
  assert.strictEqual(B.collab.session.getGraph().connections.some((c) => c.id === edgeA), false, 'B 的连线应同步撤销');
  assert.strictEqual(A.container.querySelectorAll(edgeSelector({ outNode: 'N_U', outPort: 'PO_U', inNode: 'N_U2', inPort: 'PI_U2' })).length, 0);
  assert.strictEqual(B.container.querySelectorAll(edgeSelector({ outNode: 'N_U', outPort: 'PO_U', inNode: 'N_U2', inPort: 'PI_U2' })).length, 0);
  // 远端那条依赖连线不受影响
  assert.ok(A.collab.session.getGraph().connections.some((c) => c.id === edgeKeyOf('PO_U2', 'PI_U')), '远端连线必须保留');
  assertConsistent(A, 'S6-A-after-conn-undo');
  assertConsistent(B, 'S6-B-after-conn-undo');

  // 6) 再次撤销 -> 栈顶回到 node.add N_U，仍被同一规则拒绝
  const undoBlocked2 = A.collab.undoLocal();
  assert.strictEqual(undoBlocked2.ok, false);
  assert.strictEqual(undoBlocked2.code, COLLAB_CODE.UNDO_BLOCKED_REMOTE_DEPENDENCY);
  assert.ok(A.collab.session.graph.nodes.has('N_U'));
  assertConsistent(A, 'S6-A-final');
  assertConsistent(B, 'S6-B-final');
  assert.strictEqual(signature(A), signature(B), 'S6 两实例最终收敛');

  // 7) 空撤销栈
  const fresh = makeEditor('undo-empty');
  const undoEmpty = fresh.collab.undoLocal();
  assert.strictEqual(undoEmpty.ok, false);
  assert.strictEqual(undoEmpty.code, COLLAB_CODE.UNDO_NOTHING);
});

/* ================================================================== */
/* S7 快照导出 / 重导入 / 重复安全                                       */
/* ================================================================== */
await scenario('S7 导出共享身份+已处理操作+墓碑，重新导入后重复消息仍安全且可继续', () => {
  // 复用 S6 末尾的一对实例状态：这里重建一对等价状态以独立验证快照
  const A = makeEditor('snap-a');
  const B = makeEditor('snap-b');
  const AtoB = link(A, B);
  const BtoA = link(B, A);
  A.collab.addNode({ id: 'N_S1', pos_x: 10, pos_y: 10, inputs: [{ id: 'P_S1I' }], outputs: [{ id: 'P_S1O' }] });
  AtoB.flushAll();
  B.collab.addNode({ id: 'N_S2', pos_x: 200, pos_y: 10, inputs: [{ id: 'P_S2I' }], outputs: [{ id: 'P_S2O' }] });
  BtoA.flushAll();
  B.collab.addConnection({ outNode: 'N_S2', outPort: 'P_S2O', inNode: 'N_S1', inPort: 'P_S1I' });
  BtoA.flushAll();
  // 一条被撤销的本地连线 -> 产生连线墓碑
  A.collab.addConnection({ outNode: 'N_S1', outPort: 'P_S1O', inNode: 'N_S2', inPort: 'P_S2I' });
  AtoB.flushAll();
  A.collab.undoLocal();
  AtoB.flushAll();

  const snap = A.collab.exportSnapshot();
  assert.strictEqual(snap.format, 'drawflow-collab-snapshot/1');
  assert.strictEqual(snap.graph.nodes.length, 2, '快照保存共享节点身份');
  assert.strictEqual(snap.graph.ports.length, 4, '快照保存稳定端口身份');
  assert.strictEqual(snap.graph.connections.length, 1, '快照只保存存活连线');
  assert.ok(snap.tombstones.connections.some((t) => t.id === edgeKeyOf('P_S1O', 'P_S2I')), '快照保存必要墓碑');
  assert.ok(snap.ops.length >= 5, `快照应保存已处理操作日志，实际 ${snap.ops.length}`);
  assert.strictEqual(snap.processed.length, snap.ops.length, '无暂存时所有操作都应在已处理集合中');
  assert.ok(snap.processed.includes(snap.ops[snap.ops.length - 1].opId));
  // JSON 可序列化（传输/存储前提）
  const snapJson = JSON.parse(JSON.stringify(snap));

  // 全新编辑器导入
  const G = makeEditor('snap-imported');
  const imported = G.collab.importSnapshot(snapJson);
  assert.strictEqual(imported.ok, true);
  assert.strictEqual(imported.nodeCount, 2);
  assert.strictEqual(imported.portCount, 4);
  assert.strictEqual(imported.connCount, 1);
  assertConsistent(G, 'S7-imported');
  assert.strictEqual(convergenceSignature(G), convergenceSignature(A),
    '导入重建的存活图与冲突墓碑应与导出方一致');
  assert.strictEqual(signature(G).includes('"tombConns"'), true);

  // 重放快照中的全部操作 -> 全部 duplicate，图不变
  const before = signature(G);
  let nonDuplicate = 0;
  for (const op of snapJson.ops) {
    const r = G.collab.applyRemote(op);
    if (r.status !== COLLAB_CODE.DUPLICATE) nonDuplicate++;
  }
  assert.strictEqual(nonDuplicate, 0, '重新导入后重复消息必须全部去重');
  assert.strictEqual(signature(G), before, '重放重复消息不得改变图');
  assertConsistent(G, 'S7-after-replay');

  // 导入后仍可接收全新操作
  const newOp = makeOp('snap-new-after-import', 'snap-imported', 1, OP_TYPE.NODE_ADD, {
    node: { id: 'N_S_NEW', pos_x: 400, pos_y: 400, outputs: [{ id: 'P_NEWO' }] },
  });
  const rNew = G.collab.applyRemote(newOp);
  assert.strictEqual(rNew.status, COLLAB_CODE.APPLIED);
  assertConsistent(G, 'S7-after-new-op');
  assert.ok(G.container.querySelector('#node-N_S_NEW'), '导入后新操作可继续上画布');
});

/* ================================================================== */
/* S8 Drawflow 原生事件翻译与级联压制（真实事件总线）                    */
/* ================================================================== */
await scenario('S8 原生交互接线：nodeMoved/connectionCreated 翻译为 op；节点删除级联边不重复发 op', async () => {
  // 8a nodeMoved -> 本地移动 op
  const W = makeEditor('wire-move');
  W.collab.addNode({ id: 'N_W', pos_x: 10, pos_y: 10, outputs: [{ id: 'PO_W' }] });
  W.df.drawflow.drawflow.Home.data['N_W'].pos_x = 77;
  W.df.drawflow.drawflow.Home.data['N_W'].pos_y = 88;
  W.df.dispatch('nodeMoved', 'N_W');
  const moveEntry = W.collab.session.localHistory[W.collab.session.localHistory.length - 1];
  assert.strictEqual(moveEntry.type, OP_TYPE.NODE_MOVE);
  assert.strictEqual(moveEntry.op.pos_x, 77);
  assert.strictEqual(moveEntry.op.pos_y, 88);
  assertConsistent(W, 'S8a');

  // 8b connectionCreated 事件 -> conn.add -> 适配器补登记两端 + SVG
  W.collab.addNode({ id: 'N_W2', pos_x: 200, pos_y: 10, inputs: [{ id: 'PI_W2' }] });
  W.df.dispatch('connectionCreated', {
    output_id: 'N_W', input_id: 'N_W2', output_class: 'PO_W', input_class: 'PI_W2',
  });
  await tick();
  assert.ok(W.collab.session.getGraph().connections.some((c) => c.outPort === 'PO_W' && c.inPort === 'PI_W2'),
    'connectionCreated 应翻译为 conn.add');
  assertConsistent(W, 'S8b');

  // 8c 节点删除级联：先派发两条 connectionRemoved（Drawflow.removeConnectionNodeId 的行为），
  // 再派发 nodeRemoved；微任务批处理应压制级联边 op，只保留一个 node.remove
  const X = makeEditor('wire-cascade');
  X.collab.addNode({ id: 'N_C', pos_x: 0, pos_y: 0, inputs: [{ id: 'PC_IN' }], outputs: [{ id: 'PC_OUT' }] });
  X.collab.addNode({ id: 'N_D', pos_x: 200, pos_y: 0, inputs: [{ id: 'PD_IN' }], outputs: [{ id: 'PD_OUT' }] });
  X.collab.addConnection({ outNode: 'N_C', outPort: 'PC_OUT', inNode: 'N_D', inPort: 'PD_IN' });
  X.collab.addConnection({ outNode: 'N_D', outPort: 'PD_OUT', inNode: 'N_C', inPort: 'PC_IN' });
  assertConsistent(X, 'S8c-before');

  X.df.dispatch('connectionRemoved', { output_id: 'N_C', input_id: 'N_D', output_class: 'PC_OUT', input_class: 'PD_IN' });
  X.df.dispatch('connectionRemoved', { output_id: 'N_D', input_id: 'N_C', output_class: 'PD_OUT', input_class: 'PC_IN' });
  X.df.dispatch('nodeRemoved', 'N_C');
  await tick();

  const types = X.collab.session.localHistory.map((h) => h.type);
  assert.ok(types.includes(OP_TYPE.NODE_REMOVE), '应有 node.remove 逻辑操作');
  assert.ok(!types.includes(OP_TYPE.CONN_REMOVE), `节点级联删除不应产生独立 conn.remove op，历史=${types.join(',')}`);
  assert.ok(!X.collab.session.graph.nodes.has('N_C'), 'N_C 应从共享图移除');
  assert.ok(X.collab.getGraph().ports.some((p) => p.id === 'PD_OUT'), '无关节点 N_D 端口保留');
  assertConsistent(X, 'S8c-after');
});

/* ================================================================== */
/* S9 删除撤销：节点/端口删除后撤销，完整恢复身份与级联连线               */
/* ================================================================== */
await scenario('S9 撤销删除操作：node.remove / port.remove 的反向批完整恢复图与画布', () => {
  const E = makeEditor('undo-delete');
  const localOps = [];
  E.collab.onLocalOperation((op) => localOps.push(op));

  E.collab.addNode({ id: 'N_RM', pos_x: 60, pos_y: 60, inputs: [{ id: 'RM_IN' }], outputs: [{ id: 'RM_OUT' }] });
  E.collab.addNode({ id: 'N_PEER', pos_x: 320, pos_y: 60, inputs: [{ id: 'PEER_IN' }], outputs: [{ id: 'PEER_OUT' }] });
  E.collab.addConnection({ outNode: 'N_RM', outPort: 'RM_OUT', inNode: 'N_PEER', inPort: 'PEER_IN' });
  E.collab.addConnection({ outNode: 'N_PEER', outPort: 'PEER_OUT', inNode: 'N_RM', inPort: 'RM_IN' });
  assertConsistent(E, 'S9-before-delete');

  // 删除节点 N_RM：级联两个端口与两条连线
  E.collab.removeNode('N_RM');
  assert(!E.collab.session.graph.nodes.has('N_RM'));
  assert.strictEqual(E.collab.session.getGraph().connections.length, 0);
  assertConsistent(E, 'S9-after-node-remove');

  // 撤销最后一笔（node.remove）-> 反向批：node.add(含端口) + 2 条 conn.add
  const undoNode = E.collab.undoLocal();
  assert.strictEqual(undoNode.ok, true, `节点删除撤销应成功：${JSON.stringify(undoNode)}`);
  assert.ok(Array.isArray(undoNode.inverseOps) && undoNode.inverseOps.length >= 3, '应产生节点+2连线的反向批');
  assert.ok(E.collab.session.graph.nodes.has('N_RM'), 'N_RM 身份应恢复');
  const g1 = E.collab.session.getGraph();
  assert.strictEqual(g1.ports.filter((p) => p.nodeId === 'N_RM').length, 2, '两个稳定端口应恢复');
  assert.strictEqual(g1.connections.length, 2, '两条级联连线应恢复');
  assertConsistent(E, 'S9-after-node-undo');
  assert.strictEqual(E.container.querySelectorAll('#node-N_RM .input[data-port-id="RM_IN"]').length, 1);
  assert.strictEqual(E.container.querySelectorAll('#node-N_RM .output[data-port-id="RM_OUT"]').length, 1);

  // 再测端口删除撤销：删 PEER_IN（级联 RM_OUT→PEER_IN 边），撤销后端口与边恢复
  E.collab.removePort('N_PEER', 'PEER_IN');
  assert.strictEqual(E.collab.session.getGraph().connections.length, 1, '应只剩 PEER_OUT→RM_IN 边');
  const undoPort = E.collab.undoLocal();
  assert.strictEqual(undoPort.ok, true, `端口删除撤销应成功：${JSON.stringify(undoPort)}`);
  assert.ok(E.collab.getGraph().ports.some((p) => p.id === 'PEER_IN'), 'PEER_IN 端口应恢复');
  assert.strictEqual(E.collab.session.getGraph().connections.length, 2, '被级联删除的连线应随端口撤销恢复');
  assertConsistent(E, 'S9-after-port-undo');

  // 反向补偿操作都经过 onLocalOperation（可传输给对端）
  assert.ok(localOps.length >= 6, `本地操作应包含原始动作与撤销补偿，实际 ${localOps.length}`);
  assert.ok(localOps.some((op) => op.type === OP_TYPE.NODE_ADD && op.node?.id === 'N_RM'), '撤销补偿应含同身份 node.add');
});

/* ---------------- 汇总 ---------------- */

const passed = results.filter((r) => r.ok).length;
const failed = results.length - passed;
console.log('\n============================================================');
console.log(`协同适配层固定序列验证：${passed}/${results.length} 场景通过`);
if (failed > 0) {
  console.log('失败场景：');
  for (const r of results.filter((r) => !r.ok)) console.log(`  - ${r.name}: ${r.err && r.err.message}`);
  dom.window.close();
  process.exit(1);
}
console.log('全部固定序列（重复 / 乱序 / 删端口加边 / 拖动远端更新 / 撤销 / 快照重放 / 事件接线）验证通过。');
dom.window.close();
process.exit(failed > 0 ? 1 : 0);
}

main().catch((err) => {
  console.error('验证套件运行异常：', err);
  try { dom.window.close(); } catch (_) {}
  process.exit(2);
});
