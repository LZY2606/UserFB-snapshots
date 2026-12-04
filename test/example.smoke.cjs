#!/usr/bin/env node
/**
 * 两实例示例页面冒烟：用 jsdom 直接加载 examples/collab-two-editors.html
 * （真实 <script src> 引入 dist/drawflow.min.js 与 dist/drawflow-collab.js），
 * 驱动 window.CollabExample 的页面 API：添加节点 -> 手动队列释放 ->
 * 脚本乱序/冲突序列 -> 快照导入，断言两个画布与一致性检查。
 *
 * 运行：node test/example.smoke.cjs
 * 前置：node scripts/build-collab.cjs（dist/drawflow-collab.js 已构建）
 */
'use strict';

const path = require('path');
const assert = require('assert');

const repoRoot = path.join(__dirname, '..');
const { JSDOM } = require(path.join(repoRoot, '.runtime-tools', 'node_modules', 'jsdom'));

const htmlFile = path.join(repoRoot, 'examples', 'collab-two-editors.html');

function sleep(ms) { return new Promise((r) => setTimeout(r, ms)); }

async function waitFor(fn, timeout = 15000, label = 'condition') {
  const start = Date.now();
  let lastErr;
  while (Date.now() - start < timeout) {
    try {
      const v = fn();
      if (v) return v;
    } catch (err) { lastErr = err; }
    await sleep(100);
  }
  throw new Error(`等待超时：${label}${lastErr ? '；' + lastErr.message : ''}`);
}

