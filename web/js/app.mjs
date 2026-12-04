// app.mjs — 移动应用壳的浏览器装配层。
// 规划/合并/坐标核心全部来自 viewport-core.mjs（Node 检查与面板模拟共用同一份）；
// 本文件只负责：真实 DOM 测量（visualViewport + 光标矩形 + 滚动链）、
// 事件接入与面板渲染。不使用任何布局框架。

import {
  CORE_VERSION,
  createOrchestrator,
  createScriptedEnv,
  fmtRect,
} from './viewport-core.mjs';
import { SCENARIO_LIST, SCENARIOS, RESET_SCRIPT, MERGE_PAIR } from './sim-scenarios.mjs';

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

const ANCHOR_STORAGE_KEY = 'vp-reading-anchor';

function isEditable(el) {
  if (!el || el.nodeType !== 1) return false;
  if (el.isContentEditable) return true;
  return ['INPUT', 'TEXTAREA', 'SELECT'].includes(el.tagName);
}

function rectOfDOM(r) {
  return { top: r.top, bottom: r.bottom, left: r.left, right: r.right };
}

function fmtTime(iso) {
  const d = new Date(iso);
  const pad = (n, l = 2) => String(n).padStart(l, '0');
  return `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}.${pad(d.getMilliseconds(), 3)}`;
}

/* ------------------------------------------------------------------ */
/* 长内容填充（真实 DOM 段落，保证外层长内容区可滚动）                  */
/* ------------------------------------------------------------------ */
const FILLER_SENTENCES = [
  '视口模型把“文档有多大”和“用户能看到多少”拆成两个坐标系，避免用一个 innerHeight 同时回答两个问题。',
  '软键盘动画期间可视视口连续变化，逐帧补偿会叠加误差；正确做法是每一帧都从最新测量重新计算绝对滚动位置。',
  '内层容器达到滚动边界后，剩余位移才交给外层，这与浏览器原生滚动链的方向一致，但由我们显式计算且可核对。',
  '阅读锚点是用户明确选择的位置；布局变化后只要它仍在安全矩形内，就应当保持不动。',
  '安全区 inset 在刘海屏与横屏左右边缘尤其重要，必须与固定工具栏、操作条的实际矩形取交集。',
  '模拟观测用于在桌面浏览器里复现手机场景，真实观测来自 visualViewport；两者记录分开标记，不能互相冒充。',
  '所有滚动写入都使用绝对 scrollTop，编排器在一个帧内合并连续事件，因此旧补偿没有机会被重复累加。',
  '坐标统一换算到布局视口 CSS 逻辑像素后，Range 光标矩形、visualViewport 矩形与固定条矩形才能直接比较。',
];

function buildFillerContent() {
  const host = $('#fillerReading');
  if (!host) return;
  for (let i = 0; i < 20; i += 1) {
    const p = document.createElement('p');
    p.textContent = `补充阅读 ${i + 1}｜${FILLER_SENTENCES[i % FILLER_SENTENCES.length]} 这段文字用于撑长外层内容区，使外层容器拥有真实的滚动余量，并承载用户选定的阅读锚点。`;
    host.appendChild(p);
  }
}

/* ------------------------------------------------------------------ */
/* 阅读锚点                                                            */
/* ------------------------------------------------------------------ */
let anchorId = null;
try {
  anchorId = localStorage.getItem(ANCHOR_STORAGE_KEY);
} catch {
  anchorId = null;
}

function anchorBlock() {
  return anchorId ? document.querySelector(`.read-block[data-anchor="${CSS.escape(anchorId)}"]`) : null;
}

function setAnchor(id) {
  anchorId = id;
  try {
    if (id) localStorage.setItem(ANCHOR_STORAGE_KEY, id);
    else localStorage.removeItem(ANCHOR_STORAGE_KEY);
  } catch {
    /* 隐私模式下 localStorage 可能不可用，内存态仍然有效 */
  }
  $$('.read-block').forEach((block) => {
    block.classList.toggle('anchor-selected', block.dataset.anchor === id);
  });
  const chip = $('#anchorChip');
  const chipId = $('#anchorChipId');
  if (chip && chipId) {
    chip.hidden = !id;
    chipId.textContent = id || '';
  }
  showToast(id ? `已选定阅读锚点：${id}（布局变化时尽量保持）` : '已清除阅读锚点');
  realOrch.request('anchor-select');
}

