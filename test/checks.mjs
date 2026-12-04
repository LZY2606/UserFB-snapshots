// 任务要求的检查入口：`node task_support/run-checks.mjs`
// 导出 checks 数组，恰好包含 normal / counterexample / recovery 三组。
// 所有断言都调用真实实现：
//   - web/gesture/arbiter.js   仲裁状态机（与浏览器同一份核心）
//   - web/gesture/script.js    合成脚本校验与同步重放
//   - web/gesture/dom-handlers.js 真实 DOM 效果处理器（注入最小假 DOM）
//   - web/scripts/*.json       由 Go 服务持久化/内嵌的同一批可重放脚本

import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import { GestureArbiter } from '../web/gesture/arbiter.js';
import { runScript } from '../web/gesture/script.js';
import { createDomGestureHandlers } from '../web/gesture/dom-handlers.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const webRoot = path.join(here, '..', 'web');
const scriptsDir = path.join(webRoot, 'scripts');
const loadScript = (name) =>
  readFile(path.join(scriptsDir, name), 'utf8').then((t) => JSON.parse(t));

// 浏览器接线一致性：app.js 中 $('#id') 引用的元素必须都在 index.html 中，
// 且它导入的手势模块文件真实存在（Node 下无法运行 DOM，这里做静态接线校验）。
async function assertDomWiring(c) {
  const html = await readFile(path.join(webRoot, 'index.html'), 'utf8');
  const appJs = await readFile(path.join(webRoot, 'app.js'), 'utf8');
  const ids = [...appJs.matchAll(/\$\('#([A-Za-z0-9-]+)'\)/g)].map((m) => m[1]);
  c.ok(ids.length >= 15, `wiring: app.js 引用了 ${ids.length} 个 DOM id`);
  for (const id of new Set(ids)) {
    c.ok(html.includes(`id="${id}"`), `wiring: index.html 包含 #${id}`);
  }
  for (const mod of ['./gesture/arbiter.js', './gesture/script.js', './gesture/dom-bridge.js', './gesture/dom-handlers.js']) {
    await readFile(path.join(webRoot, mod));
    c.ok(true, `wiring: 模块存在 ${mod}`);
  }
  c.ok(html.includes('./app.js') && html.includes('./styles.css'), 'wiring: 页面加载 app.js 与 styles.css');
}

// ---- 最小假 DOM：只实现 dom-handlers / 捕获适配器用到的表面 ----
function fakeElement(init = {}) {
  const classes = new Set(init.classes || []);
  const el = {
    style: { transform: '', zIndex: '' },
    scrollTop: init.scrollTop ?? 0,
    dataset: { ...(init.dataset || {}) },
    className: (init.classes || []).join(' '),
    classList: {
      add(...names) {
        names.forEach((n) => classes.add(n));
        el.className = [...classes].join(' ');
      },
      remove(...names) {
        names.forEach((n) => classes.delete(n));
        el.className = [...classes].join(' ');
      },
      contains(name) {
        return classes.has(name);
      },
    },
    _captured: new Set(),
    setPointerCapture(id) {
      this._captured.add(id);
    },
    releasePointerCapture(id) {
      this._captured.delete(id);
    },
    hasPointerCapture(id) {
      return this._captured.has(id);
    },
  };
  return el;
}

