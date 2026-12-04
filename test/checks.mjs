import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {spawnSync} from 'node:child_process';

/**
 * 端到端检查。每组都启动真实的 Java 实现（com.example.ct.CheckHarness，
 * 与 HTTP 服务共用同一个 AppService），在临时数据文件上执行操作并断言。
 * CheckHarness 走 stdin/stdout 的 JSON 协议，不绑定端口，因此在禁止本地
 * 端口绑定的沙箱里也能运行。
 */

const REPO_ROOT = path.resolve(path.dirname(new URL(import.meta.url).pathname), '..');
const CLASSES = process.env.CT_CLASSES || path.join(REPO_ROOT, 'build', 'classes');
const JAVA = process.env.JAVA_BIN || 'java';

function tempDataFile(label) {
  const file = path.join(os.tmpdir(), `ct-check-${label}-${process.pid}-${Date.now()}.json`);
  fs.rmSync(file, { force: true });
  return file;
}

/** 在一个全新 JVM 中执行一批指令，返回 {results, view}。 */
function harness(commands, dataFile) {
  const res = spawnSync(
    JAVA,
    ['-cp', CLASSES, 'com.example.ct.CheckHarness', dataFile],
    { input: JSON.stringify({ commands }), encoding: 'utf8', timeout: 60000 },
  );
  if (res.status !== 0) {
    throw new Error('CheckHarness failed:\n' + (res.stderr || res.stdout));
  }
  const start = res.stdout.indexOf('{');
  if (start < 0) throw new Error('no JSON in harness output: ' + res.stdout);
  return JSON.parse(res.stdout.slice(start));
}

function findNode(node, id) {
  if (node.id === id) return node;
  for (const kid of node.children || []) {
    const hit = findNode(kid, id);
    if (hit) return hit;
  }
  return null;
}
const propOf = (node, key) => node.props.find((p) => p.key === key);