/* ------------------------------------------------------------------ */
/* 真实环境：visualViewport + 光标矩形 + 滚动链                         */
/* ------------------------------------------------------------------ */
const elsById = new Map();
const selfScrollAt = new Map();

function readSafeInsets() {
  let probe = document.getElementById('safeProbe');
  if (!probe) {
    probe = document.createElement('div');
    probe.id = 'safeProbe';
    probe.setAttribute('aria-hidden', 'true');
    probe.style.cssText =
      'position:fixed;top:0;left:0;visibility:hidden;pointer-events:none;' +
      'padding-top:env(safe-area-inset-top,0px);padding-right:env(safe-area-inset-right,0px);' +
      'padding-bottom:env(safe-area-inset-bottom,0px);padding-left:env(safe-area-inset-left,0px);';
    document.body.appendChild(probe);
  }
  const cs = getComputedStyle(probe);
  const px = (v) => Number.parseFloat(v) || 0;
  return { top: px(cs.paddingTop), right: px(cs.paddingRight), bottom: px(cs.paddingBottom), left: px(cs.paddingLeft) };
}

/* 镜像法测量 input/textarea 中光标所在行的矩形；失败时回退为控件自身矩形。 */
let mirrorEl = null;
function mirrorCaretRect(el) {
  try {
    if (!mirrorEl) {
      mirrorEl = document.createElement('div');
      mirrorEl.className = 'caret-mirror';
      mirrorEl.setAttribute('aria-hidden', 'true');
      document.body.appendChild(mirrorEl);
    }
    const m = mirrorEl;
    const cs = getComputedStyle(el);
    const er = el.getBoundingClientRect();

    m.style.left = `${er.left}px`;
    m.style.top = `${er.top}px`;
    m.style.width = `${er.width}px`;
    m.style.height = `${er.height}px`;
    for (const prop of [
      'boxSizing', 'paddingTop', 'paddingRight', 'paddingBottom', 'paddingLeft',
      'borderTopWidth', 'borderRightWidth', 'borderBottomWidth', 'borderLeftWidth',
      'fontFamily', 'fontSize', 'fontWeight', 'fontStyle', 'letterSpacing', 'lineHeight',
      'textTransform', 'wordSpacing', 'tabSize', 'textIndent', 'direction',
    ]) {
      m.style[prop] = cs[prop];
    }
    m.style.whiteSpace = el.tagName === 'TEXTAREA' ? 'pre-wrap' : 'pre';
    m.style.wordWrap = 'break-word';
    m.style.overflow = 'hidden';
    m.style.visibility = 'hidden';

    const value = el.value ?? '';
    const pos = typeof el.selectionStart === 'number' ? el.selectionStart : value.length;
    m.textContent = '';
    m.appendChild(document.createTextNode(value.slice(0, pos)));
    const marker = document.createElement('span');
    marker.textContent = '​'; // 零宽空格，提供与光标同行的行盒
    marker.style.display = 'inline-block';
    marker.style.width = '2px';
    m.appendChild(marker);

    m.scrollTop = el.scrollTop || 0;
    m.scrollLeft = el.scrollLeft || 0;

    const r = marker.getBoundingClientRect();
    if (r.height > 0 || r.width > 0) {
      const lineH = Number.parseFloat(cs.lineHeight) || r.height || 18;
      return { top: r.top, bottom: r.bottom || r.top + lineH, left: r.left, right: r.right || r.left + 2 };
    }
  } catch (err) {
    console.warn('[vp] mirror caret measurement failed:', err);
  }
  return null;
}

function caretRectFor(el) {
  if (el.isContentEditable) {
    const sel = document.getSelection();
    if (sel && sel.rangeCount > 0) {
      const r = sel.getRangeAt(0).getBoundingClientRect();
      if (r && (r.height > 0 || r.width > 0)) return rectOfDOM(r);
    }
    return rectOfDOM(el.getBoundingClientRect());
  }
  if (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA') {
    return mirrorCaretRect(el) || rectOfDOM(el.getBoundingClientRect());
  }
  return rectOfDOM(el.getBoundingClientRect());
}

