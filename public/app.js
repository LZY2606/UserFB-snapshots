// Browser UI for the notification center. Plain ES modules, no framework.
//
// The key rule lives here as well as on the server: when the user clicks
// "已读" / "清除", we snapshot the member ids rendered at that moment
// (`visibleMembers`) and send exactly that list. A member that arrives while
// the request/reply is in flight was never shown, so it is not in the batch
// and cannot be cleared by that click.

import {api} from './api.js';
import {renderState, renderToasts, renderClears, flashNotice} from './render.js';

const state = {
  view: null,
  seenIdsByGroup: new Map(),
  clears: [],       // newest first: {token, groupId, count, clearedAt}
  expanded: {}
};

const els = {};

function bind() {
  els.groups = document.getElementById('groups');
  els.toasts = document.getElementById('toasts');
  els.undo = document.getElementById('undo-banner');
  els.clock = document.getElementById('clock-label');
  els.lateCount = document.getElementById('late-count');
  els.counts = document.getElementById('action-counts').querySelector('tbody');
  els.advance = document.getElementById('advance-ms');
  els.emitIndex = document.getElementById('emit-index');
  els.emitLate = document.getElementById('emit-late');
  els.clearDelay = document.getElementById('clear-delay');
  els.actionLost = document.getElementById('action-lost');
  els.refresh = document.getElementById('refresh');
  els.resetBtn = document.getElementById('reset');
}

function setState(view) {
  state.view = view;
  els.clock.textContent = fmtTime(view.clockNow);
  els.lateCount.textContent = String(view.latQueue.length);
  renderToasts(view, els.toasts, {close: closeToast, open: openFromToast});
  renderState(view, els.groups, {
    onRead: markRead,
    onClear: (groupId, ids) => clearMembers(groupId, ids),
    onAction: performAction,
    onToggleExpand: toggleExpand,
    onReadMember: (groupId, id) => markRead(groupId, [id]),
    onClearMember: (groupId, id) => clearMembers(groupId, [id])
  }, state.seenIdsByGroup, {expanded: state.expanded});
  renderClears(view, els.undo, state.clears, {restore: restoreBatch, dismiss: dismissClears});
  renderCounts(view.actionCounts);
}

function toggleExpand(groupId) {
  state.expanded[groupId] = !(state.expanded[groupId] !== false);
  if (state.view) setState(state.view);
}

function fmtTime(ms) {
  if (!Number.isFinite(ms)) return '—';
  const base = state.view?.clockBase ?? 1_700_000_000_000;
  return `T+${ms - base}ms`;
}

