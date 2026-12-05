// web/app.js
// DOM 事件传播调试器 · 前端控制器（原生 ES 模块，无框架、无构建）。
//
// 关键不变量：
// - 所有传播语义都在 ./engine.js 的可暂停分发器中；本文件只负责搭建模型、
//   渲染与把用户操作接到分发器。
// - 实时步进唯一入口是 stepOnce() -> E.advance()（会执行监听器动作副作用）。
// - 回放（state.replay）只读取 trace.run.steps 渲染，绝不调用 E.advance。

import * as E from './engine.js';

const {
  PHASE_LABEL,
  SHADOW_MODE_LABEL,
  createModel,
  ensureDocument,
  addElement,
  attachShadow,
  addListener,
  removeListener,
  setListenerEnabled,
  removeNode,
  moveNode,
  reorderSibling,
  modelToJSON,
  createRun,
  advance,
  projectView,
  decomposePath,
} = E;

/* ----------------------------- 全局状态 ----------------------------- */

const state = {
  model: createModel(),
  selectedId: 'doc',
  run: null, // 当前 live run（createRun 冻结产物）
  inspectSeq: null, // 检查器回看的步骤 seq；null = 跟随最新
  viewMode: 'observer', // observer | full
  expandedBoundaries: new Set(), // 展开的 open 边界 key
  autoTimer: null,
  replay: null, // { trace, cursor, timer, source }
  liveEffects: [],
  liveExecCount: 0,
  listenerCalls: new Map(), // listenerId -> 跨 live run 执行次数
  traces: [], // 本页完成的录制
  lastScenarioSpec: null,
  mutations: [],
  server: { ok: false, sessionId: null, session: null, sessions: [], sync: '尚未连接' },
};
ensureDocument(state.model);

let effectSeq = 0;

/* ----------------------------- 小工具 ----------------------------- */

const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => [...document.querySelectorAll(sel)];