/** 从目标元素向上收集所有真正可滚的祖先，最内层在前。 */
function buildChain(el) {
  const chain = [];
  elsById.clear();
  let node = el;
  while (node && node.nodeType === 1) {
    const overflowY = getComputedStyle(node).overflowY;
    const scrollable =
      (overflowY === 'auto' || overflowY === 'scroll') && node.scrollHeight > node.clientHeight + 1;
    if (scrollable) {
      const baseId =
        node.id ||
        (typeof node.className === 'string' && node.className.trim().split(/\s+/)[0]) ||
        node.tagName.toLowerCase();
      let id = baseId;
      let n = 1;
      while (elsById.has(id)) {
        n += 1;
        id = `${baseId}-${n}`;
      }
      elsById.set(id, node);
      chain.push({
        id,
        scrollTop: node.scrollTop,
        minScrollTop: 0,
        maxScrollTop: node.scrollHeight - node.clientHeight,
      });
    }
    node = node.parentElement;
  }
  const doc = document.scrollingElement || document.documentElement;
  if (doc && doc.scrollHeight > doc.clientHeight + 1) {
    elsById.set('document', doc);
    chain.push({ id: 'document', scrollTop: window.scrollY || doc.scrollTop, minScrollTop: 0, maxScrollTop: doc.scrollHeight - doc.clientHeight });
  }
  return chain;
}

function markSelfScroll(id) {
  selfScrollAt.set(id, performance.now());
}

function isSelfScrollEvent(target) {
  for (const [id, el] of elsById) {
    if (el === target) {
      const at = selfScrollAt.get(id) || 0;
      if (performance.now() - at < 300) return true;
    }
  }
  return false;
}

const topBar = $('#topBar');
const actionBar = $('#actionBar');

const realEnv = {
  measure() {
    const vv = window.visualViewport || null;
    const layoutW = document.documentElement.clientWidth;
    const layoutH = document.documentElement.clientHeight;
    const visual = vv
      ? { offsetLeft: vv.offsetLeft, offsetTop: vv.offsetTop, width: vv.width, height: vv.height, scale: vv.scale }
      : { offsetLeft: 0, offsetTop: 0, width: window.innerWidth, height: window.innerHeight, scale: 1 };

    const model = {
      layout: { width: layoutW, height: layoutH },
      visual,
      safe: readSafeInsets(),
      toolbarH: topBar.getBoundingClientRect().height,
      actionBarH: actionBar.getBoundingClientRect().height,
      keyboardH: vv ? Math.max(0, layoutH - (vv.offsetTop + vv.height)) : 0,
    };

    const bars = {
      top: rectOfDOM(topBar.getBoundingClientRect()),
      bottom: rectOfDOM(actionBar.getBoundingClientRect()),
    };

    const active = document.activeElement;
    let target = null;
    if (active && isEditable(active)) {
      target = {
        kind: 'caret',
        id: active.id || active.name || active.tagName.toLowerCase(),
        rect: caretRectFor(active),
      };
    } else if (anchorBlock()) {
      target = { kind: 'anchor', id: anchorId, rect: rectOfDOM(anchorBlock().getBoundingClientRect()) };
    }

    const chainRoot = target?.kind === 'caret' ? active : anchorBlock();
    const chain = chainRoot ? buildChain(chainRoot) : [];

    return {
      source: vv ? 'real:visualViewport' : 'real:window-fallback',
      model,
      bars,
      target,
      caretRect: target?.kind === 'caret' ? target.rect : null,
      chain,
    };
  },
  writeScroll(id, to) {
    markSelfScroll(id);
    if (id === 'document') {
      window.scrollTo(0, to);
      return;
    }
    const el = elsById.get(id);
    if (el) el.scrollTop = to;
  },
};

/* ------------------------------------------------------------------ */
/* 面板渲染                                                            */
/* ------------------------------------------------------------------ */
const app = $('#app');
const vpPanel = $('#vpPanel');
const backdrop = $('#panelBackdrop');
const simLog = $('#simLog');
const realLog = $('#realLog');
const scenarioGrid = $('#scenarioGrid');
const scenarioNote = $('#scenarioNote');
const copyStatus = $('#copyStatus');

