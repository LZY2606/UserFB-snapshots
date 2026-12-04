'use strict';

// ---------- small helpers ----------
const $ = (sel) => document.querySelector(sel);
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

async function api(method, path, body) {
  const res = await fetch(path, {
    method,
    headers: body ? { 'Content-Type': 'application/json' } : undefined,
    body: body ? JSON.stringify(body) : undefined,
  });
  const payload = await res.json();
  if (!payload.ok) throw new Error(payload.error || ('HTTP ' + res.status));
  return payload.data;
}

function setStatus(el, msg, isErr) {
  el.textContent = msg || '';
  el.className = 'status' + (isErr ? ' err' : msg ? ' ok' : '');
}

// ---------- tabs ----------
document.querySelectorAll('.tab').forEach((tab) => {
  tab.addEventListener('click', () => {
    document.querySelectorAll('.tab').forEach((t) => t.classList.remove('active'));
    document.querySelectorAll('.tabpanel').forEach((p) => p.classList.remove('active'));
    tab.classList.add('active');
    $('#tab-' + tab.dataset.tab).classList.add('active');
    if (tab.dataset.tab === 'collector') loadCollector();
    if (tab.dataset.tab === 'player') refreshSessionLists();
  });
});

// =====================================================================
// Designer
// =====================================================================
let draft = null;          // prototype being edited
let prototypes = [];

async function loadPrototypes() {
  prototypes = await api('GET', '/api/prototypes');
  fillProtoSelect($('#designer-select'), prototypes);
  fillProtoSelect($('#player-proto'), prototypes);
}

function fillProtoSelect(sel, list) {
  const keep = sel.value;
  sel.innerHTML = list.map((p) => `<option value="${esc(p.id)}">${esc(p.name)} (${esc(p.id)})</option>`).join('');
  if (keep && list.some((p) => p.id === keep)) sel.value = keep;
}

function blankPrototype() {
  const id = 'proto-' + Math.random().toString(36).slice(2, 8);
  return {
    id,
    name: '未命名原型',
    start_page: 'page1',
    variables: [{ name: 'x', type: 'int', default: { type: 'int', int: 0 } }],
    pages: [{
      id: 'page1', title: '页面 1', body: '',
      buttons: [{ id: 'b1', label: '下一步', actions: [{ kind: 'set', var: 'x', expr: 'x+1' }] }],
    }],
  };
}

function openDraft(p) {
  draft = JSON.parse(JSON.stringify(p));
  renderDesigner();
}

$('#btn-new-proto').addEventListener('click', () => openDraft(blankPrototype()));
$('#btn-seed').addEventListener('click', async () => {
  try {
    const p = await api('POST', '/api/seed');
    await loadPrototypes();
    $('#designer-select').value = p.id;
    openDraft(p);
    setStatus($('#designer-status'), '示例已载入', false);
  } catch (e) { setStatus($('#designer-status'), e.message, true); }
});

$('#designer-select').addEventListener('change', async () => {
  const p = prototypes.find((x) => x.id === $('#designer-select').value);
  if (p) openDraft(await api('GET', '/api/prototypes/' + encodeURIComponent(p.id)));
});

$('#btn-save-proto').addEventListener('click', async () => {
  if (!draft) return;
  try {
    const saved = await api('POST', '/api/prototypes', draft);
    await loadPrototypes();
    $('#designer-select').value = saved.id;
    openDraft(saved);
    setStatus($('#designer-status'), '已保存 ' + new Date().toLocaleTimeString(), false);
  } catch (e) { setStatus($('#designer-status'), e.message, true); }
});

$('#btn-delete-proto').addEventListener('click', async () => {
  if (!draft || !confirm('删除原型 ' + draft.id + ' ？')) return;
  try {
    await api('DELETE', '/api/prototypes/' + encodeURIComponent(draft.id));
    draft = null;
    await loadPrototypes();
    renderDesigner();
    setStatus($('#designer-status'), '已删除', false);
  } catch (e) { setStatus($('#designer-status'), e.message, true); }
});

