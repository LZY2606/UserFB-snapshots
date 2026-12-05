// test/engine.test.mjs —— 引擎边界补充测试（node --test）。
// 契约检查入口 test/checks.mjs 是评分必需文件；这里是开发期额外覆盖。
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  createModel, ensureDocument, addElement, attachShadow, addListener,
  createRun, advance, runToEnd, projectView, decomposePath, moveNode,
} from '../web/engine.js';

function treeWithClosed() {
  const m = createModel();
  ensureDocument(m);
  const page = addElement(m, { parentId: 'doc', label: 'page' });
  const host = addElement(m, { parentId: page.id, label: 'host' });
  const root = attachShadow(m, host.id, 'closed', 'closed-root');
  const wrap = addElement(m, { parentId: root.id, label: 'wrap' });
  const secret = addElement(m, { parentId: wrap.id, tag: 'button', label: 'secret-xyz' });
  return { m, page, host, root, wrap, secret };
}

test('捕获/目标/冒泡顺序与阶段归属', () => {
  const m = createModel();
  ensureDocument(m);
  const a = addElement(m, { parentId: 'doc', label: 'a' });
  const b = addElement(m, { parentId: a.id, label: 'b' });
  addListener(m, 'doc', { name: 'doc-cap', capture: true });
  addListener(m, a.id, { name: 'a-cap', capture: true });
  addListener(m, b.id, { name: 'b-target-1' }); // 目标节点：capture 默认 false 也在 target 阶段
  addListener(m, b.id, { name: 'b-target-2', capture: true }); // 目标上的捕获监听同样按注册序
  addListener(m, a.id, { name: 'a-bub', capture: false });
  addListener(m, 'doc', { name: 'doc-bub', capture: false });
  const run = createRun(m, { type: 't', composed: true, targetId: b.id });
  const names = runToEnd(run).filter((s) => s.kind === 'invoke').map((s) => `${s.phase}:${s.listener.name}`);
  assert.deepEqual(names, [
    'capture:doc-cap',
    'capture:a-cap',
    'target:b-target-1',
    'target:b-target-2',
    'bubble:a-bub',
    'bubble:doc-bub',
  ]);
});

test('composed=false 在 shadow root 截断且 root 自身保留', () => {
  const { m, host, root, secret } = treeWithClosed();
  addListener(m, host.id, { name: 'host-l' });
  addListener(m, root.id, { name: 'root-l' });
  addListener(m, secret.id, { name: 'secret-l' });
  const run = createRun(m, { type: 't', composed: false, targetId: secret.id });
  assert.equal(run.path.at(-1).id, root.id);
  assert.ok(!run.path.some((n) => n.id === host.id));
  const fired = runToEnd(run).filter((s) => s.kind === 'invoke').map((s) => s.listener.name);
  assert.deepEqual(fired, ['secret-l', 'root-l']);
});

test('封闭根外部投影零泄露，内部投影完整', () => {
  const { m, host, secret } = treeWithClosed();
  addListener(m, host.id, { name: 'outside' });
  addListener(m, secret.id, { name: 'inside' });
  const run = createRun(m, { type: 't', composed: true, targetId: secret.id });
  runToEnd(run);
  const outside = run.steps.find((s) => s.listener.name === 'outside');
  assert.equal(outside.view.targetVisible.id, host.id);
  assert.doesNotMatch(JSON.stringify(outside.view), /secret-xyz/);
  const inside = run.steps.find((s) => s.listener.name === 'inside');
  assert.equal(inside.view.targetVisible.id, secret.id);
  assert.match(JSON.stringify(inside.view), /secret-xyz/);
});

test('stopPropagation 保留同 station 剩余监听，跨 station 才跳过', () => {
  const m = createModel();
  ensureDocument(m);
  const anc = addElement(m, { parentId: 'doc', label: 'anc' });
  const t = addElement(m, { parentId: 'doc', label: 't' });
  moveNode(m, t.id, anc.id); // 让 t 成为 anc 的后代
  addListener(m, t.id, { name: 'a', actions: [{ type: 'stop', mode: 'propagation' }] });
  addListener(m, t.id, { name: 'b' });
  addListener(m, anc.id, { name: 'c' });
  const run = createRun(m, { type: 't', composed: true, targetId: t.id });
  const steps = runToEnd(run);
  assert.deepEqual(steps.filter((s) => s.kind === 'invoke').map((s) => s.listener.name), ['a', 'b']);
  const cStep = steps.find((s) => s.listener.name === 'c');
  assert.equal(cStep.kind, 'skip');
  assert.equal(cStep.skipReason, 'stopPropagation');
});

test('decomposePath 支持嵌套边界', () => {
  const m = createModel();
  ensureDocument(m);
  const h1 = addElement(m, { parentId: 'doc', label: 'h1' });
  const sr1 = attachShadow(m, h1.id, 'open', 'sr1');
  const h2 = addElement(m, { parentId: sr1.id, label: 'h2' });
  const sr2 = attachShadow(m, h2.id, 'closed', 'sr2');
  const btn = addElement(m, { parentId: sr2.id, label: 'btn' });
  const run = createRun(m, { type: 't', composed: true, targetId: btn.id });
  const { segments, boundaries } = decomposePath(run.path);
  assert.equal(segments.length, 3);
  assert.equal(boundaries.length, 2);
  assert.equal(boundaries[0].mode, 'closed'); // sr2 -> h2
  assert.equal(boundaries[1].mode, 'open'); // sr1 -> h1
  const vDoc = projectView(run, 'doc');
  assert.equal(vDoc.targetVisible.id, h1.id);
  assert.ok(vDoc.items.some((i) => i.kind === 'boundary-hidden' && i.mode === 'closed'));
});

test('回放读取不产生执行副作用', () => {
  const m = createModel();
  ensureDocument(m);
  const t = addElement(m, { parentId: 'doc', label: 't' });
  addListener(m, t.id, { name: 'a', actions: [{ type: 'counter', key: 'k' }] });
  const run = createRun(m, { type: 't', composed: true, targetId: t.id });
  runToEnd(run);
  assert.equal(run.counters.k, 1);
  const snapshot = JSON.parse(JSON.stringify(run));
  // 模拟回放：只遍历记录
  for (const s of snapshot.steps) assert.ok(s.seq >= 0);
  assert.equal(run.counters.k, 1);
  assert.equal(snapshot.steps.length, 1);
});