const diagram = $('#vpDiagram');
const dg = {
  layout: $('#dgLayout'), visual: $('#dgVisual'), toolbar: $('#dgToolbar'),
  bar: $('#dgBar'), safe: $('#dgSafe'), caretBefore: $('#dgCaretBefore'), caretAfter: $('#dgCaretAfter'),
  caption: $('#dgCaption'),
};

function setRectAttrs(el, r) {
  if (!r) {
    el.setAttribute('opacity', '0');
    return;
  }
  el.setAttribute('opacity', '1');
  el.setAttribute('x', r.left ?? 0);
  el.setAttribute('y', r.top ?? 0);
  el.setAttribute('width', Math.max(0, (r.right ?? (r.left ?? 0) + (r.width ?? 0)) - (r.left ?? 0)));
  el.setAttribute('height', Math.max(0, (r.bottom ?? (r.top ?? 0) + (r.height ?? 0)) - (r.top ?? 0)));
}

function updateDiagram(trace) {
  const m = trace.model;
  if (!m) return;
  diagram.setAttribute('viewBox', `0 0 ${m.layout.width} ${m.layout.height}`);
  dg.layout.setAttribute('width', m.layout.width);
  dg.layout.setAttribute('height', m.layout.height);
  dg.visual.setAttribute('x', m.visual.offsetLeft ?? 0);
  dg.visual.setAttribute('y', m.visual.offsetTop ?? 0);
  dg.visual.setAttribute('width', m.visual.width);
  dg.visual.setAttribute('height', m.visual.height);
  setRectAttrs(dg.toolbar, trace.bars?.top);
  setRectAttrs(dg.bar, trace.bars?.bottom);
  setRectAttrs(dg.safe, trace.safeRect);
  if (trace.caretBefore) {
    setRectAttrs(dg.caretBefore, { ...trace.caretBefore, bottom: trace.caretBefore.bottom + 2 });
  } else {
    dg.caretBefore.setAttribute('opacity', '0');
  }
  if (trace.caretAfter) {
    setRectAttrs(dg.caretAfter, { ...trace.caretAfter, bottom: trace.caretAfter.bottom + 2 });
  } else {
    dg.caretAfter.setAttribute('opacity', '0');
  }
  const writes = (trace.writes || [])
    .map((w) => `${w.id} ${w.delta >= 0 ? '+' : ''}${w.delta}（${w.fromScrollTop}→${w.toScrollTop}）`)
    .join('；');
  dg.caption.textContent =
    `[${trace.source}] #${trace.seq} ${trace.reason}｜目标=${trace.targetId || trace.targetKind || '无'}｜` +
    `need=${trace.plan?.needed ?? 0}｜增量=${writes || '0（不滚动）'}｜caretAfter=${trace.caretAfter ? fmtRect(trace.caretAfter) : '—'}`;
}

function renderModelTable(trace) {
  const m = trace.model;
  if (!m) return;
  $('#mLayout').textContent = `${m.layout.width} × ${m.layout.height}`;
  $('#mVisual').textContent = `(${m.visual.offsetLeft}, ${m.visual.offsetTop}) ${m.visual.width} × ${m.visual.height}`;
  $('#mScale').textContent = String(m.visual.scale ?? 1);
  $('#mSafe').textContent = `${m.safe.top} / ${m.safe.right} / ${m.safe.bottom} / ${m.safe.left}`;
  $('#mChrome').textContent = `${m.toolbarH} / ${m.actionBarH}`;
  $('#mKb').textContent = String(m.keyboardH ?? 0);
  $('#mSafeRect').textContent = `${trace.safeRect.top.toFixed(1)} ~ ${trace.safeRect.bottom.toFixed(1)}`;
  $('#mTarget').textContent = `${trace.source.startsWith('sim') ? 'SIM' : 'REAL'} · ${trace.targetId || trace.targetKind || '无目标'}`;
}