function esc(v) {
  return String(v ?? '').replace(/[&<>"']/g, (ch) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[ch]));
}

function fmtTime(d) {
  const t = d instanceof Date ? d : new Date(d);
  return `${String(t.getHours()).padStart(2, '0')}:${String(t.getMinutes()).padStart(2, '0')}:${String(t.getSeconds()).padStart(2, '0')}`;
}

let toastTimer = null;
function toast(message, kind = 'info') {
  const box = $('#toast');
  box.textContent = message;
  box.className = `toast show${kind === 'error' ? ' error' : ''}`;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { box.className = 'toast'; }, 3600);
}

function logAction(text) {
  return { type: 'log', text };
}

function glyphFor(node) {
  if (node.kind === 'document') return '📄';
  if (node.kind === 'shadow-root') return node.mode === 'closed' ? '🔒' : '◈';
  return ({
    button: '🔘', section: '🧱', article: '📰', main: '🧱', header: '🧭',
    footer: '🚧', span: '🏷️', p: '¶', a: '🔗', ul: '📋', ol: '📋', li: '•',
    div: '▢',
  })[node.tag] || '▢';
}

function actionSummary(listener) {
  return listener.actions.map((a) => {
    switch (a.type) {
      case 'log': return '📝 日志';
      case 'counter': return `🔢 计数(${a.key})`;
      case 'stop': return a.mode === 'immediate' ? '🛑 stopImmediatePropagation' : '✋ stopPropagation';
      case 'throw': return '⚠️ 抛出异常';
      case 'preventDefault': return '🚫 preventDefault';
      default: return esc(a.type);
    }
  }).join(' ＋ ');
}

function effectText(eff) {
  switch (eff.type) {
    case 'log': return `📝 ${eff.text}`;
    case 'counter': return `🔢 计数器 ${eff.key} = ${eff.value}`;
    case 'stop': return eff.mode === 'immediate' ? '🛑 调用 stopImmediatePropagation()' : '✋ 调用 stopPropagation()';
    case 'throw': return `⚠️ 抛出异常：${eff.message}`;
    case 'preventDefault': return '🚫 调用 preventDefault()';
    default: return String(eff.type);
  }
}

/* --------------------------- 教学场景定义 --------------------------- */

// 每个场景用引擎原语搭树并返回事件配置；checks.mjs 中的三组契约场景由
// test/checks.mjs 直接调用引擎构造，这里的场景用于浏览器中的一键演示。
const SCENARIOS = [
  {
    id: 'stop-prop',
    label: '案例① stopPropagation',
    hint: '预期：a 调用 stopPropagation 后，同一目标节点上的 b 仍执行；容器/页面等后续节点的监听器全部跳过。',
    build(m) {
      const page = addElement(m, { parentId: 'doc', tag: 'section', label: '页面 #page' });
      const box = addElement(m, { parentId: page.id, tag: 'div', label: '容器 #box' });
      const target = addElement(m, { parentId: box.id, tag: 'button', label: '目标 #target' });
      addListener(m, page.id, { name: 'page-捕获', capture: true, actions: [logAction('页面捕获监听器')] });
      addListener(m, page.id, { name: 'page-冒泡', capture: false, actions: [logAction('页面冒泡监听器')] });
      addListener(m, box.id, { name: 'box-冒泡', capture: false, actions: [logAction('容器冒泡监听器（应被跳过）')] });
      addListener(m, target.id, {
        name: 'a',
        actions: [logAction('a 执行：记录后调用 event.stopPropagation()'), { type: 'stop', mode: 'propagation' }],
      });
      addListener(m, target.id, {
        name: 'b',
        actions: [logAction('b 仍执行：stopPropagation 保留当前节点剩余监听器'), { type: 'counter', key: 'bCalls' }],
      });
      return { targetId: target.id, type: 'stop-demo', composed: true, selectId: target.id };
    },
  },
  {
    id: 'stop-immediate',
    label: '案例② stopImmediate',
    hint: '预期：a 调用 stopImmediatePropagation 后，同节点的 b 也被跳过，分发立即结束。',
    build(m) {
      const page = addElement(m, { parentId: 'doc', tag: 'section', label: '页面 #page' });
      const box = addElement(m, { parentId: page.id, tag: 'div', label: '容器 #box' });
      const target = addElement(m, { parentId: box.id, tag: 'button', label: '目标 #target' });
      addListener(m, page.id, { name: 'page-冒泡', capture: false, actions: [logAction('页面冒泡监听器（应被跳过）')] });
      addListener(m, box.id, { name: 'box-冒泡', capture: false, actions: [logAction('容器冒泡监听器（应被跳过）')] });
      addListener(m, target.id, {
        name: 'a',
        actions: [logAction('a 执行：调用 event.stopImmediatePropagation()'), { type: 'stop', mode: 'immediate' }],
      });
      addListener(m, target.id, {
        name: 'b',
        actions: [logAction('b 不应执行（同节点剩余监听器也被立即停止）'), { type: 'counter', key: 'bCalls' }],
      });
      return { targetId: target.id, type: 'stop-immediate-demo', composed: true, selectId: target.id };
    },
  },
  {
    id: 'closed-noncomposed',
    label: '案例③ 封闭根·不组合',
    hint: '预期：composed=false 的事件在 closed shadow root 边界停止；影子内部与 shadow root 自身的监听器执行，宿主及外部节点不进入路径。',
    build(m) {
      const page = addElement(m, { parentId: 'doc', tag: 'section', label: '页面 #page' });
      const panel = addElement(m, { parentId: page.id, tag: 'section', label: '面板 #panel' });
      const host = addElement(m, { parentId: panel.id, tag: 'div', label: '封闭宿主 #closed-host' });
      const root = attachShadow(m, host.id, 'closed', 'closed-root（封闭）');
      const wrap = addElement(m, { parentId: root.id, tag: 'div', label: '影子容器 #shadow-wrap' });
      const secret = addElement(m, { parentId: wrap.id, tag: 'button', label: '秘密内部按钮 #secret-btn' });
      addListener(m, page.id, { name: 'page-捕获', capture: true, actions: [logAction('页面捕获（不应到达）')] });
      addListener(m, page.id, { name: 'page-冒泡', capture: false, actions: [logAction('页面冒泡（不应到达）')] });
      addListener(m, panel.id, { name: 'panel-冒泡', capture: false, actions: [logAction('面板冒泡（不应到达）')] });
      addListener(m, host.id, { name: 'host-外部监听', capture: false, actions: [logAction('宿主收到事件（non-composed 下不应发生）'), { type: 'counter', key: 'hostCalls' }] });
      addListener(m, root.id, { name: 'closed-root-冒泡', capture: false, actions: [logAction('shadow root 自身收到冒泡（边界内最后一站）')] });
      addListener(m, wrap.id, { name: 'wrap-冒泡', capture: false, actions: [logAction('影子容器冒泡')] });
      addListener(m, secret.id, { name: 'secret-目标记录', actions: [logAction('内部目标监听器执行：target 是内部按钮'), { type: 'counter', key: 'secretCalls' }] });
      return { targetId: secret.id, type: 'teach-click', composed: false, selectId: secret.id, hostId: host.id, panelId: panel.id, rootId: root.id };
    },
  },
  {
    id: 'closed-composed',
    label: '案例④ 封闭根·组合·外部视角',
    hint: '预期：composed=true 穿越封闭边界；步进至宿主/外部监听器时，观察者路径的 target 重定向为宿主，封闭根内部节点被遮罩、不泄露标签。',
    build(m) {
      const page = addElement(m, { parentId: 'doc', tag: 'section', label: '页面 #page' });
      const panel = addElement(m, { parentId: page.id, tag: 'section', label: '面板 #panel' });
      const host = addElement(m, { parentId: panel.id, tag: 'div', label: '封闭宿主 #closed-host' });
      const root = attachShadow(m, host.id, 'closed', 'closed-root（封闭）');
      const wrap = addElement(m, { parentId: root.id, tag: 'div', label: '影子容器 #shadow-wrap' });
      const secret = addElement(m, { parentId: wrap.id, tag: 'button', label: '秘密内部按钮 #secret-btn' });
      addListener(m, page.id, { name: 'page-捕获', capture: true, actions: [logAction('页面捕获（最外层）')] });
      addListener(m, panel.id, { name: 'panel-捕获', capture: true, actions: [logAction('面板捕获')] });
      addListener(m, host.id, { name: 'host-捕获（外部观察者）', capture: true, actions: [logAction('宿主捕获：此视角 target 已重定向为宿主')] });
      addListener(m, secret.id, { name: 'secret-目标记录', actions: [logAction('内部目标：真实 target 是 secret-btn'), { type: 'counter', key: 'secretCalls' }] });
      addListener(m, wrap.id, { name: 'wrap-冒泡', capture: false, actions: [logAction('影子容器冒泡')] });
      addListener(m, root.id, { name: 'closed-root-冒泡', capture: false, actions: [logAction('封闭 shadow root 冒泡')] });
      addListener(m, host.id, { name: 'host-冒泡（外部观察者）', capture: false, actions: [logAction('宿主冒泡：观察者路径只显示宿主与外部祖先'), { type: 'counter', key: 'hostCalls' }] });
      addListener(m, panel.id, { name: 'panel-冒泡', capture: false, actions: [logAction('面板冒泡')] });
      addListener(m, page.id, { name: 'page-冒泡', capture: false, actions: [logAction('页面冒泡（最后一站）')] });
      return { targetId: secret.id, type: 'teach-click', composed: true, selectId: host.id, hostId: host.id, panelId: panel.id, rootId: root.id };
    },
  },
  {
    id: 'open-composed',
    label: '案例⑤ 开放根对照',
    hint: '预期：open 根外部观察者的 target 同样重定向为宿主；边界芯片可展开查看内部引用（open 允许访问），用于与 closed 对照。',
    build(m) {
      const page = addElement(m, { parentId: 'doc', tag: 'section', label: '页面 #page' });
      const host = addElement(m, { parentId: page.id, tag: 'div', label: '开放宿主 #open-host' });
      const root = attachShadow(m, host.id, 'open', 'open-root（开放）');
      const wrap = addElement(m, { parentId: root.id, tag: 'div', label: '开放容器 #ow-wrap' });
      const btn = addElement(m, { parentId: wrap.id, tag: 'button', label: '开放内部按钮 #open-btn' });
      addListener(m, page.id, { name: 'page-捕获', capture: true, actions: [logAction('页面捕获')] });
      addListener(m, host.id, { name: 'open-host-捕获', capture: true, actions: [logAction('开放宿主捕获（target 重定向为宿主）')] });
      addListener(m, btn.id, { name: 'open-btn-目标', actions: [logAction('开放根内部目标执行')] });
      addListener(m, wrap.id, { name: 'ow-wrap-冒泡', capture: false, actions: [logAction('开放容器冒泡')] });
      addListener(m, root.id, { name: 'open-root-冒泡', capture: false, actions: [logAction('开放 shadow root 冒泡')] });
      addListener(m, host.id, { name: 'open-host-冒泡', capture: false, actions: [logAction('开放宿主冒泡')] });
      addListener(m, page.id, { name: 'page-冒泡', capture: false, actions: [logAction('页面冒泡')] });
      return { targetId: btn.id, type: 'open-click', composed: true, selectId: host.id, hostId: host.id };
    },
  },
  {
    id: 'demo-full',
    label: '完整教学示例',
    hint: '完整示例：普通节点 + closed 与 open 两个 shadow root、捕获/目标/冒泡监听器与多种副作用。默认对封闭根内按钮发起 composed 事件，可切换目标与 composed。',
    build(m) {
      const app = addElement(m, { parentId: 'doc', tag: 'div', label: '演示应用 #app' });
      const hero = addElement(m, { parentId: app.id, tag: 'section', label: '教学面板 #hero' });
      const plain = addElement(m, { parentId: hero.id, tag: 'button', label: '普通节点按钮 #plain-btn' });
      const closedHost = addElement(m, { parentId: app.id, tag: 'div', label: '组件宿主 #closed-host' });
      const closedRoot = attachShadow(m, closedHost.id, 'closed', 'closed-widget-root');
      const cwWrap = addElement(m, { parentId: closedRoot.id, tag: 'div', label: '组件容器 #cw-wrap' });
      const secret = addElement(m, { parentId: cwWrap.id, tag: 'button', label: '内部按钮 #secret-btn' });
      addElement(m, { parentId: closedRoot.id, tag: 'span', label: '内部说明 #cw-hint' });
      const openHost = addElement(m, { parentId: app.id, tag: 'div', label: '组件宿主 #open-host' });
      const openRoot = attachShadow(m, openHost.id, 'open', 'open-widget-root');
      const owWrap = addElement(m, { parentId: openRoot.id, tag: 'div', label: '开放容器 #ow-wrap' });
      const openBtn = addElement(m, { parentId: owWrap.id, tag: 'button', label: '开放按钮 #open-btn' });

      addListener(m, 'doc', { name: 'document-捕获', capture: true, actions: [logAction('document 捕获：传播最外层')] });
      addListener(m, 'doc', { name: 'document-冒泡', capture: false, actions: [logAction('document 冒泡：传播最后一站')] });
      addListener(m, app.id, { name: 'app-捕获', capture: true, actions: [logAction('#app 捕获')] });
      addListener(m, app.id, { name: 'app-冒泡', capture: false, actions: [logAction('#app 冒泡')] });
      addListener(m, hero.id, { name: 'hero-捕获', capture: true, actions: [logAction('#hero 捕获')] });
      addListener(m, hero.id, { name: 'hero-冒泡', capture: false, actions: [logAction('#hero 冒泡')] });
      addListener(m, plain.id, { name: 'plain-a', actions: [logAction('普通按钮目标监听器 a'), { type: 'counter', key: 'plainCalls' }] });
      addListener(m, plain.id, { name: 'plain-b', actions: [logAction('普通按钮目标监听器 b')] });

      addListener(m, closedHost.id, { name: 'closed-host-捕获', capture: true, actions: [logAction('封闭宿主捕获：外部观察者 target=宿主')] });
      addListener(m, closedHost.id, { name: 'closed-host-冒泡', capture: false, actions: [logAction('封闭宿主冒泡：封闭内部路径已被遮罩')] });
      addListener(m, closedRoot.id, { name: 'closed-root-冒泡', capture: false, actions: [logAction('closed shadow root 冒泡')] });
      addListener(m, cwWrap.id, { name: 'cw-wrap-捕获', capture: true, actions: [logAction('影子容器捕获')] });
      addListener(m, cwWrap.id, { name: 'cw-wrap-冒泡', capture: false, actions: [logAction('影子容器冒泡')] });
      addListener(m, secret.id, { name: 'secret-目标记录', actions: [logAction('内部目标：{target}'), { type: 'counter', key: 'secretCalls' }] });
      addListener(m, secret.id, { name: 'secret-目标计数', actions: [{ type: 'counter', key: 'secretExtra' }] });

      addListener(m, openHost.id, { name: 'open-host-捕获', capture: true, actions: [logAction('开放宿主捕获')] });
      addListener(m, openHost.id, { name: 'open-host-冒泡', capture: false, actions: [logAction('开放宿主冒泡')] });
      addListener(m, openRoot.id, { name: 'open-root-冒泡', capture: false, actions: [logAction('open shadow root 冒泡')] });
      addListener(m, owWrap.id, { name: 'ow-wrap-冒泡', capture: false, actions: [logAction('开放容器冒泡')] });
      addListener(m, openBtn.id, { name: 'open-btn-目标', actions: [logAction('开放按钮目标执行')] });

      return { targetId: secret.id, type: 'teach-click', composed: true, selectId: secret.id, hostId: closedHost.id };
    },
  },
];

function buildStarter() {
  const m = state.model;
  const app = addElement(m, { parentId: 'doc', tag: 'div', label: '演示应用 #app' });
  const card = addElement(m, { parentId: app.id, tag: 'section', label: '卡片 #card' });
  const btn = addElement(m, { parentId: card.id, tag: 'button', label: '开始按钮 #start-btn' });
  addListener(m, app.id, { name: 'app-捕获示例', capture: true, actions: [logAction('捕获阶段：从 #app 向下')] });
  addListener(m, card.id, { name: 'card-冒泡示例', capture: false, actions: [logAction('冒泡阶段：到达 #card')] });
  addListener(m, btn.id, { name: 'button-目标示例', actions: [logAction('目标阶段：按钮监听器执行')] });
  state.selectedId = btn.id;
  $('#event-type').value = 'demo-click';
  $('#event-composed').checked = false;
}

/* --------------------------- 上下文与高亮 --------------------------- */

function activeContext() {
  if (state.replay) {
    const trace = state.replay.trace;
    const step = state.replay.cursor >= 0 ? trace.run.steps[state.replay.cursor] : null;
    return { mode: 'replay', steps: trace.run.steps, step, path: trace.run.path };
  }
  if (state.run) {
    const steps = state.run.steps;
    let step = null;
    if (state.inspectSeq != null) step = steps.find((s) => s.seq === state.inspectSeq) || null;
    if (!step && steps.length) step = steps[steps.length - 1];
    return { mode: 'live', steps, step, path: state.run.path, run: state.run };
  }
  return null;
}

function nodeRunClass(id) {
  const ctx = activeContext();
  if (!ctx) return '';
  const cls = [];
  if (ctx.path?.some((n) => n.id === id)) cls.push('in-path');
  if (ctx.step?.node?.id === id) {
    cls.push('is-current');
    if (ctx.step.kind === 'skip') cls.push('is-skip');
  }
  return cls.join(' ');
}

/* ----------------------------- 渲染：构建器 ----------------------------- */

function renderTargetSelect() {
  const sel = $('#target-select');
  const current = state.run?.targetId || sel.value || state.selectedId;
  const options = [state.model.nodes.get('doc'), ...[...state.model.nodes.values()].filter((n) => n.kind === 'element')]
    .filter(Boolean);
  sel.innerHTML = options
    .map((n) => `<option value="${esc(n.id)}">${esc(n.label)} [${n.tag}] · ${esc(n.id)}</option>`)
    .join('');
  if ([...sel.options].some((o) => o.value === current)) sel.value = current;
}

function outlineNode(node, depth) {
  const kids = E.childrenOf(state.model, node.id);
  const shadow = node.kind === 'element' && node.shadowRootId ? state.model.nodes.get(node.shadowRootId) : null;
  const listenerCount = (state.model.listeners.get(node.id) || []).length;
  const selected = state.selectedId === node.id;
  const runCls = nodeRunClass(node.id);
  const badges = [];
  if (node.kind === 'document') badges.push('<span class="badge">document</span>');
  if (node.kind === 'shadow-root') {
    badges.push(`<span class="badge badge-shadow ${node.mode}">${node.mode === 'closed' ? '🔒 closed' : '◈ open'}</span>`);
  }
  if (listenerCount) badges.push(`<span class="badge badge-listeners">${listenerCount} 监听器</span>`);

  const actionButtons = node.kind === 'document' ? '' : `
    <button type="button" data-act="up" data-id="${esc(node.id)}" title="与上一个兄弟交换">↑</button>
    <button type="button" data-act="down" data-id="${esc(node.id)}" title="与下一个兄弟交换">↓</button>
    <button type="button" data-act="add-child" data-id="${esc(node.id)}" title="在此节点下添加普通节点">＋子</button>
    ${node.kind === 'element' && !node.shadowRootId ? `<button type="button" data-act="add-shadow" data-id="${esc(node.id)}" title="挂载 Shadow Root">◈</button>` : ''}
    <button type="button" class="danger" data-act="delete" data-id="${esc(node.id)}" title="删除节点及其子树">🗑</button>`;

  return `
  <div class="tree-branch">
    <div class="tree-row ${selected ? 'selected' : ''} ${runCls}" data-id="${esc(node.id)}" style="--depth:${depth}">
      <button type="button" class="tree-select" data-act="select" data-id="${esc(node.id)}" title="选中节点">
        <span class="tree-glyph">${glyphFor(node)}</span>
        <span class="tree-label">${esc(node.label)}</span>
        ${badges.join('')}
      </button>
      <span class="tree-actions">${actionButtons}</span>
    </div>
    ${shadow ? outlineNode(shadow, depth + 1) : ''}
    ${kids.map((k) => outlineNode(k, depth + 1)).join('')}
  </div>`;
}

function renderTreeOutline() {
  $('#tree-outline').innerHTML = outlineNode(state.model.nodes.get('doc'), 0);
}

function renderNodeEditor() {
  const box = $('#node-editor');
  const node = state.model.nodes.get(state.selectedId) || state.model.nodes.get('doc');
  state.selectedId = node.id;
  const listeners = state.model.listeners.get(node.id) || [];
  const shadow = node.kind === 'element' && node.shadowRootId ? state.model.nodes.get(node.shadowRootId) : null;

  const listenerRows = listeners.length ? listeners.map((l) => `
    <li class="listener-row ${l.enabled ? '' : 'disabled'}">
      <input type="checkbox" class="listen-toggle" data-listen-act="toggle" data-lid="${esc(l.id)}" ${l.enabled ? 'checked' : ''} title="启用/禁用该监听器" />
      <div class="listener-info">
        <div class="listener-name">
          ${esc(l.name)}
          <span class="badge-phase ${l.capture ? 'capture' : 'bubble'}">${l.capture ? '捕获 capture' : '冒泡 bubble'}</span>
          <span class="listener-calls" data-call-badge="${esc(l.id)}">×${state.listenerCalls.get(l.id) || 0}</span>
        </div>
        <div class="listener-actions">${actionSummary(l)}</div>
      </div>
      <button type="button" class="mini-del" data-listen-act="delete" data-lid="${esc(l.id)}" title="删除监听器">✕</button>
    </li>`).join('') : '<li class="empty-mini">该节点还没有监听器。添加后，下一次分发开始时进入快照。</li>';

  box.innerHTML = `
    <div class="editor-head">
      <div class="editor-title">
        <strong>${glyphFor(node)} ${esc(node.label)}</strong>
        <code>${esc(node.id)}</code>
      </div>
      <div class="editor-meta">
        <span>kind=${node.kind}</span>
        <span>tag=${esc(node.tag)}</span>
        ${node.mode ? `<span class="badge badge-shadow ${node.mode}">${SHADOW_MODE_LABEL[node.mode]}</span>` : ''}
        ${shadow ? `<span>shadowRoot=<code>${esc(shadow.id)}</code></span>` : ''}
      </div>
      <div class="editor-actions">
        <button type="button" class="btn btn-sm" data-editor-act="add-child">＋ 添加子节点</button>
        ${node.kind === 'element' && !node.shadowRootId ? '<button type="button" class="btn btn-sm" data-editor-act="add-shadow">◈ 挂载 Shadow Root</button>' : ''}
        ${shadow ? `<button type="button" class="btn btn-sm" data-editor-act="select-shadow">进入 Shadow Root 编辑</button>` : ''}
        ${node.kind !== 'document' ? '<button type="button" class="btn btn-sm" data-editor-act="delete" style="color:var(--danger)">🗑 删除节点</button>' : ''}
      </div>
    </div>
    <h3>监听器（${listeners.length}）</h3>
    <ul class="listener-list">${listenerRows}</ul>
    <form class="listener-form" id="listener-form">
      <input type="text" id="ln-name" placeholder="监听器名称，如 inner-log" maxlength="40" required />
      <select id="ln-phase">
        <option value="bubble">冒泡监听器（capture=false）</option>
        <option value="capture">捕获监听器（capture=true）</option>
      </select>
      <select id="ln-action">
        <option value="log">行为：记录副作用日志</option>
        <option value="counter">行为：计数器 +1</option>
        <option value="stopPropagation">行为：调用 stopPropagation</option>
        <option value="stopImmediate">行为：调用 stopImmediatePropagation</option>
        <option value="throw">行为：抛出异常（错误隔离演示）</option>
      </select>
      <input type="text" id="ln-text" placeholder="日志文本（可选，支持 {target} / {currentTarget}）" maxlength="120" />
      <button type="submit" class="btn btn-primary">＋ 注册监听器（下次分发生效）</button>
    </form>
    <p class="form-hint">分发进行中注册的监听器不会进入本次冻结集合；在目标节点上，捕获与冒泡监听器都按注册顺序于 target 阶段执行。</p>
  `;
}

function updateListenerCallBadges() {
  $$('[data-call-badge]').forEach((el) => {
    el.textContent = `×${state.listenerCalls.get(el.dataset.callBadge) || 0}`;
  });
}

function renderBuilder() {
  renderTargetSelect();
  renderTreeOutline();
  renderNodeEditor();
}

/* ----------------------------- 渲染：画布 ----------------------------- */

function stageNode(node, depth) {
  const runCls = nodeRunClass(node.id);
  const selected = state.selectedId === node.id;
  const kids = E.childrenOf(state.model, node.id);
  const shadow = node.kind === 'element' && node.shadowRootId ? state.model.nodes.get(node.shadowRootId) : null;

  if (node.kind === 'document') {
    return `
      <div class="stage-doc ${runCls}" data-stage-id="${esc(node.id)}">
        <div class="stage-node-head"><span>📄</span><code>#document</code><span class="stage-label">${esc(node.label)}</span></div>
        <div class="stage-children">${kids.map((k) => stageNode(k, depth + 1)).join('')}</div>
      </div>`;
  }
  if (node.kind === 'shadow-root') {
    return `
      <div class="stage-shadow ${node.mode} ${runCls}" data-stage-id="${esc(node.id)}">
        <div class="shadow-head">
          ${node.mode === 'closed' ? '🔒' : '◈'} ${node.mode === 'closed' ? '封闭 Shadow Root（closed）' : '开放 Shadow Root（open）'}
          <code>${esc(node.label)}</code>
        </div>
        <div class="stage-children shadow-children">${kids.map((k) => stageNode(k, depth + 1)).join('')}</div>
      </div>`;
  }
  return `
    <div class="stage-el ${selected ? 'selected' : ''} ${runCls}" data-stage-id="${esc(node.id)}" data-act="select-stage" data-id="${esc(node.id)}" role="button" tabindex="0">
      <div class="stage-node-head">
        <span class="tag-pill">&lt;${esc(node.tag)}&gt;</span>
        <span class="stage-label">${esc(node.label)}</span>
      </div>
      <div class="stage-children">
        ${shadow ? stageNode(shadow, depth + 1) : ''}
        ${kids.map((k) => stageNode(k, depth + 1)).join('')}
      </div>
    </div>`;
}

function renderStage() {
  $('#stage').innerHTML = stageNode(state.model.nodes.get('doc'), 0);
}

/* ----------------------------- 渲染：检查器 ----------------------------- */

function pathNodeChip(n, opts = {}) {
  const targetCls = opts.targetId && n.id === opts.targetId ? ' target' : '';
  const srCls = n.kind === 'shadow-root' ? ' sr' : '';
  return `<span class="pchip pnode${targetCls}${srCls}" data-path-item="node" data-path-id="${esc(n.id)}">
    <span>${glyphFor(n)} ${esc(n.label)}</span>
    <small>&lt;${esc(n.tag)}&gt; · ${esc(n.id)}</small>
  </span>`;
}

function boundaryCrossChip(b) {
  return `<span class="pchip pcross" data-path-item="boundary-cross" data-mode="${esc(b.mode || '')}">
    <span>⇡ 跨越 ${b.mode === 'closed' ? '封闭' : '开放'} Shadow 边界</span>
    <small>${esc(b.rootLabel)} → 宿主 ${esc(b.hostLabel)}</small>
  </span>`;
}

function observerPathHTML(view, step) {
  const expandKeyBase = `seq${step.seq}`;
  const chips = view.items.map((it, i) => {
    const arrow = i > 0 ? '<span class="path-arrow" aria-hidden="true">→</span>' : '';
    let chip = '';
    if (it.kind === 'node') {
      chip = `<span class="pchip pnode ${it.role === 'visible-target' ? 'target' : ''}" data-path-item="node" data-path-id="${esc(it.id)}">
        <span>${glyphFor({ kind: it.nodeKind, tag: it.tag, mode: it.mode })} ${esc(it.label)}</span>
        <small>&lt;${esc(it.tag)}&gt;${it.role === 'visible-target' ? ' · 观察者可见 target' : ` · ${esc(it.id)}`}</small>
      </span>`;
    } else if (it.kind === 'boundary-hidden') {
      chip = `<span class="pchip pboundary boundary-hidden" data-path-item="boundary-hidden" data-mode="closed">
        <span>🔒 封闭 Shadow Root 边界</span>
        <small>内部 ${it.hiddenCount} 个节点对外部观察者不可见；target → 宿主 ${esc(it.hostLabel)}</small>
      </span>`;
    } else if (it.kind === 'boundary-open') {
      const key = `${expandKeyBase}:b${it.boundaryIndex}`;
      const expanded = state.expandedBoundaries.has(key);
      chip = `<span class="pchip pboundary boundary-open" data-path-item="boundary-open" data-mode="open">
        <span>◈ 开放 Shadow Root 边界</span>
        <small>内部 ${it.hiddenCount} 个节点（open 可访问）；target 仍重定向为宿主 ${esc(it.hostLabel || '')}</small>
        <button type="button" class="chip-expand" data-expand-boundary="${it.boundaryIndex}" data-expand-key="${esc(key)}">${expanded ? '收起内部' : '展开内部节点'}</button>
        ${expanded ? `<span class="chip-inner-list">${(it.hiddenNodes || []).map((hn) => `<span class="chip-inner-item">${glyphFor({ kind: hn.nodeKind, tag: hn.tag })} ${esc(hn.label)} [${esc(hn.id)}]</span>`).join('')}</span>` : ''}
      </span>`;
    } else if (it.kind === 'boundary-cross') {
      chip = boundaryCrossChip(it);
    }
    return arrow + chip;
  }).join('');

  return `
    <div class="path-chain" data-testid="observer-path-chain">${chips}</div>
    <p class="path-caption">当前观察者（正在执行的监听器所在作用域）：<b>${esc(step.node.label)}</b>
      ｜ 该视角 <b>event.target</b>：<b>${esc(view.targetVisible.label)}</b>${view.targetVisible.retargeted ? '（已重定向到宿主）' : '（原始目标）'}</p>`;
}

function fullPathHTML(path) {
  const { segments, boundaries } = decomposePath(path);
  const chips = [];
  segments.forEach((seg, k) => {
    seg.nodes.forEach((n) => chips.push(pathNodeChip(n, { targetId: path[0]?.id })));
    const b = boundaries.find((x) => x.index === k);
    if (b) chips.push(boundaryCrossChip(b));
  });
  return `
    <div class="path-chain">${chips.join('<span class="path-arrow" aria-hidden="true">→</span>')}</div>
    <p class="path-caption">调试器内部完整路径（冻结快照，包含封闭根内部，仅供教学对照；单步主视图默认使用观察者投影）。</p>`;
}

function effectsHTML(step) {
  if (!step.effects?.length && step.kind === 'invoke') {
    return '<div class="effect-item log"><span>•</span><span>该监听器没有配置额外副作用；调用本身已计入时间线与执行次数。</span></div>';
  }
  return `<div class="effect-list">${step.effects.map((eff) => {
    const cls = eff.type === 'throw' ? 'throw' : eff.type === 'stop' ? 'stop' : eff.type === 'counter' ? 'counter' : eff.type === 'preventDefault' ? 'preventDefault' : 'log';
    return `<div class="effect-item ${cls}"><span>${esc(effectText(eff))}</span></div>`;
  }).join('')}</div>`;
}

function stepCardHTML(step, mode, total) {
  const isReplay = mode === 'replay';
  const stale = !isReplay && !state.model.nodes.has(step.node.id);
  const st = step.eventStateAfter || {};
  return `
  <div class="step-card" data-testid="step-card" data-seq="${step.seq}">
    <div class="step-card-head">
      <span class="step-seq">STEP ${step.seq + 1}/${total}</span>
      <span class="kind-badge ${step.kind}">${step.kind === 'invoke' ? '▶ 执行监听器' : '⏭ 跳过条目'}</span>
      <span class="badge-phase ${step.phase}">${PHASE_LABEL[step.phase]}</span>
      ${isReplay ? '<span class="replay-banner">回放记录 · 未重新执行</span>' : ''}
    </div>
    <div class="step-card-body">
      <div class="step-line"><span class="k">监听器</span><span class="v">${esc(step.listener.name)}</span><code>${esc(step.listener.id)}</code></div>
      <div class="step-line"><span class="k">所在节点</span><span class="v">${glyphFor({ kind: step.node.kind, tag: step.node.tag, mode: step.node.mode })} ${esc(step.node.label)}</span>
        <code>&lt;${esc(step.node.tag)}&gt;</code><code>${esc(step.node.id)}</code>
        ${stale ? '<span class="stage-stale">⚠ 该节点已在暂停后被移动/删除（本次路径仍按冻结快照执行）</span>' : ''}
      </div>
      <div class="visible-target-box" data-testid="visible-target">
        <div>观察者视角 event.target：<span class="vt-label">${esc(step.view.targetVisible.label)}</span></div>
        <div class="vt-meta">${esc(step.view.targetVisible.nodeKind)} &lt;${esc(step.view.targetVisible.tag)}&gt; · ${esc(step.view.targetVisible.id)}
          ${step.view.targetVisible.retargeted ? ` · 已跨 Shadow 边界重定向（${esc(step.view.targetVisible.shadowMode || '')}）` : ' · 未重定向'}</div>
      </div>
      ${step.error ? `<div class="error-box">监听器异常已被分发器捕获：${esc(step.error)}</div>` : ''}
      <div><div class="step-line"><span class="k">副作用</span></div>${effectsHTML(step)}</div>
      <div class="event-state">
        <span class="state-chip ${st.propagationStopped ? 'on' : ''}" data-testid="state-prop">propagationStopped=${!!st.propagationStopped}</span>
        <span class="state-chip ${st.immediateStopped ? 'on' : ''}" data-testid="state-immediate">immediateStopped=${!!st.immediateStopped}</span>
      </div>
    </div>
  </div>`;
}

function planOverviewHTML(ctx) {
  if (ctx.mode === 'replay') {
    const t = state.replay.trace;
    return `<div class="empty-hint">
      <strong>回放准备</strong>：轨迹「${esc(t.name)}」共 ${ctx.steps.length} 条已记录步骤。<br/>
      使用「下一步」或右侧回放控制逐条重放；界面只读取记录渲染，<strong>不会调用任何监听器、不会增加执行计数</strong>。
    </div>`;
  }
  const run = ctx.run;
  const stationLines = run.stations.map((s) =>
    `<li><span class="badge-phase ${s.phase}">${PHASE_LABEL[s.phase]}</span> ${esc(s.node.label)} —— ${s.listeners.length} 个监听器（${s.listeners.map((l) => esc(l.name)).join('、') || '无'}）</li>`).join('');
  return `<div class="empty-hint" data-testid="plan-overview">
    <strong>分发计划已冻结</strong>：事件 <code>${esc(run.eventType)}</code> · composed=${run.composed} ·
    路径 <b>${run.path.length}</b> 个节点 · 监听器条目 <b>${run.entries.length}</b> · 阶段块 <b>${run.stations.length}</b>。
    <ul style="margin:8px 0 0;padding-left:18px;display:flex;flex-direction:column;gap:4px">${stationLines}</ul>
    <p style="margin:8px 0 0">点击「⏭ 下一步」逐条执行；暂停期间的任何树编辑都不影响本计划。</p>
  </div>`;
}

function renderStepList(steps, currentStep) {
  const list = $('#step-list');
  if (!steps?.length) {
    list.innerHTML = '<li class="empty-mini">暂无步骤</li>';
    return;
  }
  list.innerHTML = steps.map((s) => `
    <li>
      <button type="button" class="step-row ${currentStep?.seq === s.seq ? 'current' : ''}" data-seq="${s.seq}" data-testid="step-row">
        <span class="step-num">#${s.seq + 1}</span>
        <span class="step-dot ${s.kind === 'skip' ? 'skip' : s.phase}"></span>
        <span class="step-main">${esc(s.listener.name)} <span class="step-node">@${esc(s.node.label)}</span></span>
        <span class="step-icon">${s.kind === 'skip' ? '⏭' : s.error ? '⚠️' : '✓'}</span>
      </button>
    </li>`).join('');
  const cur = list.querySelector('.step-row.current');
  if (cur) cur.scrollIntoView({ block: 'nearest' });
}

function renderInspector() {
  const detail = $('#step-detail');
  const pathBox = $('#path-view');
  const fullBox = $('#full-path-view');
  $('#view-observer').classList.toggle('active', state.viewMode === 'observer');
  $('#view-full').classList.toggle('active', state.viewMode === 'full');
  pathBox.hidden = state.viewMode !== 'observer';
  fullBox.hidden = state.viewMode !== 'full';

  const ctx = activeContext();
  if (!ctx) {
    detail.innerHTML = '<div class="empty-hint">开始分发后，每一步显示<strong>当前监听器视角</strong>下的传播路径、重定向 target 与副作用。</div>';
    pathBox.innerHTML = '';
    fullBox.innerHTML = '';
    renderStepList([]);
    return;
  }

  renderStepList(ctx.steps, ctx.step);
  if (ctx.step) {
    detail.innerHTML = stepCardHTML(ctx.step, ctx.mode, ctx.steps.length);
    pathBox.innerHTML = observerPathHTML(ctx.step.view, ctx.step);
    fullBox.innerHTML = fullPathHTML(ctx.path);
  } else {
    detail.innerHTML = planOverviewHTML(ctx);
    pathBox.innerHTML = fullPathHTML(ctx.path);
    fullBox.innerHTML = fullPathHTML(ctx.path);
  }
}

/* ----------------------------- 渲染：副作用 ----------------------------- */

function renderEffects() {
  const box = $('#effect-log');
  $('#live-exec-count').textContent = String(state.liveExecCount);
  if (!state.liveEffects.length) {
    box.innerHTML = '<div class="empty-hint">实时运行时，每个监听器的调用与计数器 / stop / 抛错等副作用会记录在这里。</div>';
    return;
  }
  box.innerHTML = state.liveEffects.map((l) =>
    `<div class="log-line ${l.cls}"><span class="log-time">${fmtTime(l.time)}</span>${esc(l.text)}</div>`).join('');
  box.scrollTop = box.scrollHeight;
}

function renderReplayEffects() {
  const head = $('#replay-effect-head');
  const box = $('#replay-effect-log');
  if (!state.replay) {
    head.hidden = true;
    box.innerHTML = '';
    return;
  }
  head.hidden = false;
  const { trace, cursor } = state.replay;
  const steps = trace.run.steps;
  const lines = [];
  for (let i = 0; i <= cursor && i < steps.length; i += 1) {
    const s = steps[i];
    lines.push({
      cls: 'replay',
      text: `[回放 #${s.seq + 1}] ${s.kind === 'skip' ? '⏭ 跳过' : PHASE_LABEL[s.phase] + ' 执行'}｜${s.node.label} · ${s.listener.name}`,
    });
    for (const eff of s.effects || []) lines.push({ cls: 'replay', text: `   ↳ ${effectText(eff)}` });
  }
  box.innerHTML = lines.length
    ? lines.map((l) => `<div class="log-line ${l.cls}">${esc(l.text)}</div>`).join('')
    : '<div class="empty-hint">回放推进后，这里显示记录中的副作用（只读，不会真实执行）。</div>';
  box.scrollTop = box.scrollHeight;
}

/* ----------------------------- 渲染：会话/轨迹库 ----------------------------- */

function traceRowHTML(t, replayAttr) {
  const outcome = t.run ? `执行 ${t.run.executedCount ?? t.run.steps?.filter((s) => s.kind === 'invoke').length ?? 0} · 步骤 ${t.run.steps?.length ?? 0}` : '';
  return `
  <div class="trace-row" data-testid="trace-row">
    <div class="tr-main">
      <div class="tr-name">${esc(t.name || t.id)}</div>
      <div class="tr-meta">${esc(t.createdAt || '')} ｜ ${outcome}</div>
    </div>
    <button type="button" class="btn btn-sm btn-primary" ${replayAttr}>▶ 回放</button>
  </div>`;
}

function renderTraceLibrary() {
  const box = $('#trace-library');
  const parts = ['<div class="trace-group-label">本页录制（' + state.traces.length + '）</div>'];
  if (!state.traces.length) parts.push('<div class="trace-empty">完成一次分发后，这里会出现可回放的记录；回放不会再次执行监听器。</div>');
  for (const t of state.traces) parts.push(traceRowHTML(t, `data-replay-local="${esc(t.id)}" data-testid="replay-local-btn"`));

  const serverTraces = state.server.session?.traces || [];
  if (state.server.ok) {
    parts.push(`<div class="trace-group-label">Go 会话服务中的轨迹（${serverTraces.length}）</div>`);
    if (!serverTraces.length) parts.push('<div class="trace-empty">当前会话暂无已上传轨迹（完成分发会自动上传）。</div>');
    for (const tr of serverTraces) {
      const t = tr.payload;
      if (!t || !t.run) continue;
      parts.push(traceRowHTML(t, `data-replay-server="${esc(tr.id)}" data-testid="replay-server-btn"`));
    }
  }
  box.innerHTML = parts.join('');
}

function renderSessionPanel() {
  const info = $('#session-info');
  if (!state.server.ok) {
    info.innerHTML = `<span class="session-sync-fail">● 未连接 Go 服务（纯前端模式，调试与回放仍可用）</span>
      <span>启动方式：在仓库根目录执行 <code>go run .</code>，浏览器打开 <code>http://127.0.0.1:8090</code>。</span>`;
  } else {
    const s = state.server.session;
    info.innerHTML = `
      <span><span class="session-sync-ok">● 已连接 Go 本地会话服务</span> 当前会话 <code>${esc(state.server.sessionId || '')}</code>${s ? ` · ${esc(s.name)}` : ''}</span>
      <span>服务端轨迹 ${s?.traces?.length ?? 0} 条 ｜ 同步状态：${esc(state.server.sync)}</span>`;
  }
  const list = $('#server-sessions');
  list.innerHTML = (state.server.sessions || []).length
    ? state.server.sessions.map((s) => `
      <div class="server-session-row ${s.id === state.server.sessionId ? 'active' : ''}">
        <span class="ss-name">${esc(s.name)}</span>
        <span class="ss-meta">${s.traceCount} 轨迹</span>
        <button type="button" class="btn btn-sm" data-open-session="${esc(s.id)}">打开</button>
      </div>`).join('')
    : '<div class="trace-empty">暂无服务端会话</div>';
  renderTraceLibrary();
}

/* ----------------------------- 传输控制渲染 ----------------------------- */

function stopAuto() {
  if (state.autoTimer) { clearInterval(state.autoTimer); state.autoTimer = null; }
}
function stopReplayAuto() {
  if (state.replay?.timer) { clearInterval(state.replay.timer); state.replay.timer = null; }
}

function renderTransport() {
  const run = state.run;
  const replay = state.replay;
  $('#btn-start').disabled = !!run || !!replay;
  $('#btn-step').disabled = !run || run.status === 'done' || !!replay;
  $('#btn-auto').disabled = !run || run.status === 'done' || !!replay;
  $('#btn-auto').textContent = state.autoTimer ? '⏸ 暂停自动' : '▶ 自动播放';
  $('#btn-reset').disabled = !run || !!replay;
  $('#btn-replay').disabled = state.traces.length === 0 || !!replay;

  $('#replay-bar').hidden = !replay;
  if (replay) {
    const n = replay.trace.run.steps.length;
    $('#replay-title').textContent = `回放模式 · ${replay.trace.name}（只读）`;
    $('#replay-cursor').textContent = replay.cursor < 0 ? `准备 0/${n}` : `${replay.cursor + 1}/${n}`;
    $('#replay-auto').textContent = replay.timer ? '⏸ 暂停回放' : '自动回放';
  }

  const rs = $('#run-status');
  if (replay) {
    rs.innerHTML = `<span class="replay-badge">回放中</span> 正在只读重放「${esc(replay.trace.name)}」，监听器副作用不会再次执行`;
    return;
  }
  if (!run) {
    rs.textContent = '未开始 —— 选择目标后点击「开始分发」';
    return;
  }
  if (run.steps.length === 0) {
    rs.innerHTML = `✅ 计划已冻结：路径 <b>${run.path.length}</b> 节点 · 监听器 <b>${run.entries.length}</b> 条 —— 点击「下一步」`;
    return;
  }
  if (run.status !== 'done') {
    const stop = run.immediateStopped
      ? '<span class="status-immediate">stopImmediatePropagation 已触发</span>'
      : run.propagationStopped ? '<span class="status-stop">stopPropagation 已触发</span>' : '';
    rs.innerHTML = `进行中：条目 ${run.cursor}/${run.entries.length} ｜ 实际执行 <b>${run.executedCount}</b> ｜ 跳过 <b>${run.skippedCount}</b> ${stop}`;
    return;
  }
  const verdict = run.immediateStopped
    ? '<span class="status-immediate">立即停止</span>'
    : run.propagationStopped ? '<span class="status-stop">传播停止（当前节点剩余监听已保留）</span>'
      : '<span class="status-ok">完整传播完成</span>';
  rs.innerHTML = `完成：步骤 ${run.steps.length} ｜ 执行 <b>${run.executedCount}</b> ｜ 跳过 <b>${run.skippedCount}</b> ｜ 异常 ${run.errorCount} ${verdict} —— 可「回放本次记录」`;
}

function renderAll() {
  renderBuilder();
  renderStage();
  renderInspector();
  renderTransport();
  renderEffects();
  renderReplayEffects();
  renderSessionPanel();
}

/* ----------------------------- 运行控制 ----------------------------- */

function readEventSpec() {
  return {
    type: $('#event-type').value.trim() || 'demo-event',
    composed: $('#event-composed').checked,
    targetId: $('#target-select').value,
  };
}

function startRun() {
  if (state.replay) exitReplay();
  stopAuto();
  const spec = readEventSpec();
  if (!state.model.nodes.has(spec.targetId)) {
    toast('请先选择有效的分发目标节点', 'error');
    return;
  }
  state.run = createRun(state.model, spec);
  state.inspectSeq = null;
  state.expandedBoundaries.clear();
  state.mutations = [];
  $('#freeze-note').innerHTML =
    '🔒 <b>本次分发已冻结传播路径与监听器集合</b>：暂停期间在左侧移动 / 删除节点、注册或删除监听器，都不会改变本次路径；'
    + '新注册的监听器从下一次分发才参与。';
  renderInspector();
  renderStage();
  renderTransport();
  renderBuilder(); // 刷新目标下拉等状态
  toast(`分发已开始：冻结 ${state.run.path.length} 个路径节点、${state.run.entries.length} 个监听器条目`);
}

function handleLiveStep(step) {
  if (step.kind === 'invoke') {
    state.liveExecCount += 1;
    state.listenerCalls.set(step.listener.id, (state.listenerCalls.get(step.listener.id) || 0) + 1);
    state.liveEffects.push({
      id: ++effectSeq, time: new Date(), cls: 'invoke',
      text: `[#${step.seq + 1}] ${PHASE_LABEL[step.phase]}｜${step.node.label} · 监听器「${step.listener.name}」执行`,
    });
  } else {
    const reason = step.skipReason === 'stopImmediatePropagation'
      ? 'stopImmediatePropagation（同节点剩余监听器也立即跳过）'
      : 'stopPropagation（后续节点不再传播；当前节点同块监听器已执行）';
    state.liveEffects.push({
      id: ++effectSeq, time: new Date(), cls: 'skip',
      text: `[#${step.seq + 1}] ⏭ 跳过「${step.listener.name}」@${step.node.label} —— ${reason}`,
    });
  }
  for (const eff of step.effects || []) {
    const cls = eff.type === 'throw' ? 'throw' : eff.type === 'stop' ? 'stop' : eff.type === 'counter' ? 'counter' : 'log';
    state.liveEffects.push({ id: ++effectSeq, time: new Date(), cls, text: `    ↳ ${effectText(eff)}` });
  }
  if (state.liveEffects.length > 600) state.liveEffects.splice(0, state.liveEffects.length - 600);
}

function stepOnce() {
  if (state.replay) return null;
  const run = state.run;
  if (!run || run.status === 'done') return null;
  const step = advance(run);
  if (!step) return null;
  handleLiveStep(step);
  state.inspectSeq = step.seq;
  renderInspector();
  renderStage();
  renderTransport();
  renderEffects();
  updateListenerCallBadges();
  if (run.status === 'done') {
    stopAuto();
    completeRun(run);
  }
  return step;
}

function completeRun(run) {
  const trace = {
    id: `tr_${Date.now().toString(36)}_${Math.random().toString(36).slice(2, 8)}`,
    name: `${run.eventType} · ${run.composed ? 'composed' : '非组合'} · ${run.targetLabel}`,
    createdAt: new Date().toISOString(),
    spec: { type: run.eventType, composed: run.composed, targetId: run.targetId, targetLabel: run.targetLabel },
    modelSnapshot: modelToJSON(state.model),
    run: JSON.parse(JSON.stringify(run)),
  };
  state.traces.unshift(trace);
  renderTraceLibrary();
  renderTransport();
  uploadTrace(trace);
  toast(`分发完成并已录制 ${run.steps.length} 步（执行 ${run.executedCount} / 跳过 ${run.skippedCount}），可回放`);
}

function resetRun() {
  stopAuto();
  state.run = null;
  state.inspectSeq = null;
  state.mutations = [];
  $('#freeze-note').innerHTML = '';
  renderInspector();
  renderStage();
  renderTransport();
  renderBuilder();
}

function toggleAuto() {
  if (state.autoTimer) { stopAuto(); renderTransport(); return; }
  const run = state.run;
  if (!run || run.status === 'done') return;
  state.autoTimer = setInterval(() => {
    const s = stepOnce();
    if (!s || state.run?.status === 'done') stopAuto();
    renderTransport();
  }, 650);
  renderTransport();
}

/* ----------------------------- 回放（纯读取） ----------------------------- */

function startReplay(trace) {
  if (!trace?.run?.steps) { toast('该记录没有可回放的步骤', 'error'); return; }
  stopAuto();
  stopReplayAuto();
  state.replay = { trace, cursor: -1, timer: null, source: 'recorded' };
  state.expandedBoundaries.clear();
  renderInspector();
  renderStage();
  renderTransport();
  renderReplayEffects();
  toast(`进入回放：${trace.name} —— 只重放记录，不执行监听器`);
}

function replayMove(delta) {
  const r = state.replay;
  if (!r) return;
  const n = r.trace.run.steps.length;
  r.cursor = Math.max(-1, Math.min(n - 1, r.cursor + delta));
  renderInspector();
  renderStage();
  renderTransport();
  renderReplayEffects();
  if (r.cursor >= n - 1) stopReplayAuto();
}

function toggleReplayAuto() {
  const r = state.replay;
  if (!r) return;
  if (r.timer) { stopReplayAuto(); renderTransport(); return; }
  r.timer = setInterval(() => {
    replayMove(1);
    if (!state.replay?.timer) return; // 已到末尾被停止
  }, 700);
  renderTransport();
}

function exitReplay() {
  stopReplayAuto();
  state.replay = null;
  renderInspector();
  renderStage();
  renderTransport();
  renderReplayEffects();
}

/* ----------------------------- 场景与变异演示 ----------------------------- */

function freshModel() {
  state.model = createModel();
  ensureDocument(state.model);
  return state.model;
}

function loadScenario(id) {
  const sc = SCENARIOS.find((x) => x.id === id);
  if (!sc) return;
  stopAuto();
  if (state.replay) exitReplay();
  state.run = null;
  state.inspectSeq = null;
  state.mutations = [];
  const m = freshModel();
  const spec = sc.build(m) || {};
  state.lastScenarioSpec = spec;
  state.selectedId = spec.selectId ?? 'doc';
  $('#event-type').value = spec.type || 'demo-event';
  $('#event-composed').checked = !!spec.composed;
  renderBuilder();
  if (spec.targetId && $('#target-select').options.length) $('#target-select').value = spec.targetId;
  $('#freeze-note').innerHTML = `🎬 <b>${esc(sc.label)}</b>：${esc(sc.hint || '')}`;
  renderStage();
  renderInspector();
  renderTransport();
  renderEffects();
  renderReplayEffects();
  toast(`已载入场景：${sc.label}（点击「开始分发」）`);
}

function mutationFreezeDemo() {
  loadScenario('closed-composed');
  // loadScenario 会把 run 清空；立即开始并执行第一步，制造“暂停中”状态。
  startRun();
  stepOnce();
  const spec = state.lastScenarioSpec || {};
  const run = state.run;
  if (!run || !spec.targetId) return;
  const frozenSummary = `路径 ${run.path.length} 节点 / ${run.entries.length} 监听器条目`;
  // 暂停期间的三类变异：删除目标、移动宿主、新增监听器。
  removeNode(state.model, spec.targetId);
  if (spec.hostId && state.model.nodes.has(spec.hostId)) {
    try { moveNode(state.model, spec.hostId, 'doc'); } catch { /* 忽略移动约束异常 */ }
  }
  if (spec.hostId) {
    addListener(state.model, spec.hostId, {
      name: '暂停中新注册（下次事件才参与）',
      actions: [logAction('迟到监听器：本次 run 的快照里没有我')],
    });
  }
  state.mutations = [
    `已删除分发目标「${run.targetLabel}」（模型树中消失）`,
    '已把宿主节点移动到 document 下（树结构改变）',
    '已在宿主上注册 1 个新监听器（不在本次快照中）',
    `本次冻结计划保持不变：${frozenSummary}，后续步骤仍按开始时的路径与清单执行`,
  ];
  $('#freeze-note').innerHTML =
    '🧪 <b>暂停中变异演示</b><ul>' + state.mutations.map((x) => `<li>${esc(x)}</li>`).join('') + '</ul>'
    + '<div>请继续点击「⏭ 下一步」：路径芯片与步骤仍引用冻结快照；被删除节点会标注“已删除”。</div>';
  renderBuilder();
  renderStage();
  renderInspector();
  renderTransport();
  toast('变异完成：本次路径已冻结，请继续单步');
}

function clearCanvas() {
  stopAuto();
  if (state.replay) exitReplay();
  state.run = null;
  state.inspectSeq = null;
  state.mutations = [];
  state.model = createModel();
  ensureDocument(state.model);
  state.selectedId = 'doc';
  $('#event-type').value = 'demo-event';
  $('#event-composed').checked = false;
  $('#freeze-note').innerHTML = '';
  renderAll();
  toast('画布已清空（已录制轨迹与 Go 会话不受影响）');
}

/* ----------------------------- 构建器操作 ----------------------------- */

function addElementFromForm(parentId) {
  const parent = parentId || state.selectedId || 'doc';
  const tag = $('#new-tag').value;
  const label = $('#new-label').value.trim();
  const node = addElement(state.model, { parentId: parent, tag, label: label || undefined });
  $('#new-label').value = '';
  state.selectedId = node.id;
  renderBuilder();
  renderStage();
  toast(`已在「${(state.model.nodes.get(parent)?.label) || parent}」下添加 ${tag}`);
}

function addShadowFromForm(hostId) {
  const id = hostId || state.selectedId;
  const host = state.model.nodes.get(id);
  if (!host || host.kind !== 'element') { toast('请先选中一个普通元素作为宿主', 'error'); return; }
  if (host.shadowRootId) { toast('该宿主已经有 Shadow Root', 'error'); return; }
  const mode = $('#shadow-mode').value === 'closed' ? 'closed' : 'open';
  const root = attachShadow(state.model, id, mode);
  state.selectedId = root.id;
  renderBuilder();
  renderStage();
  toast(`已挂载${mode === 'closed' ? '封闭' : '开放'} Shadow Root`);
}

function addListenerFromForm(form) {
  const nodeId = state.selectedId;
  const name = $('#ln-name').value.trim();
  if (!name) { toast('请填写监听器名称', 'error'); return; }
  const capture = $('#ln-phase').value === 'capture';
  const behavior = $('#ln-action').value;
  const text = $('#ln-text').value.trim();
  let actions;
  if (behavior === 'stopPropagation') {
    actions = [logAction(text || `「${name}」调用 event.stopPropagation()`), { type: 'stop', mode: 'propagation' }];
  } else if (behavior === 'stopImmediate') {
    actions = [logAction(text || `「${name}」调用 event.stopImmediatePropagation()`), { type: 'stop', mode: 'immediate' }];
  } else if (behavior === 'counter') {
    actions = [{ type: 'counter', key: `counter:${name}` }, ...(text ? [logAction(text)] : [])];
  } else if (behavior === 'throw') {
    actions = [{ type: 'throw', message: text || `「${name}」故意抛出的演示异常` }];
  } else {
    actions = [logAction(text || `${name} 被调用`)];
  }
  addListener(state.model, nodeId, { name, capture, actions });
  $('#ln-name').value = '';
  $('#ln-text').value = '';
  renderBuilder();
  renderStage();
  toast(`监听器「${name}」已注册；若分发正在暂停，它将从下一次事件参与`);
}

/* ----------------------------- Go 会话服务 ----------------------------- */

async function api(path, options = {}) {
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), 5000);
  try {
    const res = await fetch(path, {
      ...options,
      signal: ctrl.signal,
      headers: { 'Content-Type': 'application/json', ...(options.headers || {}) },
    });
    const text = await res.text();
    let data;
    try { data = text ? JSON.parse(text) : null; } catch { data = text; }
    if (!res.ok) throw new Error(typeof data === 'object' && data?.error ? data.error : `HTTP ${res.status}`);
    return data;
  } finally {
    clearTimeout(timer);
  }
}