function renderDesigner() {
  const root = $('#pages-editor');
  if (!draft) {
    $('#proto-id').value = ''; $('#proto-name').value = '';
    $('#proto-start').innerHTML = '';
    $('#var-table').querySelector('tbody').innerHTML = '';
    root.innerHTML = '<p class="empty">请新建或选择一个原型开始编排。</p>';
    return;
  }
  $('#proto-id').value = draft.id;
  $('#proto-name').value = draft.name;
  $('#proto-start').innerHTML = draft.pages
    .map((pg) => `<option value="${esc(pg.id)}" ${pg.id === draft.start_page ? 'selected' : ''}>${esc(pg.id)}</option>`).join('');

  // variables
  $('#var-table').querySelector('tbody').innerHTML = draft.variables.map((v, i) => `
    <tr>
      <td><input type="text" data-var="name" data-i="${i}" value="${esc(v.name)}"></td>
      <td><select data-var="type" data-i="${i}">
        <option value="int" ${v.type === 'int' ? 'selected' : ''}>int</option>
        <option value="bool" ${v.type === 'bool' ? 'selected' : ''}>bool</option>
      </select></td>
      <td><input type="text" data-var="default" data-i="${i}" value="${v.type === 'bool' ? String(v.default.bool) : String(v.default.int)}"></td>
      <td><button class="btn small" data-del-var="${i}">删</button></td>
    </tr>`).join('');

  // pages
  root.innerHTML = draft.pages.map((pg, pi) => `
    <div class="page-box">
      <div class="ph">
        <strong>页面</strong>
        <input type="text" data-page="id" data-pi="${pi}" value="${esc(pg.id)}" placeholder="页面 ID">
        <input type="text" data-page="title" data-pi="${pi}" value="${esc(pg.title)}" placeholder="标题">
        <button class="btn small" data-del-page="${pi}">删除页面</button>
      </div>
      <input type="text" data-page="body" data-pi="${pi}" value="${esc(pg.body)}" placeholder="页面说明文字" style="width:100%;margin-bottom:8px">
      ${pg.buttons.map((b, bi) => renderButton(pg, b, pi, bi)).join('')}
      <button class="btn small" data-add-btn="${pi}">+ 添加按钮</button>
    </div>`).join('');
}

function renderButton(pg, b, pi, bi) {
  return `
    <div class="button-block">
      <div class="bh">
        <input type="text" style="max-width:160px" data-btn="id" data-pi="${pi}" data-bi="${bi}" value="${esc(b.id)}" placeholder="按钮 ID">
        <input type="text" data-btn="label" data-pi="${pi}" data-bi="${bi}" value="${esc(b.label)}" placeholder="按钮文案">
        <button class="btn small" data-del-btn="${pi}-${bi}">删除按钮</button>
      </div>
      ${b.actions.map((a, ai) => renderAction(a, pi, bi, ai)).join('')}
      <button class="btn small" data-add-action="${pi}-${bi}">+ 添加动作</button>
    </div>`;
}

function renderAction(a, pi, bi, ai) {
  const varOpts = draft.variables.map((v) =>
    `<option value="${esc(v.name)}" ${a.var === v.name ? 'selected' : ''}>${esc(v.name)}</option>`).join('');
  const pageOpts = draft.pages.map((pg) =>
    `<option value="${esc(pg.id)}" ${a.target === pg.id ? 'selected' : ''}>${esc(pg.id)}</option>`).join('');
  const fields = {
    set: `<select data-act="var" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}">${varOpts}</select>
          <input type="text" data-act="expr" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" value="${esc(a.expr)}" placeholder="表达式，如 x+1 / true">
          <span></span>`,
    jump: `<select data-act="target" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}">${pageOpts}</select>
           <input type="text" data-act="guard" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" value="${esc(a.guard || '')}" placeholder="条件（可空），如 power==true">
           <span></span>`,
    request: `<input type="text" data-act="request" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" value="${esc(a.request || '')}" placeholder="模拟请求类型，如 device.connect">
              <span></span><span></span>`,
  };
  return `
    <div class="action-row">
      <select data-act="kind" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}">
        <option value="set" ${a.kind === 'set' ? 'selected' : ''}>set 赋值</option>
        <option value="jump" ${a.kind === 'jump' ? 'selected' : ''}>jump 跳转</option>
        <option value="request" ${a.kind === 'request' ? 'selected' : ''}>request 请求</option>
      </select>
      ${fields[a.kind] || fields.set}
      <button class="btn small" data-del-action="${pi}-${bi}-${ai}">×</button>
    </div>`;
}