function buildTraceEntry(kind, trace) {
  const li = document.createElement('li');
  li.className = `trace-entry ${trace.adjusted ? 'is-adjust' : trace.outcome === 'unmet-capacity' ? 'is-warn' : 'is-idle'}`;

  const head = document.createElement('div');
  head.className = 'trace-head';
  const badge = document.createElement('span');
  badge.className = `src-badge ${kind === 'sim' ? 'src-sim' : 'src-real'}`;
  badge.textContent = kind === 'sim' ? '模拟 SIM' : '真实 REAL';
  const meta = document.createElement('span');
  meta.className = 'trace-meta';
  const queued = trace.meta?.queued ? `｜合并事件[${trace.meta.queued.join(' → ')}]` : '';
  meta.textContent = `#${trace.seq} ${fmtTime(trace.iso)} ${trace.reason}${queued} → ${trace.targetId || trace.targetKind || '无目标'}`;
  head.append(badge, meta);
  li.appendChild(head);

  if (trace.caretBefore || trace.safeRect) {
    const coords = document.createElement('div');
    coords.className = 'trace-coords';
    coords.textContent = `光标前 ${fmtRect(trace.caretBefore)} ｜ 安全矩形 ${fmtRect(trace.safeRect)}`;
    li.appendChild(coords);
  }

  const deltas = document.createElement('div');
  deltas.className = 'trace-deltas';
  if (trace.plan) {
    const lines = [];
    lines.push(`需位移 need=${trace.plan.needed}（内层 innerΔ=${trace.plan.innerDelta}，外层 outerΔ=${trace.plan.outerDelta}，未满足 unmet=${trace.plan.unmet}）`);
    if (trace.writes.length) {
      lines.push('写入：' + trace.writes.map((w) => `<b>${w.id} ${w.delta >= 0 ? '+' : ''}${w.delta}</b> @scrollTop ${w.fromScrollTop}→${w.toScrollTop}`).join('；'));
    } else {
      lines.push('写入：无（当前已可见，调整量为 0）');
    }
    lines.push(`光标后 ${fmtRect(trace.caretAfter)}`);
    deltas.replaceChildren();
    for (const line of lines) {
      const row = document.createElement('div');
      row.innerHTML = line; // 内容全部来自数值与固定 id，无用户自由文本
      deltas.appendChild(row);
    }
  } else {
    deltas.textContent = '无焦点可编辑控件，未规划光标显露（阅读锚点/无目标）。';
  }
  li.appendChild(deltas);

  const status = document.createElement('div');
  if (!trace.plan) {
    status.className = 'trace-status idle';
    status.textContent = '· 无调整目标';
  } else if (trace.outcome === 'unmet-capacity') {
    status.className = 'trace-status warn';
    status.textContent = `⚠ 滚动余量不足，仍有 ${trace.plan.unmet}px 未显露`;
  } else if (trace.adjusted) {
    status.className = 'trace-status ok';
    status.textContent = `✓ 已按最新布局调整一次，光标落入安全矩形（caretAfter.bottom=${trace.caretAfter?.bottom?.toFixed(1)} ≤ safe.bottom=${trace.safeRect.bottom.toFixed(1)}）`;
  } else {
    status.className = 'trace-status idle';
    status.textContent = `· 已可见（caret.bottom=${trace.caretBefore?.bottom?.toFixed(1)} ≤ safe.bottom=${trace.safeRect.bottom.toFixed(1)}），不滚动`;
  }
  li.appendChild(status);

  const details = document.createElement('details');
  details.className = 'trace-json';
  const summary = document.createElement('summary');
  summary.textContent = '核对完整 JSON';
  const pre = document.createElement('pre');
  pre.textContent = JSON.stringify(trace, null, 2);
  details.append(summary, pre);
  li.appendChild(details);

  return li;
}

function renderEmpty(log, text) {
  log.replaceChildren();
  const li = document.createElement('li');
  li.className = 'log-empty';
  li.textContent = text;
  log.appendChild(li);
}

function postReceipt(trace) {
  if (location.protocol !== 'http:' && location.protocol !== 'https:') return;
  fetch('/api/receipts', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(trace),
  }).catch(() => {
    /* Go 服务未启动时仅保留面板内记录 */
  });
}