async function initServer() {
  const pill = $('#server-pill');
  $('#server-text').textContent = '会话服务检测中…';
  pill.className = 'server-pill checking';
  let health;
  try {
    health = await api('/api/health');
    if (!health?.ok) throw new Error('health 异常');
  } catch {
    state.server.ok = false;
    state.server.sync = '服务未连接';
    pill.className = 'server-pill off';
    $('#server-text').textContent = 'Go 服务未连接（纯前端模式可用）';
    renderSessionPanel();
    return;
  }
  state.server.ok = true;
  pill.className = 'server-pill ok';
  $('#server-text').textContent = `Go 会话服务已连接 · ${location.host || '127.0.0.1:8090'}`;

  let sessionId = null;
  try { sessionId = localStorage.getItem('dom-debugger.sessionId'); } catch { /* 隐私模式 */ }
  let session = null;
  if (sessionId) {
    try { session = await api(`/api/sessions/${encodeURIComponent(sessionId)}`); } catch { session = null; }
  }
  if (!session) {
    session = await api('/api/sessions', {
      method: 'POST',
      body: JSON.stringify({ name: `浏览器教学会话 ${fmtTime(new Date())}` }),
    });
    try { localStorage.setItem('dom-debugger.sessionId', session.id); } catch { /* ignore */ }
  }
  state.server.sessionId = session.id;
  state.server.session = session;
  state.server.sync = '就绪';
  await refreshSessionList();
  renderSessionPanel();
}

