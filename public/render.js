// Rendering helpers. Pure DOM building; no state mutation beyond the
// caller-provided `seen` map, which records exactly which member ids the
// current DOM shows for each group.

function esc(s) {
  return String(s).replace(/[&<>"']/g, ch => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39'}[ch]));
}

const KIND_LABEL = {persistent: '持久通知', toast: '短暂提示'};

export function fmtT(view, ms) {
  if (!Number.isFinite(ms)) return '—';
  return `T+${ms - view.clockBase}ms`;
}

export function renderToasts(view, container, handlers) {
  const toasts = view.toasts || [];
  container.innerHTML = toasts.length
    ? toasts.map(m => `
      <div class="toast" data-toast-id="${esc(m.id)}">
        <div class="body">
          <strong>${esc(m.title)}</strong>
          <span>${KIND_LABEL[m.kind]} · ${esc(m.id)} · 到期 ${fmtT(view, m.expiresAt)}${m.persistent ? ' · 同时有持久通知' : ''}</span>
        </div>
        ${m.persistent ? `<button type="button" data-toast-open="${esc(m.id)}">查看</button>` : ''}
        <button type="button" data-toast-close="${esc(m.id)}">关闭提示</button>
      </div>`).join('')
    : '';
  container.querySelectorAll('[data-toast-close]').forEach(b =>
    b.addEventListener('click', () => handlers.close(b.dataset.toastClose)));
  container.querySelectorAll('[data-toast-open]').forEach(b =>
    b.addEventListener('click', () => handlers.open(b.dataset.toastOpen)));
}

// Recent clears, newest first. Each entry carries only the server-issued
// opaque token plus display info; nothing reconstructs the member list
// client-side.
export function renderClears(view, container, clears, handlers) {
  if (!clears.length) { container.hidden = true; container.innerHTML = ''; return; }
  container.hidden = false;
  container.innerHTML = `
    <span>可撤销的清除批次（仅恢复当时清掉且尚未过期的成员）：</span>
    ${clears.map(x => `
      <button type="button" data-restore-clear="${esc(x.token)}">
        ${esc(x.groupId || '批次')} · ${x.count} 条 · T+${x.clearedAt - view.clockBase}ms
      </button>`).join('')}
    <button type="button" data-clear-dismiss>忽略</button>`;
  container.querySelectorAll('[data-restore-clear]').forEach(b =>
    b.addEventListener('click', () => handlers.restore(b.dataset.restoreClear)));
  container.querySelector('[data-clear-dismiss]')?.addEventListener('click', handlers.dismiss);
}

export function renderState(view, container, handlers, seen, ui = {}) {
  const expanded = ui.expanded || {};
  for (const key of Object.keys(expanded)) {
    if (!view.groups.some(g => g.id === key)) delete expanded[key];
  }
  seen.clear();
  const html = [];
  for (const g of view.groups) {
    const ids = g.members.map(m => m.id);
    seen.set(g.id, ids);
    const open = expanded[g.id] !== false;
    html.push(`
      <div class="group" data-group-id="${esc(g.id)}">
        <div class="group-head">
          <button type="button" class="expander" data-expand-group="${esc(g.id)}" aria-expanded="${open}">${open ? '▾' : '▸'}</button>
          <h3>${esc(g.reasonId)} <span class="badge">${esc(g.docId)}</span></h3>
          <span class="badge" data-count>${ids.length} 条 · 版本 ${g.version}</span>
          <button type="button" data-read-group="${esc(g.id)}">已读本组（${ids.length} 条）</button>
          <button type="button" data-clear-group="${esc(g.id)}">清除本组（${ids.length} 条）</button>
        </div>
        <ul class="members" ${open ? '' : 'hidden'}>
          ${g.members.map(m => renderMember(view, m, handlers, true)).join('')}
        </ul>
      </div>`);
  }

  if (view.history.length) {
    html.push(`
      <div class="group history">
        <div class="group-head"><h3>历史说明</h3>
          <span class="badge">${view.history.length} 条 · 仅说明，不可操作</span></div>
        <div class="history-items">
          ${view.history.map(m => `
            <div class="history-item" data-event-id="${esc(m.id)}" data-history="1">
              <strong>${esc(m.title)}</strong> · ${esc(m.id)} · ${esc(m.docId)}/${esc(m.reasonId)}
              · ${m.expired ? '已过期' : '已清除'}${m.cleared ? `（清除于 ${fmtT(view, m.clearedAt)}）` : ''}
              · 到期 ${fmtT(view, m.expiresAt)}
              ${m.actionStatus === 'confirmed' ? ' · 动作已确认' : ''}
            </div>`).join('')}
        </div>
      </div>`);
  }

  container.innerHTML = html.length ? html.join('') : '<div class="empty">暂无通知。用右侧面板从随包脚本发射事件。</div>';

  container.querySelectorAll('[data-read-group]').forEach(b =>
    b.addEventListener('click', () => handlers.onRead(b.dataset.readGroup)));
  container.querySelectorAll('[data-clear-group]').forEach(b =>
    b.addEventListener('click', () => handlers.onClear(b.dataset.clearGroup)));
  container.querySelectorAll('[data-read-member]').forEach(b =>
    b.addEventListener('click', () => handlers.onReadMember(b.dataset.group, b.dataset.readMember)));
  container.querySelectorAll('[data-clear-member]').forEach(b =>
    b.addEventListener('click', () => handlers.onClearMember(b.dataset.group, b.dataset.clearMember)));
  container.querySelectorAll('[data-action-member]').forEach(b =>
    b.addEventListener('click', () => handlers.onAction(b.dataset.actionMember, Number(b.dataset.version))));
  container.querySelectorAll('[data-expand-group]').forEach(b =>
    b.addEventListener('click', () => handlers.onToggleExpand(b.dataset.expandGroup)));
}

function renderMember(view, m, handlers, detailed) {
  const statuses = [];
  if (m.read) statuses.push('<span class="status read">已读</span>');
  if (m.kind === 'toast' && m.toastClosed) statuses.push('<span class="status late">提示已关闭</span>');
  if (m.actionStatus === 'confirmed') statuses.push('<span class="status done">动作已确认</span>');

  const confirmed = m.actionStatus === 'confirmed';
  const actionDisabled = m.expired || confirmed;
  const actionLabel = m.expired ? '已过期，不可执行' : confirmed ? '动作已执行' : '执行动作';
  const actionTitle = m.expired ? '事件已过期，不可执行动作' : confirmed ? '该事件的动作已确认，不会再次执行' : '校验版本与有效期后执行';
  return `
    <li class="member" data-event-id="${esc(m.id)}" data-member-version="${m.version}">
      <div class="meta">
        <strong>${esc(m.title)} ${statuses.join(' ')}</strong>
        <div class="detail">${esc(m.detail)}</div>
        ${detailed ? `
          <div class="source">事件 ${esc(m.id)} · ${KIND_LABEL[m.kind]} · 来源 ${esc(m.source)} · 版本 ${m.version}</div>
          <div class="source">创建 ${fmtT(view, m.createdAt)} · 到期 ${fmtT(view, m.expiresAt)} · ${m.expired ? '已过期（保留说明，不能执行）' : '有效'}</div>` : ''}
      </div>
      <div class="actions">
        <button type="button" data-read-member="${esc(m.id)}" data-group="${esc(m.groupId)}">已读</button>
        <button type="button" data-clear-member="${esc(m.id)}" data-group="${esc(m.groupId)}">清除</button>
        <button type="button" ${actionDisabled ? 'disabled' : ''} data-action-member="${esc(m.id)}" data-version="${m.version}" title="${actionTitle}">${actionLabel}</button>
        ${m.actionStatus === 'confirmed' ? `<span class="status done" data-receipt="${esc(m.id)}">回执版本 ${esc(String(m.actionVersion))}</span>` : ''}
      </div>
    </li>`;
}

export function flashNotice(container, message, kind = 'warn') {
  const div = document.createElement('div');
  div.className = 'toast';
  div.dataset.notice = kind;
  div.style.borderColor = kind === 'danger' ? 'var(--danger)' : 'var(--warn)';
  div.innerHTML = `<div class="body"><strong>${esc(message)}</strong></div>`;
  container.prepend(div);
  setTimeout(() => div.remove(), 5000);
}