function handleTrace(kind, trace) {
  const log = kind === 'sim' ? simLog : realLog;
  const empty = log.querySelector('.log-empty');
  if (empty) empty.remove();
  log.prepend(buildTraceEntry(kind, trace));
  while (log.children.length > 40) log.lastElementChild.remove();
  updateDiagram(trace);
  renderModelTable(trace);
  postReceipt(trace);
}

/* ------------------------------------------------------------------ */
/* 两个编排器：真实环境 + 模拟环境（同一核心）                           */
/* ------------------------------------------------------------------ */
const realOrch = createOrchestrator({
  env: realEnv,
  scheduleFlush: (fn) => requestAnimationFrame(() => fn()),
  onTrace: (trace) => handleTrace('real', trace),
});

const simEnv = createScriptedEnv(SCENARIOS['keyboard-open']);
const simOrch = createOrchestrator({
  env: simEnv,
  scheduleFlush: (fn) => requestAnimationFrame(() => fn()),
  onTrace: (trace) => handleTrace('sim', trace),
});

/* ------------------------------------------------------------------ */
/* 面板交互                                                            */
/* ------------------------------------------------------------------ */
let toastTimer = 0;
function showToast(msg) {
  const toast = $('#toast');
  toast.textContent = msg;
  toast.classList.add('show');
  window.clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => toast.classList.remove('show'), 2400);
}

function setPanelOpen(open) {
  app.dataset.panel = open ? 'open' : 'closed';
  $('#btnPanel').setAttribute('aria-expanded', String(open));
  vpPanel.setAttribute('aria-hidden', String(!open));
}
$('#btnPanel').addEventListener('click', () => setPanelOpen(true));
$('#btnPanelClose').addEventListener('click', () => setPanelOpen(false));
backdrop.addEventListener('click', () => setPanelOpen(false));

function setToolbarCollapsed(collapsed) {
  app.dataset.toolbar = collapsed ? 'collapsed' : 'expanded';
  // 立即合并一次；过渡结束后再按最终布局核对一次（已可见则 0 增量）。
  realOrch.request(collapsed ? 'toolbar:collapse' : 'toolbar:expand');
  window.setTimeout(() => realOrch.request(collapsed ? 'toolbar:collapse-settled' : 'toolbar:expand-settled'), 320);
}
$('#btnCollapse').addEventListener('click', () => setToolbarCollapsed(true));
$('#toolbarRestore').addEventListener('click', () => setToolbarCollapsed(false));

/* 场景按钮 */
const slKb = $('#slKb'), slToolbar = $('#slToolbar'), slSafeT = $('#slSafeT'),
  slSafeB = $('#slSafeB'), slSafeSide = $('#slSafeSide');
const slKbVal = $('#slKbVal'), slToolbarVal = $('#slToolbarVal'),
  slSafeTVal = $('#slSafeTVal'), slSafeBVal = $('#slSafeBVal'), slSafeSideVal = $('#slSafeSideVal');

function markActiveScenario(name) {
  $$('.scenario-btn', scenarioGrid).forEach((b) => b.classList.toggle('active', b.dataset.scenario === name));
}

function syncSlidersToModel(m) {
  const kb = m.keyboardH ?? Math.max(0, m.layout.height - (m.visual.offsetTop + m.visual.height));
  slKb.value = String(Math.min(460, Math.max(0, kb)));
  slToolbar.value = String(m.toolbarH ?? 56);
  slSafeT.value = String(m.safe.top ?? 0);
  slSafeB.value = String(m.safe.bottom ?? 0);
  slSafeSide.value = String(Math.max(m.safe.left ?? 0, m.safe.right ?? 0));
  updateSliderLabels();
}

function updateSliderLabels() {
  slKbVal.textContent = slKb.value;
  slToolbarVal.textContent = slToolbar.value;
  slSafeTVal.textContent = slSafeT.value;
  slSafeBVal.textContent = slSafeB.value;
  slSafeSideVal.textContent = slSafeSide.value;
}

function runScenario(scenario, btn) {
  simEnv.load(scenario);
  syncSlidersToModel(scenario.model);
  markActiveScenario(scenario.name);
  scenarioNote.textContent = scenario.note || '';
  simOrch.request(scenario.reason);
}