async function refreshSessionList() {
  try { state.server.sessions = await api('/api/sessions'); } catch { state.server.sessions = []; }
}

async function createNewSession() {
  try {
    const session = await api('/api/sessions', {
      method: 'POST',
      body: JSON.stringify({ name: `教学会话 ${fmtTime(new Date())}` }),
    });
    state.server.sessionId = session.id;
    state.server.session = session;
    state.server.sync = '就绪';
    try { localStorage.setItem('dom-debugger.sessionId', session.id); } catch { /* ignore */ }
    await refreshSessionList();
    renderSessionPanel();
    toast(`已新建 Go 会话 ${session.id}`);
  } catch (e) {
    toast(`创建会话失败：${e.message}（请确认 go run . 已启动）`, 'error');
  }
}

async function openServerSession(id) {
  try {
    const session = await api(`/api/sessions/${encodeURIComponent(id)}`);
    state.server.sessionId = id;
    state.server.session = session;
    try { localStorage.setItem('dom-debugger.sessionId', id); } catch { /* ignore */ }
    await refreshSessionList();
    renderSessionPanel();
    toast(`已打开会话「${session.name}」，其中轨迹可点回放`);
  } catch (e) {
    toast(`打开会话失败：${e.message}`, 'error');
  }
}

async function saveWorkspace() {
  if (!state.server.ok || !state.server.sessionId) { toast('Go 服务未连接', 'error'); return; }
  try {
    await api(`/api/sessions/${encodeURIComponent(state.server.sessionId)}/workspace`, {
      method: 'PUT',
      body: JSON.stringify(modelToJSON(state.model)),
    });
    state.server.sync = `结构已保存 ${fmtTime(new Date())}`;
    renderSessionPanel();
    toast('当前节点树与监听器配置已保存到 Go 会话');
  } catch (e) {
    toast(`保存失败：${e.message}`, 'error');
  }
}