function esc(s) {
  return String(s).replace(/[&<>"']/g, ch => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39'}[ch]));
}

function renderCounts(counts) {
  const rows = Object.entries(counts || {});
  els.counts.innerHTML = rows.length
    ? '<tr><th>动作</th><th>执行</th><th>重放</th><th>拦下</th></tr>' +
      rows.map(([id, c]) => `<tr><td>${esc(id)}</td><td>${c.executed}</td><td>${c.replays}</td><td>${c.blocked}</td></tr>`).join('')
    : '<tr><td class="empty">尚无动作</td></tr>';
}

async function refresh() {
  try {
    const view = await api.getState();
    setState(view);
    return view;
  } catch (err) {
    flashNotice(els.groups, '无法连接本地服务：' + err.message, 'danger');
    throw err;
  }
}

// --- click-time snapshots ----------------------------------------------

// Member ids the user could actually see for a group. If a specific id was
// clicked, only that one is actionable; otherwise the whole visible set.
function visibleMembers(groupId) {
  return [...(state.seenIdsByGroup.get(groupId) || [])];
}

function groupOf(groupId) {
  return state.view?.groups.find(g => g.id === groupId);
}

// No await between building the payload and sending it: the server applies
// to exactly these ids.
async function markRead(groupId, onlyIds) {
  const ids = onlyIds ? [...onlyIds] : visibleMembers(groupId);
  if (!ids.length) return {changed: 0};
  const version = groupOf(groupId)?.version;
  const res = await api.read(ids, version);
  await refresh();
  return res;
}

async function clearMembers(groupId, onlyIds) {
  const ids = onlyIds ? [...onlyIds] : visibleMembers(groupId);
  if (!ids.length) return {changed: 0};
  const version = groupOf(groupId)?.version;
  // replyDelayMs is a demo seam: the effect commits synchronously; only the
  // HTTP confirmation is delayed, so the UI can show events arriving during
  // the wait.
  const replyDelayMs = Number(els.clearDelay?.value) || 0;
  const res = await api.clear(ids, version, groupId, replyDelayMs);
  if (res.changed > 0) {
    state.clears.unshift({
      token: res.token, groupId, count: res.changed,
      clearedAt: res.batch.clearedAt, eventIds: res.batch.eventIds
    });
    state.clears = state.clears.slice(0, 5);
  }
  await refresh();
  return res;
}

function dismissClears() {
  state.clears = [];
  if (state.view) setState(state.view);
}

async function restoreBatch(token) {
  if (!token) return {restored: 0};
  const res = await api.restore(token);
  state.clears = state.clears.filter(x => x.token !== token);
  await refresh();
  if (res.skippedExpired) {
    flashNotice(els.groups, `撤销恢复了 ${res.restored} 条；${res.skippedExpired} 条已过期，仅保留历史`, 'warn');
  }
  return res;
}

// Individual member action: server re-checks version and expiry in the same
// synchronous step that applies the effect.
async function performAction(eventId, version, opts = {}) {
  const actionId = opts.actionId || `act-${eventId}-v${version}-${Date.now()}`;
  // The lost-reply demo is a checkbox in the control panel; the retry path
  // is the same whether it was chosen here or forced by the caller.
  const simulateLostReply = opts.simulateLostReply ?? !!els.actionLost?.checked;
  let res = await api.action({actionId, eventId, version, simulateLostReply});
  if (res.lost) {
    res = await api.action({actionId, eventId, version, simulateLostReply: false});
    flashNotice(els.groups, `确认回复丢失，重试 ${actionId} 得到原回执（未重复执行）`, 'warn');
  }
  await refresh();
  return res;
}

// --- toasts -------------------------------------------------------------

async function closeToast(eventId) {
  const res = await api.closeToast(eventId);
  await refresh();
  return res;
}

function openFromToast(eventId) {
  const el = els.groups.querySelector(`[data-event-id="${CSS.escape(eventId)}"]`);
  if (el) el.scrollIntoView({block: 'center'});
}

// --- control panel ------------------------------------------------------

function bindControls() {
  document.getElementById('advance').addEventListener('click', async () => {
    const ms = Number(els.advance.value) || 0;
    await api.clock({advanceMs: ms});
    await refresh();
  });

  document.getElementById('release-late').addEventListener('click', async () => {
    const res = await api.releaseLate();
    await refresh();
    if (res.released?.released) {
      flashNotice(els.groups, `已释放 ${res.released.released} 个迟到事件（其中 ${res.released.releasedExpired} 个已过期，仅进入历史）`, 'warn');
    }
  });

  document.getElementById('emit-one').addEventListener('click', () =>
    emitFromScript([Number(els.emitIndex.value)]));
  document.getElementById('emit-all').addEventListener('click', () =>
    emitFromScript(null));

  els.refresh.addEventListener('click', refresh);
  els.resetBtn.addEventListener('click', async () => {
    // clear UI-held undo tokens first: reset wipes server state, and a stale
    // token could otherwise target members from a previous scenario
    state.clears = [];
    state.expanded = {};
    await api.reset();
    await refresh();
  });
}

async function emitFromScript(indexes) {
  const late = els.emitLate.checked;
  const script = await api.scriptEvents({indexes, late});
  const res = await api.ingest({events: script.events, late: script.late || late});
  await refresh();
  return res;
}

// Exposed only for the deterministic browser demo; product behaviour is the
// same functions the buttons use.
window.__notifyCenter = {
  refresh, markRead, clearMembers, restoreBatch, performAction, closeToast,
  emitFromScript, visibleMembers,
  getState: () => state
};

bind();
bindControls();
refresh();
setInterval(refresh, 2500);