for (const scenario of SCENARIO_LIST) {
  const btn = document.createElement('button');
  btn.type = 'button';
  btn.className = 'scenario-btn';
  btn.dataset.scenario = scenario.name;
  btn.textContent = scenario.label;
  btn.addEventListener('click', () => runScenario(scenario, btn));
  scenarioGrid.appendChild(btn);
}

/* 滑块：input 事件高频触发，rAF 内合并为一次模型更新 + 一次调整 */
let sliderFrame = 0;
function applySliders() {
  updateSliderLabels();
  const kb = Number(slKb.value);
  const toolbarH = Number(slToolbar.value);
  const safeTop = Number(slSafeT.value);
  const safeBottom = Number(slSafeB.value);
  const safeSide = Number(slSafeSide.value);
  const layoutH = simEnv.state.model.layout.height;
  simEnv.patchModel({
    keyboardH: kb,
    toolbarH,
    safe: { top: safeTop, bottom: safeBottom, left: safeSide, right: safeSide },
    visual: { height: Math.max(120, layoutH - kb), offsetTop: 0 },
  });
  simOrch.request('model-slider');
}
function scheduleSlider() {
  if (sliderFrame) return;
  sliderFrame = requestAnimationFrame(() => {
    sliderFrame = 0;
    applySliders();
  });
}
[slKb, slToolbar, slSafeT, slSafeB, slSafeSide].forEach((s) => s.addEventListener('input', scheduleSlider));

$('#btnSimReset').addEventListener('click', () => {
  simEnv.load(RESET_SCRIPT);
  syncSlidersToModel(RESET_SCRIPT.model);
  markActiveScenario(null);
  scenarioNote.textContent = RESET_SCRIPT.note;
  simOrch.request('replay:reset');
});

/* 连续事件合并演示：同一同步任务内先发 keyboard-resize（旧焦点 a），
   再切换到最新焦点 b 并发 toolbar-resize；rAF 只执行一次 flush。 */
$('#btnMergeDemo').addEventListener('click', () => {
  markActiveScenario(null);
  simEnv.load(MERGE_PAIR.first);
  simOrch.request(MERGE_PAIR.first.reason);
  simEnv.load(MERGE_PAIR.latest);
  syncSlidersToModel(MERGE_PAIR.latest.model);
  simOrch.request(MERGE_PAIR.latest.reason, {
    queued: ['keyboard-resize', 'toolbar-resize'],
    note: '两次事件在同一帧内合并，只按最新模型与焦点 b 计算一次',
  });
  showToast('已触发连续事件合并演示：仅产生 1 条 SIM 轨迹');
});

$('#btnClearSim').addEventListener('click', () => {
  simOrch.reset();
  renderEmpty(simLog, '模拟记录已清空');
});
$('#btnClearReal').addEventListener('click', () => {
  realOrch.reset();
  renderEmpty(realLog, '真实记录已清空；操作页面字段或视口即可产生');
});

$('#btnCopyJson').addEventListener('click', async () => {
  const payload = {
    exportedAt: new Date().toISOString(),
    coordinateSpace: 'layout-viewport CSS pixels',
    coreVersion: CORE_VERSION,
    simulated: simOrch.traces,
    real: realOrch.traces,
  };
  const text = JSON.stringify(payload, null, 2);
  try {
    await navigator.clipboard.writeText(text);
    copyStatus.textContent = `已复制 ${simOrch.traces.length + realOrch.traces.length} 条记录`;
  } catch {
    const ta = document.createElement('textarea');
    ta.value = text;
    ta.style.position = 'fixed';
    ta.style.opacity = '0';
    document.body.appendChild(ta);
    ta.select();
    try {
      document.execCommand('copy');
      copyStatus.textContent = '已复制（兜底方式）';
    } catch {
      copyStatus.textContent = '复制失败，请展开 JSON 手动复制';
    }
    ta.remove();
  }
});

/* 锚点按钮（事件委托） */
document.addEventListener('click', (e) => {
  const btn = e.target.closest('[data-anchor-set]');
  if (btn) setAnchor(btn.dataset.anchorSet);
});