async function uploadTrace(trace) {
  if (!state.server.ok || !state.server.sessionId) return;
  state.server.sync = '轨迹同步中…';
  renderSessionInfoOnly();
  try {
    await api(`/api/sessions/${encodeURIComponent(state.server.sessionId)}/traces`, {
      method: 'POST',
      body: JSON.stringify(trace),
    });
    state.server.sync = `轨迹已上传 ${fmtTime(new Date())}`;
    const session = await api(`/api/sessions/${encodeURIComponent(state.server.sessionId)}`);
    state.server.session = session;
    await refreshSessionList();
    renderSessionPanel();
  } catch (e) {
    state.server.sync = `上传失败：${e.message}（轨迹仍在本页可回放）`;
    renderSessionPanel();
  }
}

function renderSessionInfoOnly() {
  const info = $('#session-info');
  if (state.server.ok && state.server.session) {
    info.innerHTML = `
      <span><span class="session-sync-ok">● 已连接 Go 本地会话服务</span> 当前会话 <code>${esc(state.server.sessionId)}</code> · ${esc(state.server.session.name)}</span>
      <span>服务端轨迹 ${state.server.session.traces?.length ?? 0} 条 ｜ 同步状态：${esc(state.server.sync)}</span>`;
  }
}

/* ----------------------------- 事件绑定 ----------------------------- */

