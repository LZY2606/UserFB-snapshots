// 手势仲裁实验室前端入口：
//   1. 构建可滚动侧栏 + 画布卡片 + 缩放舞台；
//   2. 用 web/gesture 核心创建实时仲裁器，DOM 桥接原生 Pointer Events；
//   3. 配置从 Go /api/config 加载/保存（会话快照由核心保证）；
//   4. 脚本库从 Go /api/scripts 加载，重放台逐步渲染候选/胜者/取消；
//   5. 鼠标双指模式用一个真实鼠标触点 + 合成第二触点驱动同一仲裁管线。

import { GestureArbiter } from './gesture/arbiter.js';
import { createDomGestureHandlers, resetPrototypeView } from './gesture/dom-handlers.js';
import { attachPointerBridge, dispatchSyntheticPointer, resolveStepTarget } from './gesture/dom-bridge.js';
import { describeStep, describeCandidate } from './gesture/script.js';

const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => [...document.querySelectorAll(sel)];
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const escapeHtml = (s) => String(s ?? '').replace(/[&<>"']/g, (ch) =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));

const WIN_LABEL = {
  'sidebar-scroll': '侧栏滚动',
  'card-drag': '卡片拖动',
  'pinch-zoom': '双指缩放',
};
const CASE_PILL = {
  normal: ['normal', 'normal'],
  counterexample: ['counterexample', '反例'],
  recovery: ['recovery', '恢复'],
  pinch: ['pinch', '双指'],
  'recovery-rollback': ['recovery', '回滚'],
};

// ---------------------------------------------------------------------------
// 1. 构建演示界面内容
// ---------------------------------------------------------------------------
function buildSidebarCards() {
  const list = $('#sidebarList');
  const names = ['首页概览', '组件库', '按钮', '输入框', '卡片', '导航', '表格', '图表', '表单', '弹窗',
    '标签页', '面包屑', '进度条', '开关', '滑块', '日期选择', '上传', '头像', '徽章', '提示',
    '抽屉', '菜单', '树', '分页', '筛选器', '搜索', '工具栏', '状态栏'];
  list.innerHTML = names.map((name, i) => {
    const id = `side-${i + 1}`;
    return `
      <article class="side-card" data-zone="sidebar-card" data-card-id="${id}">
        <h3><span class="card-tag">SIDEBAR</span>${escapeHtml(name)}卡 ${i + 1}</h3>
        <p>竖向拖动归侧栏滚动；若横向位移与竖向相等（如 6/6），竖向优先，拖动被取消。</p>
      </article>`;
  }).join('');
}

function buildCanvasCards() {
  const stage = $('#canvasStage');
  const cards = [
    { id: 'canvas-1', left: 70, top: 60, color: '#4c6ef5', title: '登录卡片', desc: '画布上的可拖动卡片：横向先超过 6px 即由拖动获胜。', foot: 'card-id=canvas-1' },
    { id: 'canvas-2', left: 330, top: 120, color: '#2f9e44', title: '数据面板', desc: '阈值内的小幅移动只观望；pointercancel 后不提交位移。', foot: 'card-id=canvas-2' },
    { id: 'canvas-3', left: 600, top: 70, color: '#e8590c', title: '图表容器', desc: '拖动发布预览后若被取消，transform 会回滚，不残留。', foot: 'card-id=canvas-3' },
    { id: 'canvas-4', left: 120, top: 360, color: '#7048e8', title: '导航栏原型', desc: '第二触点在胜出前加入时，双指缩放才会进入竞争。', foot: 'card-id=canvas-4' },
    { id: 'canvas-5', left: 470, top: 420, color: '#0c8599', title: '表单区块', desc: '胜出后才加入的新触点不能抢走原手势。', foot: 'card-id=canvas-5' },
    { id: 'canvas-6', left: 760, top: 330, color: '#e64980', title: '图片占位', desc: '双指间距变化超过阈值后，舞台按间距比缩放。', foot: 'card-id=canvas-6' },
  ];
  stage.innerHTML = cards.map((c) => `
    <article class="canvas-card" data-zone="canvas-card" data-card-id="${c.id}"
             style="left:${c.left}px;top:${c.top}px;">
      <div class="cc-head"><span class="cc-color" style="background:${c.color}"></span><h3>${escapeHtml(c.title)}</h3></div>
      <p>${escapeHtml(c.desc)}</p>
      <div class="cc-foot">${c.foot}</div>
    </article>`).join('');
}

buildSidebarCards();
buildCanvasCards();

// ---------------------------------------------------------------------------
// 2. 实时仲裁器 + 真实 DOM 效果 + 原生 Pointer Events 桥接
// ---------------------------------------------------------------------------
const sidebarEl = $('#sidebar');
const stageEl = $('#canvasStage');
const view = { scale: 1 };
const zoomBadge = $('#zoomBadge');

const refs = {
  sidebar: sidebarEl,
  stage: stageEl,
  view,
  getCard: (id) => document.querySelector(`[data-card-id="${CSS.escape(String(id))}"]`),
  cards: $$('[data-card-id]'),
  onViewChange: (info) => {
    if (info?.scale != null) zoomBadge.textContent = `${Math.round(info.scale * 100)}%`;
  },
};

const liveHandlers = createDomGestureHandlers(refs);
const live = new GestureArbiter({ config: { threshold: 6 }, handlers: liveHandlers });

function setZoom(next) {
  const s = clamp(next, 0.4, 2.6);
  view.scale = s;
  stageEl.style.transform = `scale(${Math.round(s * 100) / 100})`;
  zoomBadge.textContent = `${Math.round(s * 100)}%`;
}
$('#zoomIn').addEventListener('click', () => setZoom(view.scale * 1.15));
$('#zoomOut').addEventListener('click', () => setZoom(view.scale / 1.15));
$('#zoomReset').addEventListener('click', () => {
  resetPrototypeView(refs);
  toast('视图已复位');
});

// 鼠标驱动的双触点模拟器：真实鼠标始终是 pointerId=1；
// 开启后在画布上按下会合成 pointerId=2 的第二触点，移动/抬起同步。
const companion = { on: false, spread: 120, active: false, mx: 0, my: 0 };
const companionToggle = $('#companionToggle');
const spreadSlider = $('#simSpread');
const spreadValue = $('#simSpreadValue');

companionToggle.addEventListener('change', () => {
  companion.on = companionToggle.checked;
  toast(companion.on
    ? '鼠标双指模式已开启：在画布卡片上按住左键，再用滚轮调整双指间距'
    : '鼠标双指模式已关闭');
});
spreadSlider.addEventListener('input', () => {
  companion.spread = Number(spreadSlider.value);
  spreadValue.textContent = `${companion.spread}px`;
});
$('#canvasViewport').addEventListener('wheel', (e) => {
  if (!companion.on) return;
  e.preventDefault();
  companion.spread = clamp(companion.spread + e.deltaY * 0.6, 40, 300);
  spreadSlider.value = String(Math.round(companion.spread));
  spreadValue.textContent = `${Math.round(companion.spread)}px`;
  // 间距变化需要一次虚拟触点移动来驱动仲裁与缩放。
  if (companion.active) {
    live.dispatch({
      type: 'pointermove', pointerId: 2, pointerType: 'touch',
      x: companion.mx + companion.spread, y: companion.my - 24,
      zone: 'canvas', synthetic: 'companion',
    });
  }
}, { passive: false });

function companionP2Down(ev) {
  live.dispatch({
    type: 'pointerdown', pointerId: 2, pointerType: 'touch',
    x: ev.x + companion.spread, y: ev.y - 24, zone: 'canvas', synthetic: 'companion',
  });
}
function companionP2Move() {
  live.dispatch({
    type: 'pointermove', pointerId: 2, pointerType: 'touch',
    x: companion.mx + companion.spread, y: companion.my - 24, zone: 'canvas', synthetic: 'companion',
  });
}
function companionP2Up() {
  live.dispatch({
    type: 'pointerup', pointerId: 2, pointerType: 'touch',
    x: companion.mx + companion.spread, y: companion.my - 24, zone: 'canvas', synthetic: 'companion',
  });
}

attachPointerBridge(live, {
  onAfterDispatch(native, ev) {
    if (!companion.on || !native.isTrusted || ev.pointerType !== 'mouse') return;
    if (native.type === 'pointerdown' && native.button === 0 && (ev.zone || '').startsWith('canvas')) {
      companion.active = true;
      companion.mx = ev.x;
      companion.my = ev.y;
      companionP2Down(ev); // 真实 p1 已入会话且仍 pending，p2 在任何胜出前加入
    } else if (native.type === 'pointermove') {
      companion.mx = ev.x;
      companion.my = ev.y;
      if (companion.active) companionP2Move();
    } else if (native.type === 'pointerup') {
      if (companion.active) {
        companionP2Up();
        companion.active = false;
      }
    } else if (native.type === 'pointercancel') {
      companion.active = false; // 真实 pointercancel 已中止整个竞争
    }
  },
});

// ---------------------------------------------------------------------------
// 3. 状态栏（实时仲裁器状态）
// ---------------------------------------------------------------------------
const statusDot = $('#statusDot');
const statusPhase = $('#statusPhase');
const statusWinner = $('#statusWinner');
const statusCancels = $('#statusCancels');
const statusCapture = $('#statusCapture');
const statusSnapshot = $('#statusSnapshot');

function renderStatus(rec) {
  statusCancels.textContent = String(live.cancelCount);
  statusCapture.textContent = `${live.capture.acquired} / ${live.capture.released}`;
  if (rec?.aborted) {
    statusDot.className = 'dot dot-abort';
    statusPhase.textContent = `竞争中止（${rec.endReason || rec.note}）`;
    return;
  }
  if (live.session?.winnerId) {
    statusDot.className = 'dot dot-win';
    statusPhase.textContent = '已裁决';
    statusWinner.textContent = WIN_LABEL[live.session.winnerId] || live.session.winnerId;
    return;
  }
  if (rec?.type === 'pointerdown') {
    statusDot.className = 'dot dot-watch';
    statusPhase.textContent = '首个触点已开始 · 观望中（<6px 不触发）';
    statusWinner.textContent = '—';
    return;
  }
  if (rec?.note === 'observing-below-threshold') {
    statusDot.className = 'dot dot-watch';
    statusPhase.textContent = '观望：位移不足阈值';
    return;
  }
  if (rec?.type === 'pointerup') {
    statusDot.className = 'dot dot-idle';
    statusPhase.textContent = '空闲';
    statusWinner.textContent = '—';
    statusSnapshot.textContent = '会话阈值：—';
  }
}
live.on('step', renderStatus);
live.on('session-start', ({ config }) => {
  statusSnapshot.textContent = `会话阈值：${config.threshold}px（开始时快照）`;
});
live.on('session-end', ({ winner }) => {
  statusSnapshot.textContent = '会话阈值：—（竞争结束，新手势将用最新配置）';
  if (!winner) {
    statusDot.className = 'dot dot-idle';
    statusPhase.textContent = '空闲';
  }
});
live.on('cancel', (rec) => {
  toast(`取消投递：${WIN_LABEL[rec.to] || rec.to}（${rec.reason}）`, rec.reason === 'lost' ? '' : 'error');
});
live.on('win', ({ winner }) => {
  toast(`胜者：${WIN_LABEL[winner] || winner}`);
});

// ---------------------------------------------------------------------------
// 4. 配置：从 Go 加载 / 保存；核心只让新会话使用新配置
// ---------------------------------------------------------------------------
const cfgThreshold = $('#cfgThreshold');
const cfgState = $('#cfgState');
let serverConfig = null;

function applyConfigToArbiter(cfg) {
  serverConfig = cfg;
  cfgThreshold.value = String(cfg.threshold ?? 6);
  live.setConfig({
    threshold: cfg.threshold ?? 6,
    pinchThreshold: cfg.pinchThreshold ?? cfg.threshold ?? 6,
    tieBreak: cfg.tieBreak || 'vertical',
    pinchEnabled: cfg.allowSecondBeforeWin !== false,
  });
}

async function loadConfig(quiet = false) {
  try {
    const res = await fetch('/api/config');
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const cfg = await res.json();
    applyConfigToArbiter(cfg);
    cfgState.textContent = `Go 配置 threshold=${cfg.threshold} · 仅对新会话生效`;
    if (!quiet) toast('已从 Go 刷新配置（进行中的手势规则不变）');
  } catch (err) {
    cfgState.textContent = '无法连接 Go /api/config（请用 go run . 启动）';
    console.warn('loadConfig failed', err);
  }
}
$('#cfgReload').addEventListener('click', () => loadConfig(false));
$('#cfgSave').addEventListener('click', async () => {
  const threshold = Number(cfgThreshold.value);
  if (!Number.isFinite(threshold) || threshold < 1 || threshold > 200) {
    return toast('阈值需为 1..200 的数字', 'error');
  }
  const body = {
    threshold,
    pinchThreshold: serverConfig?.pinchThreshold ?? threshold,
    tieBreak: 'vertical',
    allowSecondBeforeWin: true,
  };
  try {
    const res = await fetch('/api/config', {
      method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
    applyConfigToArbiter(data);
    toast(`配置已保存到 Go（threshold=${threshold}）；进行中的手势仍用开始时的快照`);
  } catch (err) {
    toast(`保存失败：${err.message}`, 'error');
  }
});
loadConfig(true);

// ---------------------------------------------------------------------------
// 5. 脚本库
// ---------------------------------------------------------------------------
const libraryEl = $('#scriptLibrary');
const scriptEditor = $('#scriptEditor');
let library = [];
let currentScript = null;

async function fetchScript(id) {
  const res = await fetch(`/api/scripts/${encodeURIComponent(id)}`);
  if (res.ok) return res.json();
  // 兜底：直接取内嵌静态脚本文件。
  const fallback = await fetch(`./scripts/${id}.json`);
  if (!fallback.ok) throw new Error(`脚本 ${id} 不可用`);
  return fallback.json();
}

function renderLibrary(activeId) {
  libraryEl.innerHTML = library.map((s) => {
    const [pillClass, pillText] = CASE_PILL[s.caseRef] || ['', '脚本'];
    return `
      <button type="button" class="script-btn ${s.id === activeId ? 'active' : ''}" data-id="${escapeHtml(s.id)}">
        <span class="sb-name">${escapeHtml(s.name || s.id)}
          <span class="case-pill ${pillClass}">${pillText}</span>
          ${s.builtin ? '<span class="case-pill">内置</span>' : '<span class="case-pill" style="background:#fff4e6;color:#e8590c">已保存</span>'}
        </span>
        <span class="sb-meta">${s.stepsCount} 步${s.description ? ` · ${escapeHtml(s.description.slice(0, 46))}…` : ''}</span>
      </button>`;
  }).join('');
  libraryEl.querySelectorAll('.script-btn').forEach((btn) => {
    btn.addEventListener('click', async () => {
      try {
        const sc = await fetchScript(btn.dataset.id);
        await loadScript(sc);
        renderLibrary(sc.id);
      } catch (err) {
        toast(`加载脚本失败：${err.message}`, 'error');
      }
    });
  });
}

async function loadLibrary(selectId = 'normal-tie') {
  try {
    const res = await fetch('/api/scripts');
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const data = await res.json();
    library = data.scripts || [];
  } catch (err) {
    // 离线/静态兜底：内置五个脚本的摘要。
    library = [
      { id: 'normal-tie', name: 'normal · 侧栏卡片 6/6 相等竖向优先', caseRef: 'normal', stepsCount: 4, builtin: true },
      { id: 'counterexample-after-win', name: 'counterexample · 拖动胜出后第二触点加入', caseRef: 'counterexample', stepsCount: 8, builtin: true },
      { id: 'recovery-cancel', name: 'recovery · 阈值内移动后 pointercancel', caseRef: 'recovery', stepsCount: 3, builtin: true },
      { id: 'pinch-before-win', name: '附加 · 胜出前第二触点 → 双指缩放', caseRef: 'pinch', stepsCount: 7, builtin: true },
      { id: 'cancel-after-win-rollback', name: '附加 · 胜出预览后取消回滚', caseRef: 'recovery-rollback', stepsCount: 4, builtin: true },
    ];
  }
  renderLibrary(selectId);
  const sc = await fetchScript(selectId).catch(() => null);
  if (sc) await loadScript(sc, { autoplay: true });
}

$('#scriptSave').addEventListener('click', async () => {
  let sc;
  try {
    sc = JSON.parse(scriptEditor.value);
  } catch (err) {
    return toast(`JSON 解析失败：${err.message}`, 'error');
  }
  try {
    const res = await fetch('/api/scripts', {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(sc),
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
    $('#scriptSaveState').textContent = `已保存：${data.id}`;
    toast(`脚本已保存到 Go（data/scripts/${data.id}.json）`);
    await loadLibrary(data.id);
  } catch (err) {
    toast(`保存脚本失败：${err.message}`, 'error');
  }
});

// ---------------------------------------------------------------------------
// 6. 重放台：JS 核心逐步轨迹 + 可选真实 DOM 派发 + Go 服务端重放
// ---------------------------------------------------------------------------
const traceBody = $('#traceBody');
const replayName = $('#replayName');
const replaySource = $('#replaySource');
const replaySummary = $('#replaySummary');
const playBtn = $('#playBtn');
const stepBtn = $('#stepBtn');
const resetReplayBtn = $('#resetReplayBtn');
const goReplayBtn = $('#goReplayBtn');
const syncDom = $('#syncDom');
const playSpeed = $('#playSpeed');

const player = { arbiter: null, script: null, index: 0, playing: false, source: 'js', goRows: null };

function loadScript(sc, opts = {}) {
  stopPlayback();
  currentScript = sc;
  player.script = sc;
  player.index = 0;
  player.source = 'js';
  player.goRows = null;
  player.arbiter = new GestureArbiter({ config: sc.config || {} });
  replayName.textContent = sc.name || sc.id || '未命名脚本';
  replaySource.textContent = '轨迹来源：JS 核心';
  replaySource.className = 'source-badge source-js';
  scriptEditor.value = JSON.stringify(sc, null, 2);
  traceBody.innerHTML = '';
  replaySummary.innerHTML = '就绪：点击「播放」或「单步」，每一步都会列出候选、胜者与取消次数。';
  resetPrototypeView(refs);
  live.reset();
  renderStatus();
  renderTrace([], -1);
  if (opts.autoplay) play();
}

function candidateChips(rec) {
  if (!rec.candidates || rec.candidates.length === 0) {
    return '<span class="hint-inline">（本步无候选）</span>';
  }
  return rec.candidates.map((c) => {
    let cls = 'chip';
    if (rec.winner && c.id === rec.winner) cls += ' winner';
    else if (c.crossed) cls += ' crossed';
    return `<span class="${cls}" title="${escapeHtml(c.label)}">${escapeHtml(describeCandidate(c))}</span>`;
  }).join('');
}

function renderTrace(rows, currentSeq = -1) {
  if (!rows || rows.length === 0) {
    traceBody.innerHTML = '<tr class="trace-empty"><td colspan="5">尚无步骤。</td></tr>';
    return;
  }
  traceBody.innerHTML = rows.map((r, i) => {
    const isCurrent = i === currentSeq;
    const rowCls = [
      isCurrent ? 'row-current' : '',
      r.winner ? 'row-win-step' : '',
    ].join(' ');
    const winnerCell = r.winner
      ? `<span class="winner-tag">${escapeHtml(WIN_LABEL[r.winner] || r.winner)}</span>`
      : '<span class="winner-tag none">—</span>';
    const cancelCell = r.cancels?.length
      ? `${r.cancels.map((x) => `<span class="cancel-badge">${escapeHtml(x.to)}:${escapeHtml(x.reason)}</span>`).join('')}<div class="cancel-zero">累计 ${r.cancelCount}</div>`
      : `<span class="cancel-zero">0</span><div class="cancel-zero">累计 ${r.cancelCount}</div>`;
    const note = r.note ? `<span class="step-note">${escapeHtml(r.note)}</span>` : '';
    return `
      <tr class="${rowCls}" data-seq="${r.seq ?? i}">
        <td class="col-seq">${i + 1}</td>
        <td class="col-event">${escapeHtml(describeStep(r))}${note}</td>
        <td>${candidateChips(r)}</td>
        <td class="col-winner">${winnerCell}</td>
        <td class="col-cancel cancel-cell">${cancelCell}</td>
      </tr>`;
  }).join('');
  const current = traceBody.querySelector('tr.row-current');
  current?.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
}

function renderSummaryFrom(s) {
  const winnerText = s.winner ? WIN_LABEL[s.winner] || s.winner : '无（观望/取消）';
  replaySummary.innerHTML = `
    <span>最终胜者：<b class="summary-win">${escapeHtml(winnerText)}</b></span>
    <span>取消次数：<b class="summary-cancel">${s.cancelCount ?? 0}</b></span>
    <span>步骤数：<b>${s.steps ?? 0}</b></span>
    <span>捕获 获取/释放：<b>${s.captureAcquired ?? 0} / ${s.captureReleased ?? 0}</b></span>
    <span style="color:var(--ink-soft)">${player.source === 'go' ? '由 Go internal/gesture 移植仲裁器产出' : '由浏览器同一套 GestureArbiter 核心产出'}</span>`;
}

function stepOnce() {
  const sc = player.script;
  if (!sc || player.index >= sc.steps.length) return false;
  // 一旦由 JS 核心推进，来源徽标切回 JS（可能刚看完 Go 服务端轨迹）。
  if (player.source !== 'js') {
    player.source = 'js';
    replaySource.textContent = '轨迹来源：JS 核心';
    replaySource.className = 'source-badge source-js';
  }
  const step = sc.steps[player.index];
  const rec = player.arbiter.dispatch(step);
  player.index += 1;
  if (syncDom.checked) {
    const target = resolveStepTarget(step);
    const ok = dispatchSyntheticPointer(step, target);
    if (!ok) console.warn('无法为步骤解析 DOM 目标', step);
  }
  renderTrace(player.arbiter.records, player.index - 1);
  renderSummaryFrom({
    winner: player.arbiter.wins.at(-1)?.winner || null,
    cancelCount: player.arbiter.cancelCount,
    steps: player.arbiter.records.length,
    captureAcquired: player.arbiter.capture.acquired,
    captureReleased: player.arbiter.capture.released,
  });
  return player.index < sc.steps.length;
}

function stopPlayback() {
  player.playing = false;
  playBtn.textContent = '▶ 播放';
}

async function play() {
  if (player.playing) {
    stopPlayback();
    return;
  }
  if (!player.script) return toast('请先选择脚本', 'error');
  if (player.index >= player.script.steps.length) loadScript(player.script);
  player.playing = true;
  playBtn.textContent = '⏸ 暂停';
  const delay = Number(playSpeed.value) || 200;
  while (player.playing && player.index < player.script.steps.length) {
    const more = stepOnce();
    if (!more) break;
    await sleep(delay);
  }
  stopPlayback();
}

playBtn.addEventListener('click', play);
stepBtn.addEventListener('click', () => {
  stopPlayback();
  if (!player.script) return toast('请先选择脚本', 'error');
  if (player.index >= player.script.steps.length) return toast('脚本已播完，请点「重置」', 'error');
  stepOnce();
});
resetReplayBtn.addEventListener('click', () => {
  if (player.script) loadScript(player.script);
});

goReplayBtn.addEventListener('click', async () => {
  if (!player.script) return toast('请先选择脚本', 'error');
  stopPlayback();
  try {
    const res = await fetch('/api/replay', {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ id: player.script.id }),
    });
    const trace = await res.json();
    if (!res.ok) throw new Error(trace.error || `HTTP ${res.status}`);
    player.source = 'go';
    player.goRows = trace.steps || [];
    replaySource.textContent = '轨迹来源：Go 服务端重放';
    replaySource.className = 'source-badge source-go';
    renderTrace(player.goRows, -1);
    renderSummaryFrom(trace);
    toast('Go 仲裁器重放完成');
  } catch (err) {
    toast(`Go 重放失败（需要 go run . 启动服务）：${err.message}`, 'error');
  }
});

// ---------------------------------------------------------------------------
// 7. Toast
// ---------------------------------------------------------------------------
let toastTimer = null;
function toast(msg, kind = '') {
  const el = $('#toast');
  el.textContent = msg;
  el.className = `toast show ${kind === 'error' ? 'error' : ''}`;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { el.className = 'toast'; }, 2600);
}

// 启动：加载脚本库并自动载入 normal 脚本（自动播放一次，立即展示轨迹）。
loadLibrary('normal-tie');