// delegated change/input handling for the whole designer
$('#tab-designer').addEventListener('input', (ev) => {
  if (!draft) return;
  const t = ev.target;
  const i = t.dataset.i;
  if (t.dataset.var) {
    const v = draft.variables[i];
    if (t.dataset.var === 'name') v.name = t.value;
    if (t.dataset.var === 'default') {
      if (v.type === 'bool') v.default = { type: 'bool', bool: t.value === 'true' };
      else v.default = { type: 'int', int: parseInt(t.value, 10) || 0 };
    }
    return;
  }
  const pi = +t.dataset.pi, bi = +t.dataset.bi, ai = +t.dataset.ai;
  if (t.dataset.page) { draft.pages[pi][t.dataset.page] = t.value; return; }
  if (t.dataset.btn) { draft.pages[pi].buttons[bi][t.dataset.btn] = t.value; return; }
  if (t.dataset.act && t.dataset.act !== 'kind') {
    const a = draft.pages[pi].buttons[bi].actions[ai];
    a[t.dataset.act] = t.value;
  }
});

$('#tab-designer').addEventListener('change', (ev) => {
  if (!draft) return;
  const t = ev.target;
  if (t.dataset.var === 'type') {
    const v = draft.variables[+t.dataset.i];
    v.type = t.value;
    v.default = t.value === 'bool' ? { type: 'bool', bool: false } : { type: 'int', int: 0 };
    renderDesigner();
    return;
  }
  if (t.dataset.act === 'kind') {
    const { pi, bi, ai } = t.dataset;
    const a = draft.pages[+pi].buttons[+bi].actions[+ai];
    const fresh = { set: { kind: 'set', var: draft.variables[0]?.name || '', expr: '0' },
      jump: { kind: 'jump', target: draft.pages[0]?.id || '', guard: '' },
      request: { kind: 'request', request: 'device.request' } }[t.value];
    draft.pages[+pi].buttons[+bi].actions[+ai] = fresh;
    renderDesigner();
  }
});

$('#tab-designer').addEventListener('click', (ev) => {
  if (!draft) return;
  const t = ev.target;
  if (t.id === 'proto-start') return;
  if (t.dataset.delVar !== undefined) { draft.variables.splice(+t.dataset.delVar, 1); renderDesigner(); return; }
  if (t.dataset.delPage !== undefined) { draft.pages.splice(+t.dataset.delPage, 1); renderDesigner(); return; }
  if (t.dataset.addBtn !== undefined) {
    draft.pages[+t.dataset.addBtn].buttons.push(
      { id: 'b' + (draft.pages[+t.dataset.addBtn].buttons.length + 1) + '_' + Date.now().toString(36).slice(-3),
        label: '新按钮', actions: [{ kind: 'jump', target: draft.pages[0].id, guard: '' }] });
    renderDesigner(); return;
  }
  if (t.dataset.delBtn) {
    const [pi, bi] = t.dataset.delBtn.split('-').map(Number);
    draft.pages[pi].buttons.splice(bi, 1); renderDesigner(); return;
  }
  if (t.dataset.addAction) {
    const [pi, bi] = t.dataset.addAction.split('-').map(Number);
    draft.pages[pi].buttons[bi].actions.push({ kind: 'set', var: draft.variables[0]?.name || '', expr: '0' });
    renderDesigner(); return;
  }
  if (t.dataset.delAction) {
    const [pi, bi, ai] = t.dataset.delAction.split('-').map(Number);
    draft.pages[pi].buttons[bi].actions.splice(ai, 1); renderDesigner(); return;
  }
});