function bindEvents() {
  $('#btn-add-element').addEventListener('click', () => addElementFromForm());
  $('#btn-add-shadow').addEventListener('click', () => addShadowFromForm());
  $('#btn-clear').addEventListener('click', clearCanvas);
  $('#btn-load-demo').addEventListener('click', () => loadScenario('demo-full'));
  $('#btn-mutation-demo').addEventListener('click', mutationFreezeDemo);

  $$('.scenario-row [data-scenario]').forEach((btn) => {
    btn.addEventListener('click', () => loadScenario(btn.dataset.scenario));
  });

  $('#btn-start').addEventListener('click', startRun);
  $('#btn-step').addEventListener('click', stepOnce);
  $('#btn-auto').addEventListener('click', toggleAuto);
  $('#btn-reset').addEventListener('click', resetRun);
  $('#btn-replay').addEventListener('click', () => {
    if (state.traces[0]) startReplay(state.traces[0]);
  });

  $('#view-observer').addEventListener('click', () => { state.viewMode = 'observer'; renderInspector(); });
  $('#view-full').addEventListener('click', () => { state.viewMode = 'full'; renderInspector(); });

  $('#btn-clear-effects').addEventListener('click', () => {
    state.liveEffects = [];
    renderEffects();
  });

  $('#replay-prev').addEventListener('click', () => replayMove(-1));
  $('#replay-next').addEventListener('click', () => replayMove(1));
  $('#replay-auto').addEventListener('click', toggleReplayAuto);
  $('#replay-exit').addEventListener('click', exitReplay);

  $('#btn-new-session').addEventListener('click', createNewSession);
  $('#btn-refresh-sessions').addEventListener('click', async () => {
    await refreshSessionList();
    if (state.server.sessionId) {
      try { state.server.session = await api(`/api/sessions/${encodeURIComponent(state.server.sessionId)}`); } catch { /* ignore */ }
    }
    renderSessionPanel();
    toast('会话列表已刷新');
  });
  $('#btn-save-workspace').addEventListener('click', saveWorkspace);
  $('#server-pill').addEventListener('click', initServer);

  // 节点树大纲：事件委托
  $('#tree-outline').addEventListener('click', (e) => {
    const actEl = e.target.closest('[data-act]');
    if (!actEl) return;
    const id = actEl.dataset.id;
    const act = actEl.dataset.act;
    if (act === 'select') { state.selectedId = id; renderBuilder(); renderStage(); }
    else if (act === 'add-child') { state.selectedId = id; renderNodeEditor(); renderTreeOutline(); renderStage(); addElementFromForm(id); }
    else if (act === 'add-shadow') { state.selectedId = id; renderNodeEditor(); addShadowFromForm(id); }
    else if (act === 'delete') { removeNode(state.model, id); if (state.selectedId === id) state.selectedId = 'doc'; renderBuilder(); renderStage(); toast('节点及其子树已删除（本次进行中的分发仍使用冻结快照）'); }
    else if (act === 'up') { reorderSibling(state.model, id, -1); renderTreeOutline(); }
    else if (act === 'down') { reorderSibling(state.model, id, 1); renderTreeOutline(); }
  });

  // 画布：点选元素
  $('#stage').addEventListener('click', (e) => {
    const el = e.target.closest('[data-act="select-stage"]');
    if (!el) return;
    state.selectedId = el.dataset.id;
    renderBuilder();
    renderStage();
  });

  // 节点编辑器：监听器表单与行操作（容器会整体重渲染，用委托）
  const editor = $('#node-editor');
  editor.addEventListener('submit', (e) => {
    if (e.target.id === 'listener-form') { e.preventDefault(); addListenerFromForm(e.target); }
  });
  editor.addEventListener('click', (e) => {
    const actEl = e.target.closest('[data-listen-act], [data-editor-act]');
    if (!actEl) return;
    if (actEl.dataset.listenAct === 'delete') {
      removeListener(state.model, state.selectedId, actEl.dataset.lid);
      renderNodeEditor(); renderTreeOutline();
    } else if (actEl.dataset.listenAct === 'toggle') {
      setListenerEnabled(state.model, state.selectedId, actEl.dataset.lid, actEl.checked);
      renderNodeEditor(); renderTreeOutline();
    } else if (actEl.dataset.editorAct === 'add-child') {
      addElementFromForm(state.selectedId);
    } else if (actEl.dataset.editorAct === 'add-shadow') {
      addShadowFromForm(state.selectedId);
    } else if (actEl.dataset.editorAct === 'select-shadow') {
      const host = state.model.nodes.get(state.selectedId);
      if (host?.shadowRootId) { state.selectedId = host.shadowRootId; renderBuilder(); renderStage(); }
    } else if (actEl.dataset.editorAct === 'delete') {
      removeNode(state.model, state.selectedId);
      state.selectedId = 'doc';
      renderBuilder(); renderStage();
      toast('节点已删除');
    }
  });

  // 步骤时间线：回看历史 / 回放游标
  $('#step-list').addEventListener('click', (e) => {
    const row = e.target.closest('[data-seq]');
    if (!row) return;
    const seq = Number(row.dataset.seq);
    if (state.replay) {
      state.replay.cursor = seq;
      renderInspector(); renderStage(); renderTransport(); renderReplayEffects();
    } else {
      state.inspectSeq = state.inspectSeq === seq ? null : seq;
      renderInspector(); renderStage();
    }
  });

  // 观察者路径中的 open 边界展开
  $('#path-view').addEventListener('click', (e) => {
    const btn = e.target.closest('[data-expand-key]');
    if (!btn) return;
    const key = btn.dataset.expandKey;
    if (state.expandedBoundaries.has(key)) state.expandedBoundaries.delete(key);
    else state.expandedBoundaries.add(key);
    renderInspector();
  });

  // 轨迹库回放 / 服务端会话打开
  $('#trace-library').addEventListener('click', (e) => {
    const local = e.target.closest('[data-replay-local]');
    if (local) {
      const t = state.traces.find((x) => x.id === local.dataset.replayLocal);
      if (t) startReplay(t);
      return;
    }
    const remote = e.target.closest('[data-replay-server]');
    if (remote) {
      const tr = state.server.session?.traces?.find((x) => x.id === remote.dataset.replayServer);
      if (tr?.payload) startReplay(tr.payload);
    }
  });
  $('#server-sessions').addEventListener('click', (e) => {
    const btn = e.target.closest('[data-open-session]');
    if (btn) openServerSession(btn.dataset.openSession);
  });

  // 键盘快捷键：→ 单步；回放时 ←/→ 移动游标。输入控件中不触发。
  document.addEventListener('keydown', (e) => {
    const tag = (e.target.tagName || '').toLowerCase();
    if (['input', 'select', 'textarea'].includes(tag) || e.target.isContentEditable) return;
    if (e.key === 'ArrowRight') {
      e.preventDefault();
      if (state.replay) replayMove(1);
      else stepOnce();
    } else if (e.key === 'ArrowLeft' && state.replay) {
      e.preventDefault();
      replayMove(-1);
    }
  });
}