(async () => {
  const dom = await JSDOM.fromFile(htmlFile, {
    runScripts: 'dangerously',
    resources: 'usable',
    pretendToBeVisual: true,
    url: 'file://' + htmlFile,
  });
  const { window } = dom;
  const errors = [];
  window.addEventListener('error', (e) => errors.push(e.message || String(e.error)));

  const Ex = await waitFor(() => window.CollabExample, 20000, 'CollabExample 初始化（两个脚本加载执行）');
  await sleep(300); // 让脚本内初始渲染/统计完成

  assert.strictEqual(typeof window.Drawflow, 'function', 'dist/drawflow.min.js 应暴露全局 Drawflow 类');
  assert.ok(window.DrawflowCollab && typeof window.DrawflowCollab.DrawflowCollab === 'function',
    'dist/drawflow-collab.js 应暴露 DrawflowCollab 命名空间');

  // 两个编辑器都已 start：各有一个 .drawflow 预画布
  assert.strictEqual(window.document.querySelectorAll('#drawflow-a .drawflow').length, 1);
  assert.strictEqual(window.document.querySelectorAll('#drawflow-b .drawflow').length, 1);

  // 1) A 添加两个节点（各带端口），释放 A→B 队列
  Ex.addNode('a');
  Ex.addNode('a');
  assert.strictEqual(Ex.queues['a→b'].length, 2, '两次本地添加应进入 A→B 队列');
  const released = Ex.releaseAll('a→b');
  assert.strictEqual(released, 2);
  await sleep(50);
  const repB1 = Ex.editors.b.collab.inspect();
  assert(repB1.consistent, 'B 收到两个节点后应一致：' + repB1.issues.join(' | '));
  assert.strictEqual(repB1.counts.nodes, 2);
  assert.strictEqual(repB1.counts.ports, 4);
  const repA1 = Ex.editors.a.collab.inspect();
  assert(repA1.consistent, 'A 应一致：' + repA1.issues.join(' | '));

  // 2) 页面注入演示①乱序序列并按队列顺序（即故意乱序）全部释放到 B
  Ex.injectOoo();
  const oooQueued = Ex.queues['a→b'].length;
  assert.strictEqual(oooQueued, 5, '乱序序列应有 5 条入队');
  Ex.releaseAll('a→b');
  await sleep(50);
  const repB2 = Ex.editors.b.collab.inspect();
  assert(repB2.consistent, '乱序序列后 B 应一致：' + repB2.issues.join(' | '));
  assert.strictEqual(repB2.counts.nodes, 4, '2 个人工节点 + 2 个演示节点');
  assert.strictEqual(repB2.counts.connections, 1, '乱序依赖链最终应建立 1 条演示连线');
  assert.strictEqual(Ex.editors.b.collab.session.stagedCount(), 0, '暂存队列应清空');

  // 3) 演示②：边先到、删端口后到（A→B），删除获胜、无幽灵边
  Ex.injectCf(true, 'a→b');
  Ex.releaseAll('a→b');
  await sleep(50);
  const repB3 = Ex.editors.b.collab.inspect();
  assert(repB3.consistent, '演示②后 B 应一致：' + repB3.issues.join(' | '));
  assert.strictEqual(repB3.counts.connections, 1, '演示②的冲突边应被级联删除（只剩乱序演示边）');
  assert.strictEqual(window.document.querySelectorAll('.connection').length,
    repB3.counts.domConnections, 'DOM 连线数与一致性报告一致');

  // 4) 演示③：删端口先到、加边后到（B→A），加边被 endpoint-deleted 拒绝
  Ex.injectCf(false, 'b→a');
  Ex.releaseAll('b→a');
  await sleep(50);
  const repA3 = Ex.editors.a.collab.inspect();
  assert(repA3.consistent, '演示③后 A 应一致：' + repA3.issues.join(' | '));
  // A 自己只有最初 2 个人工节点（无连线），加上 cf2 两个节点；冲突边未建立
  assert.strictEqual(repA3.counts.connections, 0, '删先边后时冲突连线不得建立');
  assert.ok(Ex.editors.a.collab.session.tombstones.ports.has('PI_CF2'), 'A 应保留 PI_CF2 墓碑');

  // 5) 重复重发最近一条投递（UI 按钮逻辑等价路径）：对 B 重发乱序首条 op
  const lastReleased = Ex.released['a→b'][0];
  assert.ok(lastReleased);
  const dupRes = Ex.editors.b.collab.applyRemote(lastReleased.op);
  assert.strictEqual(dupRes.status, 'duplicate', '重发已投递消息应去重');

  // 6) 快照导出（A）-> 填入 textarea -> 点击“导入快照到 A+B”
  const snap = Ex.editors.a.collab.exportSnapshot();
  assert.strictEqual(snap.format, 'drawflow-collab-snapshot/1');
  window.document.getElementById('snapshot-area').value = JSON.stringify(snap);
  window.document.getElementById('btn-import').click();
  await sleep(80);
  const repAI = Ex.editors.a.collab.inspect();
  const repBI = Ex.editors.b.collab.inspect();
  assert(repAI.consistent, '快照导入后 A 一致：' + repAI.issues.join(' | '));
  assert(repBI.consistent, '快照导入后 B 一致：' + repBI.issues.join(' | '));
  assert.strictEqual(repAI.counts.nodes, snap.graph.nodes.length);
  assert.strictEqual(repBI.counts.nodes, snap.graph.nodes.length, 'B 导入同一快照后节点数相同');

  // 7) 工具栏撤销按钮路径（A 栈顶为脚本/本地操作；不强制结果，只要求页面无异常且统计可刷新）
  Ex.undo('a');
  await sleep(50);
  assert.doesNotThrow(() => Ex.refreshStats());

  if (errors.length) {
    throw new Error('页面脚本错误：\n' + errors.map((e) => '  - ' + e).join('\n'));
  }

  console.log('✅ 示例页面冒烟通过：两个编辑器初始化、手动队列释放、乱序/冲突序列、重发去重、快照导入、撤销按钮均正常。');
  console.log('   A counts:', JSON.stringify(repAI.counts));
  console.log('   B counts:', JSON.stringify(repBI.counts));
  dom.window.close();
  process.exit(0);
})().catch((err) => {
  console.error('❌ 示例页面冒烟失败：', err);
  process.exit(1);
});