$('#proto-id').addEventListener('change', (e) => { if (draft) draft.id = e.target.value; });
$('#proto-name').addEventListener('input', (e) => { if (draft) draft.name = e.target.value; });
$('#proto-start').addEventListener('change', (e) => { if (draft) draft.start_page = e.target.value; });
$('#btn-add-var').addEventListener('click', () => {
  if (!draft) return;
  draft.variables.push({ name: 'v' + (draft.variables.length + 1), type: 'int', default: { type: 'int', int: 0 } });
  renderDesigner();
});
$('#btn-add-page').addEventListener('click', () => {
  if (!draft) return;
  const id = 'page' + (draft.pages.length + 1);
  draft.pages.push({ id, title: '新页面', body: '', buttons: [] });
  renderDesigner();
});

// =====================================================================
// Player
// =====================================================================
let currentSessionId = null;
let currentView = null;

async function refreshSessionLists() {
  await loadPrototypes();
  const sessions = await api('GET', '/api/sessions');
  const sel = $('#player-session');
  sel.innerHTML = sessions.length
    ? sessions.map((s) => `<option value="${esc(s.id)}">${esc(s.id)} · ${esc(s.prototype_id)}</option>`).join('')
    : '<option value="">（暂无播放）</option>';
  if (currentSessionId && sessions.some((s) => s.id === currentSessionId)) sel.value = currentSessionId;
}

$('#btn-start-session').addEventListener('click', async () => {
  const prototypeID = $('#player-proto').value;
  if (!prototypeID) return;
  try {
    const sess = await api('POST', '/api/sessions', { prototype_id: prototypeID });
    currentSessionId = sess.id;
    await refreshSessionLists();
    $('#player-session').value = currentSessionId;
    await renderPlayer();
    setStatus($('#player-status'), '新播放已开始', false);
  } catch (e) { setStatus($('#player-status'), e.message, true); }
});

$('#btn-open-session').addEventListener('click', async () => {
  currentSessionId = $('#player-session').value || null;
  if (currentSessionId) await renderPlayer();
});

async function renderPlayer() {
  if (!currentSessionId) return;
  currentView = await api('GET', '/api/sessions/' + encodeURIComponent(currentSessionId));
  const { prototype, page, vars, tree, requests, session } = currentView;

  $('#page-title').textContent = page ? `${page.title}（页面 ${page.id}）` : '页面丢失';
  $('#page-body').textContent = page ? page.body : '';
  $('#page-buttons').innerHTML = (page?.buttons || []).map((b) =>
    `<button class="big-btn" data-press="${esc(b.id)}">${esc(b.label)}</button>`).join('')
    || '<span class="empty">本页没有按钮</span>';

  $('#vars-view').querySelector('tbody').innerHTML = Object.entries(vars)
    .sort((a, b) => a[0].localeCompare(b[0]))
    .map(([name, v]) => `<tr><td>${esc(name)}</td><td>${esc(v.type)}</td><td>${esc(v.type === 'bool' ? String(v.bool) : String(v.int))}</td></tr>`)
    .join('');

  // history tree
  const cur = tree.find((n) => n.current);
  const viewingHistory = cur && cur.has_children;
  const banner = $('#player-banner');
  if (viewingHistory) {
    banner.classList.remove('hidden');
    banner.textContent = '你正在查看历史步骤。此时点击页面按钮不会重放旧请求，而是从该步骤生成一条新分支；旧分支的后续状态不会混入新分支。';
  } else {
    banner.classList.add('hidden');
  }
  $('#history-tree').innerHTML = tree.map((n) => {
    const label = n.depth === 0 ? '起点' : `步骤 ${n.depth} · ${n.button_label || n.page_id}`;
    const badges = [
      n.current ? '<span class="badge cur">当前</span>' : '',
      !n.on_active ? '<span class="badge branch">旧分支</span>' : '',
    ].join('');
    return `<div class="tree-node ${n.current ? 'current' : ''} ${n.on_active ? '' : 'offbranch'}" data-rewind="${esc(n.id)}">
      <span class="depth">${'　'.repeat(n.depth)}#${n.depth}</span>
      <span class="label">${esc(label)} → ${esc(n.page_id)}</span>
      ${badges}
    </div>`;
  }).join('');

  // session requests
  const pend = requests.filter((r) => !r.confirmed);
  const conf = requests.filter((r) => r.confirmed);
  $('#session-requests').innerHTML = `
    <p class="pending-head" style="margin:4px 0">未确认 ${pend.length}</p>
    ${pend.map(renderReq).join('') || '<p class="empty">无</p>'}
    <p class="confirmed-head" style="margin:10px 0 4px">已确认 ${conf.length}</p>
    ${conf.map(renderReq).join('') || '<p class="empty">无</p>'}`;
}