/* ----------------------------- 自动化/验证钩子 ----------------------------- */

function installDebugHook() {
  window.__DOM_DEBUGGER__ = {
    engine: E,
    state,
    scenarios: SCENARIOS.map((s) => ({ id: s.id, label: s.label, hint: s.hint })),
    loadScenario,
    startRun,
    stepOnce,
    runToEnd: () => { let s = stepOnce(); while (s) s = stepOnce(); return state.run ? JSON.parse(JSON.stringify(state.run.steps)) : null; },
    resetRun,
    startReplay,
    replayMove,
    exitReplay,
    addElement: (spec) => addElement(state.model, spec),
    attachShadow: (hostId, mode) => attachShadow(state.model, hostId, mode),
    addListener: (nodeId, spec) => addListener(state.model, nodeId, spec),
    removeNode: (id) => removeNode(state.model, id),
    moveNode: (id, parentId) => moveNode(state.model, id, parentId),
    getRun: () => state.run,
    getTrace: (id) => state.traces.find((t) => t.id === id) || null,
    getLocalTraces: () => state.traces,
    snapshot: () => ({
      liveExecCount: state.liveExecCount,
      listenerCalls: Object.fromEntries(state.listenerCalls),
      run: state.run ? JSON.parse(JSON.stringify(state.run)) : null,
      replayCursor: state.replay?.cursor ?? null,
      replayActive: !!state.replay,
      traces: state.traces.length,
      server: { ok: state.server.ok, sessionId: state.server.sessionId, sync: state.server.sync },
    }),
  };
}

function bootstrap() {
  buildStarter();
  bindEvents();
  renderAll();
  installDebugHook();
  initServer();
  const scenario = new URLSearchParams(location.search).get('scenario');
  if (scenario && SCENARIOS.some((s) => s.id === scenario)) {
    setTimeout(() => loadScenario(scenario), 150);
  }
  // 便于无头浏览器/检查脚本确认模块已加载。
  document.documentElement.dataset.appReady = '1';
  console.info('[DOM 事件调试器] 应用已就绪；自动化钩子：window.__DOM_DEBUGGER__');
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', bootstrap, { once: true });
} else {
  bootstrap();
}