function makeHarness() {
  const sidebar = fakeElement({ scrollTop: 100, dataset: { zone: 'sidebar' } });
  const stage = fakeElement();
  const view = { scale: 1 };
  const cards = new Map();
  const getCard = (id) => {
    if (!cards.has(id)) cards.set(id, fakeElement({ dataset: { cardId: id } }));
    return cards.get(id);
  };
  const calls = [];
  const handlers = createDomGestureHandlers({
    sidebar,
    stage,
    view,
    getCard,
    cards: [],
    onViewChange: (info) => calls.push(['view', info]),
  });
  // 包装全部生命周期方法，记录真实处理器被调用的顺序。
  for (const [rid, handler] of Object.entries(handlers)) {
    for (const method of ['start', 'update', 'commit', 'cancel']) {
      const orig = handler[method];
      handler[method] = (ctx) => {
        calls.push([rid, method]);
        return orig.call(handler, ctx);
      };
    }
  }
  const adapterCalls = { acquire: [], release: [] };
  const capture = {
    acquire(id, node) {
      adapterCalls.acquire.push(id);
      node?.setPointerCapture?.(id);
    },
    release(id, node) {
      adapterCalls.release.push(id);
      node?.releasePointerCapture?.(id);
    },
  };
  const arbiter = new GestureArbiter({ config: { threshold: 6 }, handlers, capture });
  return { arbiter, sidebar, stage, view, cards, getCard, calls, adapterCalls };
}

const handlerCalls = (h, rid) =>
  h.calls.filter(([r]) => r === rid).map(([, m]) => m);