function renderReq(r) {
  return `<div class="req-item ${r.confirmed ? '' : 'pending'}">
    <div class="rid">${esc(r.id)}</div>
    <div class="meta">类型 ${esc(r.type)} · 触发于 ${esc(r.fired_at)}</div>
    <span class="badge ${r.confirmed ? 'confirmed' : 'pending'}">${r.confirmed ? '已确认 ' + esc(r.confirmed_at || '') : '未确认'}</span>
    ${r.confirmed ? '' : `<button class="btn small" data-confirm="${esc(r.id)}">确认</button>`}
  </div>`;
}

$('#page-buttons').addEventListener('click', async (ev) => {
  const b = ev.target.dataset.press;
  if (!b || !currentSessionId) return;
  try {
    await api('POST', `/api/sessions/${encodeURIComponent(currentSessionId)}/press`, { button_id: b });
    await renderPlayer();
    setStatus($('#player-status'), '动作已执行', false);
  } catch (e) { setStatus($('#player-status'), e.message, true); }
});

$('#history-tree').addEventListener('click', async (ev) => {
  const nodeID = ev.target.closest('[data-rewind]')?.dataset.rewind;
  if (!nodeID || !currentSessionId) return;
  try {
    await api('POST', `/api/sessions/${encodeURIComponent(currentSessionId)}/rewind`, { node_id: nodeID });
    await renderPlayer();
    setStatus($('#player-status'), '已回退（仅移动查看位置，不重发请求）', false);
  } catch (e) { setStatus($('#player-status'), e.message, true); }
});

$('#session-requests').addEventListener('click', async (ev) => {
  const id = ev.target.dataset.confirm;
  if (!id) return;
  try {
    await api('POST', '/api/requests/' + encodeURIComponent(id) + '/confirm');
    await renderPlayer();
  } catch (e) { setStatus($('#player-status'), e.message, true); }
});

// =====================================================================
// Collector
// =====================================================================
async function loadCollector() {
  const data = await api('GET', '/api/requests');
  $('#pending-list').innerHTML = data.pending.length
    ? data.pending.map(renderReq).join('') : '<p class="empty">没有未确认请求</p>';
  $('#confirmed-list').innerHTML = data.all.filter((r) => r.confirmed).length
    ? data.all.filter((r) => r.confirmed).map(renderReq).join('') : '<p class="empty">没有已确认请求</p>';
}
$('#btn-refresh-collector').addEventListener('click', loadCollector);
$('#tab-collector').addEventListener('click', async (ev) => {
  const id = ev.target.dataset.confirm;
  if (!id) return;
  await api('POST', '/api/requests/' + encodeURIComponent(id) + '/confirm');
  await loadCollector();
  if (currentSessionId) await renderPlayer();
});

// boot
(async function init() {
  await loadPrototypes();
  if (prototypes.length) {
    $('#designer-select').value = prototypes[0].id;
    openDraft(await api('GET', '/api/prototypes/' + encodeURIComponent(prototypes[0].id)));
  } else {
    renderDesigner();
  }
  await refreshSessionLists();
})();
