// control.js —— 故障控制台接线：队列 REST 控制、剧本运行（scenarios.js）、
// 点击注入器、三侧帧镜像与 presence。
import { api, connectSSE, postFrame, hhmmss } from './api.js';
import { SCENARIOS, runScenario } from './scenarios.js';

const $ = (id) => document.getElementById(id);
const transcriptEl = $('transcript');
const frameLogEl = $('frame-log');
const resultLogEl = $('result-log');
const queueTbody = $('queue-tbody');

const busFrames = []; // 剧本环境使用的镜像帧环形缓冲
const ACTION_IDS = new Set([
  'file.new', 'file.open', 'file.save', 'file.close', 'file.recent',
  'edit.undo', 'edit.redo', 'edit.cut', 'edit.copy', 'edit.paste', 'edit.select-all',
  'view.mode.edit', 'view.mode.preview', 'view.zoom-in', 'view.zoom-out', 'view.zoom-reset', 'view.sidebar',
  'note.mode.write', 'note.mode.read', 'note.clear', 'note.wordcount', 'help.about',
]);

function escapeHtml(s) {
  return String(s ?? '').replace(/[&<>"']/g, (ch) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));
}

function appendLog(el, text, level = 'info', cap = 500) {
  const line = document.createElement('span');
  line.className = `line lv-${level}`;
  line.innerHTML = `<span class="t">${hhmmss()}</span>${escapeHtml(text)}`;
  el.appendChild(line);
  while (el.children.length > cap) el.removeChild(el.firstChild);
  el.scrollTop = el.scrollHeight;
}

function transcriptLog(text, level = 'info') {
  appendLog(transcriptEl, text, level, 800);
}

// ---------- 队列渲染 ----------
function stateBadge(state) {
  const map = { pending: ['amber', '待放行'], delivered: ['green', '已投递'], dropped: ['red', '已丢弃'] };
  const [cls, txt] = map[state] ?? ['gray', state];
  return `<span class="badge ${cls}">${txt}</span>`;
}

function renderQueue(snap) {
  if (!snap) return;
  $('auto-struct').checked = !!snap.autoStruct;
  $('queue-summary').innerHTML =
    `共 <b>${snap.packets.length}</b> · 待放行 <span style="color:#ffb84d">${snap.pending}</span> · 已投递 ${snap.delivered} · 已丢弃 ${snap.dropped}`;
  queueTbody.innerHTML = snap.packets.slice().reverse().map((p) => {
    const time = new Date(p.arrivedAt).toLocaleTimeString('zh-CN', { hour12: false }) +
      '.' + String(new Date(p.arrivedAt).getMilliseconds()).padStart(3, '0');
    const canAct = p.state === 'pending';
    return `<tr>
      <td class="mono">${escapeHtml(p.qid)}</td>
      <td><span class="badge ${p.type === 'snapshot' ? 'purple' : 'blue'}">${p.type}</span></td>
      <td class="mono">${escapeHtml(p.docId || '-')}</td>
      <td class="mono">v${p.version}${p.baseVersion ? ` ← v${p.baseVersion}` : ''}</td>
      <td class="muted">${escapeHtml(p.summary)}</td>
      <td>${stateBadge(p.state)}${p.note ? `<div class="faint" style="font-size:11px">${escapeHtml(p.note)}</div>` : ''}</td>
      <td class="mono faint">${time}</td>
      <td class="mono">${p.releaseOrder ? `#${p.releaseOrder}` : '-'}</td>
      <td class="btn-row" style="gap:4px">
        <button class="btn ok tiny" data-act="release" data-qid="${escapeHtml(p.qid)}" ${canAct ? '' : 'disabled'}>放行</button>
        <button class="btn err tiny" data-act="drop" data-qid="${escapeHtml(p.qid)}" ${canAct ? '' : 'disabled'}>丢弃</button>
      </td>
    </tr>`;
  }).join('');
}

queueTbody.addEventListener('click', async (e) => {
  const btn = e.target.closest('button[data-act]');
  if (!btn) return;
  const { act, qid } = btn.dataset;
  try {
    if (act === 'release') await api.releaseOne(qid);
    if (act === 'drop') await api.dropOne(qid);
    await refreshQueue();
  } catch (err) {
    transcriptLog(`队列操作失败 ${qid}/${act}: ${err.message}`, 'err');
  }
});

async function refreshQueue() {
  try { renderQueue(await api.queue()); } catch (err) { /* SSE/poll 会补 */ }
}

$('auto-struct').addEventListener('change', async (e) => {
  const on = e.target.checked;
  const snap = await api.setAuto(on);
  renderQueue(snap);
  transcriptLog(`结构包自动放行 → ${on ? '开启（pending 已按序冲刷）' : '关闭（结构包将挂起等待手动释放）'}`, on ? 'ok' : 'warn');
});
$('btn-release-arrival').addEventListener('click', async () => {
  const r = await api.releaseAll('arrival');
  transcriptLog(`按到达顺序放行 ${r.released.length} 个包：${r.released.join(', ') || '无 pending'}`, 'ok');
  refreshQueue();
});
$('btn-release-reverse').addEventListener('click', async () => {
  const r = await api.releaseAll('reverse');
  transcriptLog(`逆序放行 ${r.released.length} 个包：${r.released.join(', ')}`, 'warn');
  refreshQueue();
});
$('btn-release-shuffle').addEventListener('click', async () => {
  const r = await api.releaseAll('shuffle');
  transcriptLog(`随机乱序放行 ${r.released.length} 个包：${r.released.join(', ')}`, 'warn');
  refreshQueue();
});
$('btn-refresh-queue').addEventListener('click', refreshQueue);

$('btn-reset').addEventListener('click', async () => {
  await api.setAuto(true).catch(() => {});
  await api.resetSession();
  busFrames.length = 0;
  transcriptEl.innerHTML = '';
  appendLog(transcriptEl, '已重置全部会话：队列清空、三页状态回到初始种子、自动放行开启', 'head');
  refreshQueue();
});
$('btn-clear-transcript').addEventListener('click', () => { transcriptEl.innerHTML = ''; });

// ---------- presence ----------
function renderPresence(d) {
  const p = d.presence ?? d;
  for (const role of ['document', 'menu', 'control']) {
    const pill = $(`pill-${role}`);
    if (!pill) continue;
    const n = p[role] ?? 0;
    pill.innerHTML = `<span class="dot ${n > 0 ? 'live' : 'off'}"></span>${role === 'document' ? '文档' : role === 'menu' ? '菜单' : '控制台'} ${n}`;
  }
}

// ---------- 帧镜像 ----------
function describeFrame(f) {
  switch (f.type) {
    case 'snapshot': return `${f.docId} snapshot v${f.version} · ${f.items?.length ?? 0} items`;
    case 'delta': return `${f.docId} delta v${f.version}←v${f.baseVersion} · ${f.ops?.length ?? 0} ops`;
    case 'availability': return `${f.docId} availability · ${f.updates?.length ?? 0} updates`;
    case 'snapshot-request': return `${f.docId} snapshot-request have=v${f.haveVersion}（${f.reason}）`;
    case 'click': return `CLICK ${f.docId}/${f.actionId} open=${f.openId} renderV=${f.renderVersion}`;
    case 'click-result': return `RESULT ${f.actionId} ok=${f.ok} reason=${f.reason} ${f.message ?? ''}`;
    case 'menu-open': return `MENU-OPEN ${f.openId} @${f.docId} v${f.version}`;
    case 'menu-close': return `MENU-CLOSE ${f.openId}${f.reason ? ' ' + f.reason : ''}`;
    case 'menu-report': return `REPORT ${f.kind} ${f.version ? 'v' + f.version : ''} ${f.reason ?? ''}`;
    case 'doc-metrics': return `METRICS active=${f.activeDocId} ` + (f.docs ?? []).map((d) => `${d.id}:save=${d.saves}`).join(' ');
    case 'control-cmd': return `CMD →${f.to} ${f.command} ${f.actionId ?? f.docId ?? ''}`;
    default: return f.type;
  }
}

function pushFrameMirror(f) {
  busFrames.push(f);
  if (busFrames.length > 700) busFrames.splice(0, busFrames.length - 700);
  $('frame-count').textContent = String(busFrames.length);
  const level = f.type === 'click-result' && !f.ok ? 'err'
    : f.type === 'click' ? 'warn'
    : f.type === 'delta' || f.type === 'snapshot' ? 'info' : 'dim';
  appendLog(frameLogEl, `[${f.from ?? '?'}→${f.to ?? '?'}] ${describeFrame(f)}`, level, 220);
  if (f.type === 'click-result') appendLog(resultLogEl, `${f.ok ? '✅' : '⛔'} ${f.actionId} ok=${f.ok} reason=${f.reason} — ${f.message}`, f.ok ? 'ok' : 'err', 120);
  if (f.type === 'snapshot' && Array.isArray(f.items)) {
    for (const it of f.items) ACTION_IDS.add(it.id);
    renderActionDatalist();
  }
}

function renderActionDatalist() {
  $('action-list').innerHTML = [...ACTION_IDS].sort().map((id) => `<option value="${escapeHtml(id)}">`).join('');
}

// ---------- 点击注入 ----------
function injectClick(overrides = {}) {
  const frame = {
    id: `inj_${Date.now().toString(36)}_${Math.random().toString(36).slice(2, 6)}`,
    type: 'click', from: 'control', to: 'document', ts: Date.now(),
    docId: $('inj-doc').value,
    openId: $('inj-open').value.trim() || 'old-open-1',
    actionId: $('inj-action').value.trim(),
    renderVersion: Number($('inj-version').value || 0),
    ...overrides,
  };
  postFrame(frame).catch((err) => transcriptLog(`点击注入失败：${err.message}`, 'err'));
  appendLog(resultLogEl, `注入点击 ${frame.docId}/${frame.actionId} open=${frame.openId}`, 'warn', 120);
}
$('btn-inject-click').addEventListener('click', () => injectClick());
document.querySelectorAll('[data-inject]').forEach((btn) => {
  btn.addEventListener('click', () => {
    try { injectClick(JSON.parse(btn.dataset.inject)); } catch { injectClick(); }
  });
});
renderActionDatalist();

// ---------- 剧本卡片 ----------
let runningId = null;
const cardsEl = $('scenario-cards');
for (const sc of SCENARIOS) {
  const card = document.createElement('div');
  card.className = 'scenario-card';
  card.id = `card-${sc.id}`;
  card.innerHTML = `<h3>${sc.title}</h3><p>${sc.summary}</p>
    <div class="btn-row"><button class="btn primary sm" data-scenario="${sc.id}">▶ 运行剧本</button>
    <span class="badge gray" id="status-${sc.id}">待运行</span></div>`;
  cardsEl.appendChild(card);
}
cardsEl.addEventListener('click', async (e) => {
  const btn = e.target.closest('button[data-scenario]');
  if (!btn || runningId) return;
  const id = btn.dataset.scenario;
  runningId = id;
  btn.disabled = true;
  $(`card-${id}`).classList.add('running');
  $(`status-${id}`).className = 'badge blue';
  $(`status-${id}`).textContent = '运行中…';
  $('transcript-status').textContent = `运行中：${id}`;
  transcriptLog(`\n########## 启动剧本 ${id} ##########`, 'head');

  const env = {
    frames: busFrames,
    log: (text, level) => transcriptLog(text, level),
    api: {
      reset: () => api.resetSession(),
      setAuto: (on) => api.setAuto(on),
      listQueue: () => api.queue(),
      release: (qid) => api.releaseOne(qid),
      drop: (qid) => api.dropOne(qid),
      releaseAll: (order) => api.releaseAll(order),
    },
    send: (frame) => postFrame(frame),
  };

  const result = await runScenario(id, env);
  runningId = null;
  btn.disabled = false;
  $(`card-${id}`).classList.remove('running');
  const st = $(`status-${id}`);
  if (result.ok) {
    st.className = 'badge green';
    st.textContent = `通过 · ${result.assertions} 断言 · ${result.ms}ms`;
    $('transcript-status').innerHTML = `<span class="badge green">${id} 通过（${result.assertions} 断言）</span>`;
  } else {
    st.className = 'badge red';
    st.textContent = `失败：${(result.error || '').slice(0, 40)}`;
    $('transcript-status').innerHTML = `<span class="badge red">${id} 失败</span>`;
  }
  refreshQueue();
});

// ---------- SSE + 轮询兜底 ----------
connectSSE('control', {
  mirror: (d) => { if (d?.frame) pushFrameMirror(d.frame); },
  queue: (snap) => renderQueue(snap),
  presence: (d) => renderPresence(d),
  reset: () => { busFrames.length = 0; },
  hello: (d) => renderPresence({ presence: { control: 1, ...(d.presence ?? {}) } }),
  error: () => { /* EventSource 自动重连 */ },
});
refreshQueue();
api.status().then((s) => renderPresence(s.presence)).catch(() => {});
setInterval(refreshQueue, 2000);
setInterval(() => api.status().then((s) => renderPresence(s.presence)).catch(() => {}), 3000);
