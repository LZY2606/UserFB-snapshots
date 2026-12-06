// test/lib/ui-harness.mjs
//
// 无头驱动浏览器端真实控制器 TreeApp：
//   - DOM 用 test/dom-stub.mjs 的最小桩，无第三方依赖；
//   - fetch 被替换为把请求转发给真实 Go 进程（-cli）的适配层，
//     因此前端状态机、版本守卫、虚拟化与后端 Service 全部是真实实现。
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { installDom } from '../dom-stub.mjs';
import { CliSession } from './cli.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const web = (f) => path.resolve(here, '../../internal/webassets/web', f);

export async function runUiFlow(c) {
  const doc = installDom();
  const session = new CliSession();
  // 让浏览器端 api.mjs 的 fetch('/api') 走真实 Go 进程。
  globalThis.fetch = async (_url, opts) => {
    const req = JSON.parse(opts.body);
    const result = await session.call(req);
    return { ok: true, status: 200, json: async () => ({ ok: true, result }) };
  };

  const { TreeApp } = await import(web('app.mjs'));
  const root = doc.createElement('div');
  const app = new TreeApp(root);
  await app.init();

  // 初始仅根层级；虚拟化容器里的 DOM 行数远小于数据规模潜力。
  c.ok(app.rows.length >= 1, 'UI 初始化后产生可见行');
  c.equal(app.nodes.get('app').id, 'app', '稳定节点 ID 进入客户端模型');
  c.ok(app.vlist.viewport.children.length <= app.rows.length, '虚拟化只挂载视口内行 DOM');

  // 鼠标路径：展开 app（触发真实懒加载），再对 home 施加包含意图。
  await app.expand('app');
  c.ok(app.loaded.has('app'), '展开 app 后标记为已加载');
  c.ok(['home', 'settings', 'shared'].every((id) => app.nodes.has(id)), '懒加载揭示 app 的子组件');

  await app.setIntent('home', 1);
  const homeRow = app.rows.find((r) => r.id === 'home');
  c.equal(homeRow.state, 'unknown', 'UI：未加载的选中节点渲染为未知范围，不是全选');

  // 暂停 → 展开 home → 出现挂起占位行；放行后转全选。
  await app.togglePause();
  c.equal(app.paused, true, 'UI 暂停按钮切换为暂停态');
  await app.expand('home');
  const pendingRow = app.rows.find((r) => r.placeholder === true);
  c.ok(!!pendingRow, '挂起期间渲染“回复已暂停”占位行');
  c.equal(pendingRow.state, undefined, '占位行不参与四态计算，没有选择状态');
  await app.togglePause();
  c.equal(app.paused, false, '放行后暂停态解除');
  const homeAfter = app.rows.find((r) => r.id === 'home');
  c.equal(homeAfter.state, 'checked', 'UI：子节点回复到达后 home 变全选');
  c.ok(app.rows.filter((r) => ['nav', 'menu', 'search'].includes(r.id))
    .every((r) => r.state === 'checked'), 'UI：已加载子孙全部继承选中');

  // 键盘路径：方向键移动焦点、空格切换意图、Shift+下方向键扩选。
  const flush = () => new Promise((r) => setTimeout(r, 0));
  const startFocus = app.focusIndex;
  app.scroller.dispatch('keydown', { key: 'ArrowDown', shiftKey: false, preventDefault() {} });
  c.equal(app.focusIndex, startFocus + 1, '键盘 ArrowDown 移动焦点行');
  app.scroller.dispatch('keydown', { key: ' ', shiftKey: false, preventDefault() {} });
  await flush(); // 空格触发的 setIntent 含异步后端调用
  const focused = app.rows[app.focusIndex];
  c.ok(focused && !focused.placeholder, '空格作用于当前焦点组件行');
  c.ok(app.intents.explicit(focused.id) !== 0, '空格切换产生显式意图');
  const anchor = app.anchorIndex;
  app.scroller.dispatch('keydown', { key: 'ArrowDown', shiftKey: true, preventDefault() {} });
  await flush(); // rangeApply 为异步范围写操作
  c.ok(app.focusIndex === anchor + 1, 'Shift+ArrowDown 以锚点扩选一行');
  c.ok(app.intents.explicit(app.rows[app.focusIndex].id) === 1, '扩选范围内的行获得包含意图');

  // 移动：nav 移到 shared，客户端父边更新，显式意图保留。
  await app.setIntent('nav', -1);
  await app.moveNode('nav', 'shared');
  c.equal(app.nodes.get('nav').parentId, 'shared', 'UI：移动后客户端模型父边更新');
  c.equal(app.intents.explicit('nav'), -1, 'UI：移动后节点自身显式排除保留');

  // 导出走真实后端，前端展示区拿到完整文档。
  await app.exportSelection();
  const exportEl = doc.querySelector('#export-out');
  const docJson = JSON.parse(exportEl.textContent);
  c.equal(docJson.enumeratedUnknown, false, 'UI 导出：不枚举未知子孙');
  c.ok(docJson.knownExcluded.includes('nav'), 'UI 导出：排除成员含 nav');
  c.ok(docJson.knownNodes.some((n) => n.id === 'nav' && n.parentId === 'shared'),
    'UI 导出：已知节点快照保留移动后的父边');

  // 模拟重新打开：模型重建后意图仍在，未加载节点仍是未知范围。
  await app.reopen();
  c.equal(app.intents.explicit('nav'), -1, 'UI 重开：显式意图恢复');
  c.equal(app.nodes.get('nav').parentId, 'shared', 'UI 重开：移动结果随快照恢复');
  await app.setIntent('settings', 1);
  const settingsRow = app.rows.find((r) => r.id === 'settings');
  c.equal(settingsRow.state, 'unknown', 'UI 重开：未展开的选中节点仍为未知范围');

  // 展开位置：折叠再展开，滚动位置由虚拟化容器保留。
  const scrollBefore = app.scroller.scrollTop;
  app.collapse('app');
  c.ok(!app.expanded.has('app'), '折叠后展开集合更新');
  await app.expand('app');
  c.equal(app.scroller.scrollTop, scrollBefore, '数据刷新后滚动位置保留');

  session.close();
  return app;
}