/* 表单 */
$('#demoForm').addEventListener('submit', (e) => {
  e.preventDefault();
  showToast('已提交演示表单（视口锚定调整全部在本地完成）');
});

/* ------------------------------------------------------------------ */
/* 真实事件接入：resize / scroll / focus 全部汇入同一个编排器           */
/* ------------------------------------------------------------------ */
const vv = window.visualViewport || null;

let realStatusFrame = 0;
function updateRealApiStatus() {
  const badge = $('#realApiBadge');
  const desc = $('#realApiDesc');
  if (vv) {
    badge.textContent = '真实 REAL · visualViewport';
    desc.textContent =
      `API 可用：${vv.width.toFixed(0)}×${vv.height.toFixed(0)} @offset(${vv.offsetLeft.toFixed(0)},${vv.offsetTop.toFixed(0)}) scale=${vv.scale}`;
  } else {
    badge.textContent = '真实 REAL · window';
    desc.textContent = 'visualViewport 不可用，回退 window.innerWidth/Height（仍为真实观测）';
  }
}
function scheduleRealStatus() {
  if (realStatusFrame) return;
  realStatusFrame = requestAnimationFrame(() => {
    realStatusFrame = 0;
    updateRealApiStatus();
  });
}

if (vv) {
  vv.addEventListener('resize', () => {
    scheduleRealStatus();
    realOrch.request('visualViewport:resize');
  });
  vv.addEventListener('scroll', () => {
    scheduleRealStatus();
    realOrch.request('visualViewport:scroll');
  });
}
window.addEventListener('resize', () => realOrch.request('window:resize'));
window.addEventListener('orientationchange', () => {
  scheduleRealStatus();
  realOrch.request('orientationchange');
});
document.addEventListener('focusin', (e) => {
  const el = e.target;
  if (isEditable(el)) {
    realOrch.request(`focus:${el.id || el.name || el.tagName.toLowerCase()}`);
  }
});
[ $('#formScroll'), $('#pageScroll') ].forEach((el) => {
  el.addEventListener('scroll', (e) => {
    if (isSelfScrollEvent(e.target)) return;
    realOrch.request(`scroll:${e.target.id || 'container'}`);
  }, { passive: true });
});
document.addEventListener('visibilitychange', () => {
  if (!document.hidden) realOrch.request('visibility-visible');
});

/* ------------------------------------------------------------------ */
/* 初始化                                                              */
/* ------------------------------------------------------------------ */
function initApp() {
  buildFillerContent();

  // 恢复已选阅读锚点的视觉状态
  if (anchorId && anchorBlock()) {
    $$('.read-block').forEach((block) => {
      block.classList.toggle('anchor-selected', block.dataset.anchor === anchorId);
    });
    $('#anchorChip').hidden = false;
    $('#anchorChipId').textContent = anchorId;
  } else {
    anchorId = null;
  }

  renderEmpty(simLog, '点击上方场景按钮重放（初始已载入“键盘弹出”模型）');
  renderEmpty(realLog, '在真实页面聚焦输入框、滚动或缩放视口后，这里出现真实观测');
  markActiveScenario('keyboard-open');
  syncSlidersToModel(SCENARIOS['keyboard-open'].model);
  scenarioNote.textContent = SCENARIOS['keyboard-open'].note;
  updateRealApiStatus();

  // 用初始键盘场景跑一次共享核心，给出第一条 SIM 轨迹与示意图。
  simOrch.request('replay:keyboard-open');

  window.__vpCoreVersion = CORE_VERSION;
}

window.__vpBoot = { ready: false, error: null };
try {
  initApp();
  window.__vpBoot.ready = true;
} catch (err) {
  window.__vpBoot.error = String(err?.stack || err);
  console.error('[vp] init failed:', err);
}

// 无头/自检入口：index.html#selftest 时运行独立自检并把报告写入页面。
if (location.hash.includes('selftest')) {
  import('./selftest.mjs')
    .then((m) => m.runSelfTest())
    .catch((err) => {
      const report = $('#selftest-report');
      report.hidden = false;
      report.textContent = `FAIL selftest 模块加载失败: ${String(err?.stack || err)}`;
    });
}