export const checks = [
  // =====================================================================
  // normal：materials/cases.json 的 normal —— sidebar-card，delta=[6,6]
  // 相等时竖向优先，滚动获胜，拖动收到一次取消。
  // =====================================================================
  {
    name: 'normal',
    async run(c) {
      await assertDomWiring(c);
      const script = await loadScript('normal-tie.json');
      const h = makeHarness();
      const result = runScript(h.arbiter, script);

      c.equal(result.winner, 'sidebar-scroll', 'normal: 6/6 同距时竖向优先，滚动获胜');
      c.equal(result.winners, ['sidebar-scroll'], 'normal: 全程只有 scroll 一次胜出');
      c.equal(result.cancelCount, 1, 'normal: 落败者恰好收到一次取消');

      const decide = h.arbiter.records.find(
        (r) => r.type === 'pointermove' && r.winner === 'sidebar-scroll',
      );
      c.ok(decide, 'normal: 存在裁决步骤轨迹');
      c.equal(decide.cancels.length, 1, 'normal: 裁决步骤记录一条取消');
      c.equal(decide.cancels[0].to, 'card-drag', 'normal: 被取消的识别器是 card-drag');
      c.equal(decide.cancels[0].reason, 'lost', 'normal: 取消原因为落败');

      const scrollCand = decide.candidates.find((x) => x.id === 'sidebar-scroll');
      const dragCand = decide.candidates.find((x) => x.id === 'card-drag');
      c.equal(scrollCand.distance, 6, 'normal: scroll 触发位移恰为 6 逻辑像素');
      c.equal(dragCand.distance, 6, 'normal: drag 触发位移恰为 6 逻辑像素');
      c.ok(scrollCand.crossed && dragCand.crossed, 'normal: 两个候选在同一步越阈');

      // 真实 DOM 效果：滚动按累计竖向位移驱动（初始 scrollTop=100，最终 dy=22）。
      c.equal(h.sidebar.scrollTop, 78, 'normal: 滚动处理器生效且位置正确');
      c.ok(handlerCalls(h, 'sidebar-scroll').includes('commit'), 'normal: scroll 正常提交');
      c.equal(
        handlerCalls(h, 'card-drag'),
        ['cancel'],
        'normal: drag 从未 start/update/commit，只收到一次 cancel',
      );
      c.equal(
        h.getCard('side-3').style.transform,
        '',
        'normal: 落败 drag 没有残留预览 transform',
      );
      c.equal(h.adapterCalls.acquire.length, 1, 'normal: 首触点获取一次捕获');
      c.equal(h.adapterCalls.release.length, 1, 'normal: 会话结束释放一次捕获');

      // “先超过”的时间顺序：竖向先到 6 -> scroll 单独获胜，drag 仍被取消一次。
      const hOrder = makeHarness();
      hOrder.arbiter.dispatch({ type: 'pointerdown', pointerId: 1, x: 200, y: 100, zone: 'sidebar-card' });
      const below = hOrder.arbiter.dispatch({ type: 'pointermove', pointerId: 1, x: 200, y: 105, zone: 'sidebar-card' });
      c.equal(below.winner, null, 'normal-order: 竖向位移 5 < 6 时继续观望');
      const firstVertical = hOrder.arbiter.dispatch({ type: 'pointermove', pointerId: 1, x: 200, y: 107, zone: 'sidebar-card' });
      c.equal(firstVertical.winner, 'sidebar-scroll', 'normal-order: 竖向先越阈，滚动获胜');
      c.equal(firstVertical.cancels.length, 1, 'normal-order: 横向候选作为落败者收到一次取消');
      c.equal(firstVertical.cancels[0].to, 'card-drag', 'normal-order: 取消对象为 drag');

      // 刷新配置不改变进行中手势的规则（会话快照）。
      const hCfg = makeHarness();
      hCfg.arbiter.setConfig({ threshold: 6 });
      hCfg.arbiter.dispatch({ type: 'pointerdown', pointerId: 1, x: 100, y: 100, zone: 'sidebar-card' });
      const c1 = hCfg.arbiter.dispatch({ type: 'pointermove', pointerId: 1, x: 104, y: 104, zone: 'sidebar-card' });
      c.equal(c1.winner, null, 'config-snapshot: 位移 4 不足 6，不触发');
      hCfg.arbiter.setConfig({ threshold: 1 }); // 模拟重新拉取/保存后的配置
      const c2 = hCfg.arbiter.dispatch({ type: 'pointermove', pointerId: 1, x: 105, y: 105, zone: 'sidebar-card' });
      c.equal(c2.winner, null, 'config-snapshot: 进行中会话仍用快照阈值 6，位移 5 不触发');
      const c3 = hCfg.arbiter.dispatch({ type: 'pointermove', pointerId: 1, x: 106, y: 106, zone: 'sidebar-card' });
      c.equal(c3.winner, 'sidebar-scroll', 'config-snapshot: 到 6/6 按旧快照裁决且竖向优先');
      hCfg.arbiter.dispatch({ type: 'pointerup', pointerId: 1, x: 106, y: 106, zone: 'sidebar-card' });
      hCfg.arbiter.dispatch({ type: 'pointerdown', pointerId: 1, x: 0, y: 0, zone: 'canvas-card' });
      const c4 = hCfg.arbiter.dispatch({ type: 'pointermove', pointerId: 1, x: 1, y: 0, zone: 'canvas-card' });
      c.equal(c4.winner, 'card-drag', 'config-snapshot: 新会话采用刷新后的阈值 1');
    },
  },

  // =====================================================================
  // counterexample：materials/cases.json 的 counterexample —— drag 已胜出
  // 后第二触点才 down：不得改成缩放，原拖动保持。
  // =====================================================================
  {
    name: 'counterexample',
    async run(c) {
      const script = await loadScript('counterexample-after-win.json');
      const h = makeHarness();
      const result = runScript(h.arbiter, script);

      c.equal(result.winners, ['card-drag'], 'counterexample: 只有 drag 胜出，pinch 从未获胜');
      c.equal(result.winner, 'card-drag', 'counterexample: 最终胜者保持 drag');
      c.equal(result.cancelCount, 0, 'counterexample: drag 胜出时无竞争落败者，取消次数为 0');

      const secondDown = h.arbiter.records.find(
        (r) => r.type === 'pointerdown' && r.pointerId === 2,
      );
      c.ok(secondDown, 'counterexample: 轨迹中存在第二触点按下步骤');
      c.equal(secondDown.rejected, true, 'counterexample: 胜出后加入的第二触点被拒绝');
      c.equal(secondDown.note, 'second-pointer-after-win', 'counterexample: 拒绝标记正确');
      c.equal(secondDown.winner, 'card-drag', 'counterexample: 该步骤胜者仍为 drag');
      c.equal(
        h.arbiter.records.filter((r) => r.winner === 'pinch-zoom').length,
        0,
        'counterexample: 任何步骤都没有 pinch 胜者',
      );

      const dragMethods = handlerCalls(h, 'card-drag');
      c.ok(dragMethods.filter((m) => m === 'update').length >= 2, 'counterexample: 原拖动继续收到移动更新');
      c.ok(dragMethods.includes('commit'), 'counterexample: 原拖动正常提交');
      c.ok(!dragMethods.includes('cancel'), 'counterexample: 原拖动没有被取消');
      c.equal(
        h.cards.get('canvas-1').style.transform,
        'translate3d(28px, 10px, 0)',
        'counterexample: 卡片预览位移按累计坐标保留（原拖动保持）',
      );
      c.ok(
        !h.calls.some(([rid]) => rid === 'pinch-zoom'),
        'counterexample: pinch 效果处理器从未被调用',
      );

      // 对照：第二触点在胜出之前加入 -> 允许双指缩放，pinch 获胜。
      const pinchScript = await loadScript('pinch-before-win.json');
      const hp = makeHarness();
      const pr = runScript(hp.arbiter, pinchScript);
      c.equal(pr.winner, 'pinch-zoom', 'pre-win-pinch: 胜出前加入第二触点允许缩放');
      c.equal(pr.winners, ['pinch-zoom'], 'pre-win-pinch: 唯一胜者是 pinch');
      c.equal(pr.cancelCount, 1, 'pre-win-pinch: 落败的 drag 收到一次取消');
      const pinchDecide = hp.arbiter.records.find((r) => r.winner === 'pinch-zoom');
      c.equal(pinchDecide.cancels[0].to, 'card-drag', 'pre-win-pinch: 取消对象为 drag');
      c.ok(handlerCalls(hp, 'pinch-zoom').includes('start'), 'pre-win-pinch: 缩放处理器启动');
      c.ok(handlerCalls(hp, 'pinch-zoom').includes('commit'), 'pre-win-pinch: 缩放提交');
      c.ok(
        Math.abs(hp.view.scale - 160 / 120) < 0.01,
        `pre-win-pinch: 缩放比按间距比计算（实际 scale=${hp.view.scale}）`,
      );
      c.equal(hp.stage.style.transform, 'scale(1.33)', 'pre-win-pinch: 舞台 transform 已发布缩放');
    },
  },

  // =====================================================================
  // recovery：materials/cases.json 的 recovery —— down、阈值内移动、
  // pointercancel：不提交拖动；取消与捕获释放各一次。另覆盖窗口失焦与
  // 胜出后取消的预览回滚。
  // =====================================================================
  {
    name: 'recovery',
    async run(c) {
      const script = await loadScript('recovery-cancel.json');
      const h = makeHarness();
      const result = runScript(h.arbiter, script);

      c.equal(result.winner, null, 'recovery: 阈值内取消，没有胜者');
      c.equal(result.winners, [], 'recovery: 没有任何识别器胜出');
      c.equal(result.cancelCount, 1, 'recovery: 竞争中止恰好产生一次取消');
      c.equal(h.arbiter.capture.acquired, 1, 'recovery: 恰好获取一次捕获');
      c.equal(h.arbiter.capture.released, 1, 'recovery: 恰好释放一次捕获');

      const cancelStep = h.arbiter.records.find((r) => r.type === 'pointercancel');
      c.ok(cancelStep, 'recovery: 轨迹包含 pointercancel 步骤');
      c.equal(cancelStep.aborted, true, 'recovery: 该步骤标记中止');
      c.equal(cancelStep.cancels.length, 1, 'recovery: 取消记录恰好一条');
      c.equal(cancelStep.cancels[0].to, 'card-drag', 'recovery: 取消送达唯一已登记候选 drag');
      c.equal(cancelStep.cancels[0].reason, 'pointercancel', 'recovery: 取消原因是 pointercancel');
      c.equal(cancelStep.captureReleased, [1], 'recovery: 该步释放 pointerId=1 的捕获');

      c.equal(
        handlerCalls(h, 'card-drag'),
        ['cancel'],
        'recovery: drag 只收到 cancel，没有 start/update/commit（不提交拖动）',
      );
      c.equal(h.getCard('canvas-2').style.transform, '', 'recovery: 卡片无预览残留');
      c.equal(h.getCard('canvas-2').dataset.dragged, undefined, 'recovery: 卡片未被标记提交');

      // 捕获适配器接到真实形状的假元素：set/releasePointerCapture 各一次。
      const el = fakeElement();
      const releasedIds = [];
      const capAdapter = {
        acquire(id, node) {
          node?.setPointerCapture?.(id);
        },
        release(id, node) {
          releasedIds.push(id);
          node?.releasePointerCapture?.(id);
        },
      };
      const arb = new GestureArbiter({ config: { threshold: 6 }, capture: capAdapter });
      arb.dispatch({ type: 'pointerdown', pointerId: 1, x: 520, y: 320, zone: 'canvas-card', cardId: 'canvas-2', node: el });
      arb.dispatch({ type: 'pointermove', pointerId: 1, x: 524, y: 322, zone: 'canvas-card', cardId: 'canvas-2', node: el });
      arb.dispatch({ type: 'pointercancel', pointerId: 1, x: 524, y: 322, zone: 'canvas-card', cardId: 'canvas-2', node: el });
      c.equal(releasedIds, [1], 'recovery-capture: 适配器释放捕获恰好一次');
      c.equal(el._captured.size, 0, 'recovery-capture: 假元素上捕获集合已清空');
      c.equal(arb.cancelCount, 1, 'recovery-capture: 取消计数为 1');

      // 窗口失焦路径：abort('window-blur') 同样结束竞争、取消一次并释放捕获。
      const hBlur = makeHarness();
      hBlur.arbiter.dispatch({ type: 'pointerdown', pointerId: 7, x: 300, y: 300, zone: 'canvas-card', cardId: 'canvas-9' });
      hBlur.arbiter.dispatch({ type: 'pointermove', pointerId: 7, x: 303, y: 301, zone: 'canvas-card', cardId: 'canvas-9' });
      hBlur.arbiter.abort('window-blur');
      c.equal(hBlur.arbiter.cancelCount, 1, 'blur: 失焦产生一次取消');
      c.equal(hBlur.arbiter.capture.released, 1, 'blur: 失焦释放一次捕获');
      c.equal(hBlur.arbiter.session, null, 'blur: 当前竞争已结束');
      c.equal(handlerCalls(hBlur, 'card-drag'), ['cancel'], 'blur: drag 收到取消且未提交');

      // 胜出后已发布预览再被 pointercancel：cancel 处理器必须回滚，预览无残留。
      const rbScript = await loadScript('cancel-after-win-rollback.json');
      const hr = makeHarness();
      const rb = runScript(hr.arbiter, rbScript);
      c.equal(rb.winner, 'card-drag', 'rollback: drag 先胜出并发布预览');
      c.equal(rb.cancelCount, 1, 'rollback: 中断恰好一次取消');
      c.equal(
        handlerCalls(hr, 'card-drag'),
        ['start', 'update', 'update', 'cancel'],
        'rollback: 预览 start/update 后收到一次 cancel，无 commit',
      );
      const card3 = hr.cards.get('canvas-3');
      c.equal(card3.style.transform, '', 'rollback: cancel 后 transform 恢复，预览不残留');
      c.ok(!card3.classList.contains('gesture-drag-active'), 'rollback: 拖动激活样式已移除');
      c.equal(card3.dataset.dragged, undefined, 'rollback: 回滚后没有提交标记');
      c.equal(hr.arbiter.capture.released, 1, 'rollback: 中断释放捕获一次');
    },
  },
];

export default checks;