export const checks = [
  // -------------------------------------------------------------- normal
  {
    name: 'normal',
    async run(c) {
      const file = tempDataFile('normal');
      const setup = harness([
        { op: 'createMaster', name: 'Card', rootId: 'r' },
        { op: 'createNode', componentId: 'comp-1', parentId: 'r', type: 'button', nodeId: 'a' },
        { op: 'createNode', componentId: 'comp-1', parentId: 'r', type: 'label', nodeId: 'b' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'text', value: 'A文案' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'b', prop: 'text', value: 'B文案' },
        { op: 'createInstance', masterId: 'comp-1', name: 'i1' },
      ], file);
      const iid = setup.results[5].instanceId;

      // 覆写 a.text，然后把兄弟顺序从 [a,b] 改成 [b,a]
      const moved = harness([
        { op: 'setOverride', instanceId: iid, nodeId: 'a', prop: 'text', value: '专用' },
        { op: 'reorder', componentId: 'comp-1', parentId: 'r', orderedIds: ['b', 'a'] },
        { op: 'resolve', instanceId: iid },
      ], file);
      const tree = moved.results[2].tree;

      c.equal(tree.children.map((n) => n.id), ['b', 'a'], '主组件兄弟顺序已变为 b,a');
      const a = findNode(tree, 'a');
      const b = findNode(tree, 'b');
      c.equal(propOf(a, 'text').value, '专用', '专用文案仍属于节点 a');
      c.equal(propOf(a, 'text').source, 'override', 'a 的文案标记为覆写值');
      c.equal(propOf(b, 'text').value, 'B文案', '覆写没有按树路径错贴到邻居 b');
      c.equal(propOf(b, 'text').source, 'inherited', 'b 的文案仍是继承值');

      // 主节点改名（身份 id 不变）后覆写仍然绑定在同一个节点上
      const renamed = harness([
        { op: 'renameNode', componentId: 'comp-1', nodeId: 'a', name: '按钮-新名字' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const a2 = findNode(renamed.results[1].tree, 'a');
      c.equal(propOf(a2, 'name').value, '按钮-新名字', '显示名称跟随主组件改名');
      c.equal(propOf(a2, 'text').value, '专用', '改名后覆写仍按节点 id 绑定在 a 上');

      // 主组件新增属性时，实例未覆写即跟随出现
      const extended = harness([
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'size', value: 'large' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const a3 = findNode(extended.results[1].tree, 'a');
      c.equal(propOf(a3, 'size').value, 'large', '主组件新增属性被实例继承');
      c.equal(propOf(a3, 'size').source, 'inherited', '新增属性在实例上标记为继承值');

      // 跨父移动 a（树路径彻底改变），覆写仍按身份绑定，绝不贴到邻居
      const movedAcross = harness([
        { op: 'createNode', componentId: 'comp-1', parentId: 'r', type: 'frame', nodeId: 'd' },
        { op: 'moveNode', componentId: 'comp-1', nodeId: 'a', targetParentId: 'd', index: 0 },
        { op: 'resolve', instanceId: iid },
      ], file);
      const movedTree = movedAcross.results[2].tree;
      c.equal(movedTree.children.map((n) => n.id), ['b', 'd'], 'a 已从根的直接子节点中移走');
      const a4 = findNode(movedTree, 'a');
      c.ok(!!a4, 'a 现在嵌套在 d 之下');
      c.equal(propOf(a4, 'text').value, '专用', '跨父移动改变树路径后，覆写仍属于 a');
      c.equal(propOf(findNode(movedTree, 'b'), 'text').value, 'B文案', '邻居 b 始终未被错贴覆写');

      // 重置覆写后恢复为继承值
      const reset = harness([
        { op: 'resetOverride', instanceId: iid, nodeId: 'a', prop: 'text' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const a5 = findNode(reset.results[1].tree, 'a');
      c.equal(propOf(a5, 'text').value, 'A文案', '重置覆写后恢复主组件继承值');
      c.equal(propOf(a5, 'text').source, 'inherited', '重置后来源标记恢复为继承');

      // 主版删掉某属性：未覆写则消失；实例覆写过的同名属性仍以覆写值保留
      const pruned = harness([
        { op: 'setOverride', instanceId: iid, nodeId: 'a', prop: 'badge', value: '实例徽标' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'badge', value: '主版徽标' },
        { op: 'removeNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'badge' },
        { op: 'removeNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'size' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const a6 = findNode(pruned.results[4].tree, 'a');
      c.equal(propOf(a6, 'badge').value, '实例徽标', '主版删除属性后，实例覆写值仍保留');
      c.equal(propOf(a6, 'badge').source, 'override', '保留下来的属性仍标记为覆写值');
      c.ok(!propOf(a6, 'size'), '未覆写的属性随主版删除而消失');

      // 前端为原生 JS + 普通 HTML 控件，无外部绘图库
      const html = fs.readFileSync(path.join(REPO_ROOT, 'web', 'index.html'), 'utf8');
      const js = fs.readFileSync(path.join(REPO_ROOT, 'web', 'app.js'), 'utf8');
      c.ok(!/<script[^>]+src=["']https?:/i.test(html), '前端没有外链脚本/绘图库');
      c.ok(js.includes("document.createElement('button')"), '预览使用普通 HTML 控件渲染');
    },
  },

  // ------------------------------------------------------- counterexample
  {
    name: 'counterexample',
    async run(c) {
      const file = tempDataFile('counter');
      const setup = harness([
        { op: 'createMaster', name: 'Card', rootId: 'r' },
        { op: 'createNode', componentId: 'comp-1', parentId: 'r', type: 'button', nodeId: 'a' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'color', value: 'blue' },
        { op: 'createInstance', masterId: 'comp-1', name: 'i1' },
      ], file);
      const iid = setup.results[3].instanceId;

      // override:a.color=red → delete master:a → 节点消失但覆写保留为孤立覆写
      const deleted = harness([
        { op: 'setOverride', instanceId: iid, nodeId: 'a', prop: 'color', value: 'red' },
        { op: 'deleteNode', componentId: 'comp-1', nodeId: 'a' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const resolution = deleted.results[2];
      c.equal(resolution.tree.children.length, 0, '主节点删除后实例渲染树里暂时移走该节点');
      c.equal(resolution.orphans.length, 1, '删除节点的覆写作为孤立覆写保留');
      c.equal(resolution.orphans[0].nodeId, 'a', '孤立覆写仍按原节点身份 a 记录');
      c.equal(resolution.orphans[0].props.color, 'red', '孤立覆写保留 red 值');

      // 保存重开（每次 harness 调用都是新 JVM 重新读数据文件）后孤立覆写还在
      const reopened = harness([{ op: 'view' }], file);
      const instView = reopened.view.instances.find((x) => x.id === iid);
      c.equal(instView.orphanCount, 1, '保存重开后孤立覆写仍然存在');

      // undo master delete:a → 节点带着原 id 回来，red 覆写自动恢复绑定
      const restored = harness([
        { op: 'undoDelete', componentId: 'comp-1', nodeId: 'a' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const r2 = restored.results[1];
      c.equal(r2.orphans.length, 0, '撤销删除后不再有孤立覆写');
      const a = findNode(r2.tree, 'a');
      c.ok(!!a, '节点 a 已恢复到渲染树');
      c.equal(propOf(a, 'color').value, 'red', 'a 恢复后颜色仍为 red（覆写跟着身份回归）');
      c.equal(propOf(a, 'color').source, 'override', '恢复后的 red 仍标记为覆写值');

      // 删除带子树的节点：后代覆写一并孤立，撤销后全部按身份恢复
      const nested = harness([
        { op: 'createNode', componentId: 'comp-1', parentId: 'a', type: 'label', nodeId: 'a1' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a1', prop: 'text', value: '继承文案' },
        { op: 'setOverride', instanceId: iid, nodeId: 'a1', prop: 'text', value: '后代专用' },
        { op: 'deleteNode', componentId: 'comp-1', nodeId: 'a' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const orphanIds = nested.results[4].orphans.map((o) => o.nodeId).sort();
      c.equal(orphanIds, ['a', 'a1'], '子树内 a 与后代 a1 的覆写都成为孤立覆写');
      const restored2 = harness([
        { op: 'undoDelete', componentId: 'comp-1', nodeId: 'a' },
        { op: 'resolve', instanceId: iid },
      ], file);
      const r3 = restored2.results[1];
      c.equal(r3.orphans.length, 0, '撤销后所有孤立覆写（含后代）全部回归');
      c.equal(propOf(findNode(r3.tree, 'a1'), 'text').value, '后代专用', '后代节点覆写按原 id 恢复');
    },
  },

  // ------------------------------------------------------------ recovery
  {
    name: 'recovery',
    async run(c) {
      const file = tempDataFile('recovery');
      const setup = harness([
        { op: 'createMaster', name: 'Card', rootId: 'r' },
        { op: 'createNode', componentId: 'comp-1', parentId: 'r', type: 'button', nodeId: 'a' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'text', value: '原始文案' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'color', value: 'blue' },
        { op: 'createInstance', masterId: 'comp-1', name: 'i' },
      ], file);
      const iid = setup.results[4].instanceId;

      // 实例先覆写文案，再脱离：物化当前完整结果
      const detached = harness([
        { op: 'setOverride', instanceId: iid, nodeId: 'a', prop: 'text', value: '实例专用文案' },
        { op: 'detach', instanceId: iid, name: 'i-脱离版' },
      ], file);
      const newComp = detached.results[1];
      c.equal(newComp.kind, 'detached', '脱离产物是普通组件');
      c.equal(newComp.masterId, 'null', '脱离后不再关联任何主组件');

      // 主组件继续改版
      const after = harness([
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'text', value: '主版新文案' },
        { op: 'setNodeProp', componentId: 'comp-1', nodeId: 'a', prop: 'color', value: 'green' },
        { op: 'view' },
      ], file);

      c.ok(!after.view.instances.some((x) => x.id === iid), '脱离后原实例已移除');
      const snap = after.view.components.find((x) => x.id === newComp.componentId);
      c.ok(!!snap, '物化后的普通组件仍然存在');
      const snapA = findNode(snap.tree, 'a');
      c.equal(snapA.props.text, '实例专用文案', '物化快照保留脱离时的覆写文案');
      c.equal(snapA.props.color, 'blue', '物化快照保留脱离时继承来的颜色');

      // 主版改动没有传导给脱离组件
      c.ok(snapA.props.text !== '主版新文案', '主版文案修改不再影响脱离组件');
      c.ok(snapA.props.color !== 'green', '主版颜色修改不再影响脱离组件');
    },
  },
];
