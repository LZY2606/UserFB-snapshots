// menu.js —— 原生菜单模拟页接线：macOS 风格菜单栏/弹窗渲染、按 data-action-id
// 绑定点击、冻结 HUD、点击结果 Toast 与同步日志。状态机在 menu-sync.js，
// 帧处理链在 actors.js（与 Node 自动化共用）。
import { connectSSE, postFrame, hhmmss } from './api.js';
import { createMenuActor } from './actors.js';
import { handleMenuCommand } from './commands.js';

const $ = (id) => document.getElementById(id);
const titlesEl = $('menu-titles');
const popup = $('menu-popup');
const logEl = $('log');
const toasts = $('toasts');

let activeRootId = null;

function escapeHtml(s) {
  return String(s ?? '').replace(/[&<>"']/g, (ch) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));
}

function log(text, level = 'info') {
  const line = document.createElement('span');
  line.className = `line lv-${level}`;
  line.innerHTML = `<span class="t">${hhmmss()}</span>${escapeHtml(text)}`;
  logEl.appendChild(line);
  while (logEl.children.length > 300) logEl.removeChild(logEl.firstChild);
  logEl.scrollTop = logEl.scrollHeight;
}

async function postSafe(frame) {
  try {
    await postFrame(frame);
  } catch (err) {
    log(`发送失败 ${frame?.type}: ${err.message}`, 'err');
  }
}

const EVENT_TEXT = {
  'snapshot-applied': (e) => `应用完整快照 v${e.version}（${e.count} 项${e.switched ? '，文档流切换' : ''}）`,
  'snapshot-invalid': (e) => `快照无效：${e.reason}`,
  'snapshot-invariant-violation': (e) => `快照不变量违例：${(e.errors || []).join('；')}`,
  'delta-applied': (e) => `应用增量 v${e.version}（base v${e.baseVersion}，${e.ops} ops）→ 提交点原子切换`,
  'delta-stale': (e) => `忽略过期增量 v${e.version}（当前 v${e.haveVersion}）`,
  'gap-detected': (e) => `⚠ 基准缺口：包 v${e.version} base=v${e.baseVersion}，当前 v${e.haveVersion}（${e.reason}）→ 不硬套`,
  'delta-invariant-violation': (e) => `增量破坏不变量：${(e.errors || []).join('；')}`,
  'snapshot-request': (e) => `已请求完整快照（have v${e.haveVersion}：${e.reason}）`,
  'availability-applied': (e) => `实时可用状态补丁：${e.count} 项（冻结期间也生效）`,
  open: (e) => `菜单打开 ${e.openId}，结构冻结于 v${e.version}（${e.count} 项）`,
  close: (e) => `菜单关闭 ${e.openId}，结构解冻并回到最新树`,
};

const actor = createMenuActor({
  post: postSafe,
  onEvent: (ev) => {
    const fn = EVENT_TEXT[ev.kind];
    if (fn) {
      const level = ev.kind.includes('gap') || ev.kind.includes('violation') ? 'warn'
        : ev.kind === 'delta-applied' || ev.kind === 'snapshot-applied' ? 'ok' : 'info';
      log(fn(ev), level);
    }
  },
  onClickResult: (r) => showResultToast(r),
  onState: () => render(),
});

function showResultToast(r) {
  const el = document.createElement('div');
  el.className = `toast ${r.ok ? 'ok' : 'err'}`;
  const reason = r.ok ? '' : `<div class="reason">reason=${escapeHtml(r.reason)}</div>`;
  el.innerHTML = `<b>${r.ok ? '✅ 文档接受动作' : '⛔ 文档拒绝过期点击'} · ${escapeHtml(r.actionId)}</b>
    <div>${escapeHtml(r.message || '')}${r.executed ? `<br><span class="muted">执行结果：${escapeHtml(r.executed)}</span>` : ''}</div>${reason}`;
  toasts.appendChild(el);
  while (toasts.children.length > 4) toasts.removeChild(toasts.firstChild);
  setTimeout(() => {
    el.style.transition = 'opacity .3s';
    el.style.opacity = '0';
    setTimeout(() => el.remove(), 320);
  }, 6000);
  log(`click-result ${r.actionId}: ok=${r.ok} reason=${r.reason} — ${r.message}`, r.ok ? 'ok' : 'err');
}

// ---------- 渲染 ----------
function buildRowsHtml(parentId, rows) {
  return rows
    .filter((r) => (r.parent || '') === parentId)
    .map((r) => {
      if (r.kind === 'separator') return '<div class="menu-row separator" role="separator"></div>';
      const kids = rows.filter((x) => (x.parent || '') === r.id);
      const hasSub = r.kind === 'submenu' || kids.length > 0;
      const disabled = r.enabled === false;
      const check = r.checked ? '<span class="check-col">✓</span>' : '<span class="check-col"></span>';
      const bind = hasSub || disabled ? '' : ` data-action-id="${escapeHtml(r.id)}" role="menuitem" tabindex="-1"`;
      const cls = ['menu-row', disabled ? 'disabled' : '', hasSub ? 'has-sub' : ''].filter(Boolean).join(' ');
      const tail = hasSub
        ? `<span class="arrow">▶</span><div class="submenu-flyout">${buildRowsHtml(r.id, rows)}</div>`
        : (r.shortcut ? `<span class="shortcut">${escapeHtml(r.shortcut)}</span>` : '');
      return `<div class="${cls}"${bind}${disabled ? ' aria-disabled="true"' : ''}>${check}<span class="label">${escapeHtml(r.label || r.id)}</span>${tail}</div>`;
    }).join('');
}

function positionPopup() {
  const titleEl = titlesEl.querySelector(`[data-root-id="${CSS.escape(activeRootId)}"]`);
  if (!titleEl) return;
  const rect = titleEl.getBoundingClientRect();
  popup.style.top = `${rect.bottom + 2}px`;
  const width = popup.offsetWidth || 260;
  const left = Math.min(rect.left, window.innerWidth - width - 12);
  popup.style.left = `${Math.max(8, left)}px`;
}

function render() {
  const sync = actor.sync;
  const rows = sync.renderRows();

  // 菜单栏标题：打开期间也取自冻结渲染集，保证整条菜单结构一致冻结。
  const roots = rows.filter((r) => !r.parent);
  titlesEl.innerHTML = roots.map((r) => {
    const open = sync.isFrozen && activeRootId === r.id ? ' open' : '';
    return `<span class="menu-title${open}" data-root-id="${escapeHtml(r.id)}">${escapeHtml(r.label || r.id)}</span>`;
  }).join('');

  if (sync.isFrozen && activeRootId && roots.some((r) => r.id === activeRootId)) {
    popup.style.display = 'block';
    popup.innerHTML = buildRowsHtml(activeRootId, rows);
    requestAnimationFrame(positionPopup);
  } else {
    popup.style.display = 'none';
    popup.innerHTML = '';
  }

  // HUD
  const s = sync.getState();
  $('hud-doc').textContent = s.docId ?? '（等待快照）';
  $('hud-version').textContent = `v${s.appliedVersion}`;
  $('hud-freeze').textContent = s.frozen ? `已冻结 · ${String(s.openId ?? '').slice(-8)}` : '未打开';
  $('hud-frozen-ver').textContent = s.frozen ? `v${s.frozenVersion}` : '-';
  const radio = s.radio;
  $('hud-radio').innerHTML = radio.length
    ? radio.map((r) => `<span class="badge ${r.ok ? 'green' : 'red'}">${escapeHtml(r.group)} ${r.count}/1${r.ok ? ' ✓' : ' ✗'}</span>`).join(' ')
    : '<span class="faint">无</span>';
  $('hud-stats').textContent = `Δ应用 ${s.stats.deltasApplied} · 快照 ${s.stats.snapshots} · 缺口 ${s.stats.gaps} · 实时补丁 ${s.stats.availability}`;
  $('freeze-banner').classList.toggle('show', s.frozen);
  $('freeze-ver').textContent = `v${s.frozenVersion}`;
}

// ---------- 交互 ----------
function openRoot(rootId) {
  activeRootId = rootId;
  if (!actor.sync.isFrozen) {
    handleMenuCommand(actor.sync, { command: 'open-root', rootId }, (f) => postSafe(f), () => render());
  }
  render();
}

function closeMenu() {
  activeRootId = null;
  if (actor.sync.isFrozen) {
    handleMenuCommand(actor.sync, { command: 'close-menu' }, (f) => postSafe(f), () => render());
  }
  render();
}

titlesEl.addEventListener('click', (e) => {
  const t = e.target.closest('[data-root-id]');
  if (!t) return;
  const rootId = t.dataset.rootId;
  if (actor.sync.isFrozen && activeRootId === rootId) closeMenu();
  else openRoot(rootId);
});
titlesEl.addEventListener('mouseover', (e) => {
  const t = e.target.closest('[data-root-id]');
  if (t && actor.sync.isFrozen) openRoot(t.dataset.rootId);
});

popup.addEventListener('click', async (e) => {
  const row = e.target.closest('[data-action-id]');
  if (!row || !popup.contains(row)) return;
  if (row.classList.contains('disabled')) return;
  const actionId = row.dataset.actionId;
  log(`点击行（绑定 data-action-id=${actionId}，非下标）`, 'info');
  await actor.activateRow(actionId); // 发送 click + menu-close，状态机解冻
  activeRootId = null;
  render();
});

document.addEventListener('click', (e) => {
  if (!actor.sync.isFrozen) return;
  if (e.target.closest('#menubar') || e.target.closest('#menu-popup')) return;
  closeMenu();
});
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') closeMenu();
});
window.addEventListener('resize', () => { if (actor.sync.isFrozen) positionPopup(); });
$('btn-close-menu').addEventListener('click', closeMenu);
$('btn-clear-log').addEventListener('click', () => { logEl.innerHTML = ''; });

setInterval(() => { $('clock').textContent = hhmmss().slice(0, 8); }, 1000);

// ---------- SSE ----------
connectSSE('menu', {
  hello: () => {
    $('dot-sse').classList.add('live');
    $('sse-text').textContent = 'SSE 已连接';
    log('菜单侧 SSE 已连接；主动请求当前文档完整快照', 'ok');
    postSafe({
      id: `sreq_${Date.now().toString(36)}`,
      type: 'snapshot-request', from: 'menu', to: 'document', ts: Date.now(),
      docId: actor.sync.docId ?? '', haveVersion: actor.sync.appliedVersion, reason: 'menu-page-connected',
    });
  },
  error: () => { $('dot-sse').classList.remove('live'); $('sse-text').textContent = 'SSE 重连中…'; },
  frame: (frame) => { actor.ingest(frame); },
  reset: () => {
    actor.sync.reset();
    activeRootId = null;
    render();
    log('收到中继会话重置：菜单同步状态机清空，等待文档新快照', 'warn');
  },
});

render();
log('原生菜单模拟器就绪：等待文档快照（或由控制台剧本驱动）', 'ok');
