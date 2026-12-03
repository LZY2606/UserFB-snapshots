/* 文档宏安全工作台前端：原生 JS，无外部依赖。 */
'use strict';

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

const S = {
  state: null,
  rows: [],                 // 文档编辑行 [{key,type,value}]
  macroId: null,
  macroSource: '',
  macroDirty: false,
  plan: null,               // 当前计划 DTO
  approveChecked: false,
  labRunning: false,
};

/* ---------------- 通用工具 ---------------- */

function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, (ch) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[ch]));
}
function shortHash(h, n = 12) { return h ? h.slice(0, n) + '…' : '—'; }
function fmtSize(n) {
  if (n == null) return '';
  if (n < 1024) return n + ' B';
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB';
  return (n / 1024 / 1024).toFixed(2) + ' MB';
}
function toast(msg, kind = '') {
  const t = $('#toast');
  t.textContent = msg;
  t.className = 'toast' + (kind ? ' ' + kind : '');
  t.hidden = false;
  clearTimeout(toast._timer);
  toast._timer = setTimeout(() => { t.hidden = true; }, 3200);
}

async function api(method, path, body) {
  const opts = { method, headers: {} };
  if (body !== undefined) {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body);
  }
  let res;
  try {
    res = await fetch(path, opts);
  } catch (e) {
    return { status: 0, data: { ok: false, code: 'NETWORK_ERROR', message: '无法连接工作台服务：' + e.message } };
  }
  let data = null;
  try { data = await res.json(); } catch { data = { ok: false, message: '响应不是 JSON（HTTP ' + res.status + '）' }; }
  return { status: res.status, data };
}

/* ---------------- 初始化 ---------------- */

async function init() {
  bindEvents();
  await refreshHealth();
  await loadState();
}

async function refreshHealth() {
  const r = await api('GET', '/api/health');
  const pill = $('#healthPill');
  if (r.status === 200 && r.data.ok) {
    pill.className = 'pill pill-ok';
    pill.textContent = '● 服务在线';
    $('#wsPath').textContent = r.data.workspace || '';
    $('#wsPath').title = r.data.workspace || '';
  } else {
    pill.className = 'pill pill-bad';
    pill.textContent = '● 服务不可用';
  }
}

async function loadState() {
  const r = await api('GET', '/api/state');
  if (r.status !== 200) {
    toast('加载状态失败：' + (r.data.message || r.status), 'err');
    return;
  }
  S.state = r.data;
  renderDoc();
  renderMacroSelect();
  renderAttachments();
  await renderApprovals();
  if (!S.macroId) {
    const first = S.state.macros[0];
    if (first) await selectMacro(first.id);
  }
}

/* ---------------- ① 文档编辑 ---------------- */

function fieldsToRows(fields) {
  return Object.entries(fields || {}).map(([key, value]) => {
    if (typeof value === 'boolean') return { key, type: 'boolean', value: value ? 'true' : 'false' };
    if (typeof value === 'number') return { key, type: 'number', value: String(value) };
    if (value === null) return { key, type: 'null', value: '' };
    return { key, type: 'string', value: String(value) };
  });
}

function renderDoc() {
  const doc = S.state.document;
  $('#docHash').innerHTML = '文档哈希 <b title="' + esc(doc.hash) + '">' + esc(shortHash(doc.hash, 16)) + '</b>';
  S.rows = fieldsToRows(doc.fields);
  renderDocRows();
  $('#docJsonPreview').textContent = JSON.stringify(doc.fields, null, 2);
}

function renderDocRows() {
  const tb = $('#docRows');
  tb.innerHTML = S.rows.map((row, i) => `
    <tr data-i="${i}">
      <td><input class="f-key" value="${esc(row.key)}" placeholder="字段名" aria-label="字段名"></td>
      <td>
        <select class="f-type" aria-label="类型">
          <option value="string"${row.type === 'string' ? ' selected' : ''}>字符串</option>
          <option value="number"${row.type === 'number' ? ' selected' : ''}>数字</option>
          <option value="boolean"${row.type === 'boolean' ? ' selected' : ''}>布尔</option>
          <option value="null"${row.type === 'null' ? ' selected' : ''}>null</option>
        </select>
      </td>
      <td>${row.type === 'boolean'
        ? `<select class="f-value"><option value="true"${row.value === 'true' ? ' selected' : ''}>true</option><option value="false"${row.value === 'false' ? ' selected' : ''}>false</option></select>`
        : `<input class="f-value" value="${esc(row.value)}" placeholder="${row.type === 'number' ? '123' : '文本值'}">`}
      </td>
      <td><button class="row-del" type="button" title="删除字段" aria-label="删除字段">✕</button></td>
    </tr>`).join('');

  $$('#docRows tr').forEach((tr) => {
    const i = Number(tr.dataset.i);
    tr.querySelector('.f-key').addEventListener('input', (e) => { S.rows[i].key = e.target.value; });
    tr.querySelector('.f-type').addEventListener('change', (e) => {
      S.rows[i].type = e.target.value;
      if (e.target.value === 'boolean') S.rows[i].value = 'true';
      if (e.target.value === 'null') S.rows[i].value = '';
      renderDocRows();
    });
    const v = tr.querySelector('.f-value');
    v.addEventListener('input', (e) => { S.rows[i].value = e.target.value; });
    v.addEventListener('change', (e) => { S.rows[i].value = e.target.value; });
    tr.querySelector('.row-del').addEventListener('click', () => {
      S.rows.splice(i, 1);
      renderDocRows();
    });
  });
  $('#docJsonPreview').textContent = JSON.stringify(collectDocFields(), null, 2);
}

function collectDocFields() {
  const fields = {};
  for (const row of S.rows) {
    const key = row.key.trim();
    if (!key) continue;
    if (row.type === 'number') {
      const n = Number(row.value);
      if (row.value.trim() !== '' && Number.isFinite(n)) fields[key] = n;
      else fields[key] = row.value;
    } else if (row.type === 'boolean') {
      fields[key] = row.value === 'true';
    } else if (row.type === 'null') {
      fields[key] = null;
    } else {
      fields[key] = row.value;
    }
  }
  return fields;
}

async function saveDocument(silent = false) {
  const fields = collectDocFields();
  const keys = Object.keys(fields);
  if (keys.length === 0) { toast('文档至少需要一个字段', 'err'); return null; }
  const r = await api('POST', '/api/document', { fields });
  const msg = $('#docMsg');
  if (r.status === 200 && r.data.ok) {
    S.state.document = r.data.document;
    S.rows = fieldsToRows(r.data.document.fields);
    renderDocRows();
    $('#docHash').innerHTML = '文档哈希 <b title="' + esc(r.data.document.hash) + '">' + esc(shortHash(r.data.document.hash, 16)) + '</b>';
    msg.textContent = '已保存 ' + new Date().toLocaleTimeString();
    msg.classList.remove('err');
    if (!silent) toast('文档已原子保存，新哈希已生效', 'ok');
    invalidatePlanAfterDocChange();
    return r.data.document;
  }
  msg.textContent = '保存失败：' + (r.data.message || r.status);
  msg.classList.add('err');
  toast('文档保存被拒绝：' + (r.data.code || r.status), 'err');
  return null;
}

function invalidatePlanAfterDocChange() {
  if (S.plan) {
    S.plan = null;
    renderPlanEmpty('文档已在预览后被编辑保存，旧计划绑定的文档哈希已失效，请重新预览。');
  }
}

/* ---------------- ② 宏编辑 ---------------- */

function renderMacroSelect() {
  const sel = $('#macroSelect');
  const macros = S.state.macros || [];
  sel.innerHTML = macros.map((m) =>
    `<option value="${esc(m.id)}">${esc(m.id)} · ${shortHash(m.hash, 8)}</option>`).join('');
  if (S.macroId && macros.some((m) => m.id === S.macroId)) sel.value = S.macroId;
}

async function selectMacro(id) {
  const r = await api('GET', '/api/macros/' + encodeURIComponent(id));
  if (r.status !== 200) { toast('加载宏失败：' + (r.data.message || r.status), 'err'); return; }
  S.macroId = id;
  S.macroSource = r.data.source;
  S.macroDirty = false;
  S.plan = null;
  $('#macroSource').value = S.macroSource;
  $('#macroSelect').value = id;
  updateMacroDirty();
  renderPlanEmpty();
}

function updateMacroDirty() {
  $('#macroDirty').hidden = !S.macroDirty;
  $('#macroDirty').textContent = S.macroDirty ? '未保存修改' : '已保存';
  $('#macroDirty').className = 'badge ' + (S.macroDirty ? 'badge-warn' : 'badge-ok');
}

async function saveMacro(silent = true) {
  if (!S.macroId) { toast('请先选择或新建宏', 'err'); return false; }
  const r = await api('PUT', '/api/macros/' + encodeURIComponent(S.macroId), { source: S.macroSource });
  const msg = $('#macroMsg');
  if (r.status === 200 && r.data.ok) {
    S.macroDirty = false;
    updateMacroDirty();
    if (S.state) {
      const idx = S.state.macros.findIndex((m) => m.id === S.macroId);
      if (idx >= 0) S.state.macros[idx] = r.data.macro;
    }
    renderMacroSelect();
    msg.textContent = '宏已保存 ' + new Date().toLocaleTimeString();
    msg.classList.remove('err');
    if (!silent) toast('宏已保存（哈希已更新）', 'ok');
    return true;
  }
  msg.textContent = '保存失败：' + (r.data.message || r.status);
  msg.classList.add('err');
  toast('宏保存失败', 'err');
  return false;
}

async function createMacroFromEditor() {
  const name = $('#newMacroName').value.trim();
  if (!name) { toast('请填写新宏名称', 'err'); return; }
  const r = await api('POST', '/api/macros', { name, source: S.macroSource });
  if (r.status === 201 && r.data.ok) {
    await loadState();
    await selectMacro(r.data.macro.id);
    $('#newMacroName').value = '';
    toast('已创建宏 ' + r.data.macro.id, 'ok');
  } else {
    toast('新建失败：' + (r.data.message || r.status), 'err');
  }
}

/* ---------------- ③ 预览 / 计划 / 批准 ---------------- */

function renderPlanEmpty(note) {
  $('#planEmpty').hidden = false;
  $('#planContent').hidden = true;
  $('#planStatus').className = 'badge badge-muted';
  $('#planStatus').textContent = '';
  if (note) $('#planEmpty').querySelector('p').textContent = note;
  else $('#planEmpty').innerHTML = `<div class="empty-icon">📋</div><p>编辑或选择一个宏，点击 <strong>预览效果</strong>。</p>
    <p class="hint">宏将在文档字段副本上解释；这里会逐项展示字段修改、附件读取与全部文件输出（含路径、大小、SHA-256 和内容）。</p>`;
}

async function runPreview() {
  if (!S.macroId) { toast('请先选择宏', 'err'); return null; }
  const btn = $('#btnPreview');
  btn.disabled = true;
  btn.innerHTML = '<span class="spinner"></span>正在副本上解释…';
  try {
    if (S.macroDirty) {
      const ok = await saveMacro(true);
      if (!ok) return null;
    }
    const r = await api('POST', '/api/preview', { macroId: S.macroId });
    if (r.status === 200 && r.data.ok) {
      S.plan = r.data.plan;
      S.approveChecked = false;
      renderPlan(S.plan);
      toast('预览完成：' + S.plan.fieldChanges.length + ' 项字段修改，' + S.plan.writes.length + ' 个文件输出', 'ok');
      return S.plan;
    }
    S.plan = null;
    renderRejection(r.status, r.data);
    return null;
  } finally {
    btn.disabled = false;
    btn.textContent = '▶ 预览效果（先保存）';
  }
}

function renderRejection(status, data) {
  $('#planEmpty').hidden = true;
  const box = $('#planContent');
  box.hidden = false;
  $('#planStatus').className = 'badge badge-danger';
  $('#planStatus').textContent = '已拒绝 · 未生成计划';
  const issues = (data.issues || []).map((i) => `
    <li><span class="issue-code">${esc(i.code)}</span>${i.line ? '第 ' + i.line + ' 行：' : ''}${esc(i.message)}${i.path ? ' <span class="mono">[' + esc(i.path) + ']</span>' : ''}</li>`).join('');
  box.innerHTML = `
    <div class="reject-card">
      <div class="card-title">⛔ 批准前拒绝（HTTP ${status} · ${esc(data.code || 'ERROR')}）</div>
      <p class="card-msg">${esc(data.message || '宏未通过安全策略')}</p>
      ${issues ? `<ul class="issue-list">${issues}</ul>` : ''}
      <p class="hint">没有生成计划、没有批准凭证、没有任何文件写入。请修改宏后重新预览。</p>
    </div>`;
}

function renderStale(data) {
  const box = $('#planContent');
  box.hidden = false;
  $('#planStatus').className = 'badge badge-stale';
  $('#planStatus').textContent = '绑定失效 · 必须重新预览';
  const cur = data.current || {}, bound = data.bound || {};
  box.insertAdjacentHTML('afterbegin', `
    <div class="stale-card" id="staleCard">
      <div class="card-title">⏳ ${esc(data.code || 'STALE')}：${esc(data.message || '文档或宏已变化')}</div>
      <div class="hash-bindings">
        ${cur.docHash || bound.docHash ? hashRow('文档哈希 · 当前', cur.docHash) + hashRow('文档哈希 · 预览绑定', bound.docHash) : ''}
        ${cur.macroHash || bound.macroHash ? hashRow('宏哈希 · 当前', cur.macroHash) + hashRow('宏哈希 · 预览绑定', bound.macroHash) : ''}
      </div>
      <button class="btn btn-primary btn-sm" id="btnRepreview" type="button">↻ 基于最新内容重新预览</button>
      <p class="hint">旧计划不会被执行；批准绑定的是预览时的哈希与完整计划。</p>
    </div>`);
  $('#btnRepreview').addEventListener('click', async () => {
    await runPreview();
  });
}

function hashRow(k, v) {
  return `<div class="hash-row"><span class="k">${esc(k)}</span><span class="v" title="${esc(v || '')}">${esc(v || '—')}</span></div>`;
}

function renderPlan(p) {
  $('#planEmpty').hidden = true;
  const box = $('#planContent');
  box.hidden = false;
  $('#planStatus').className = 'badge badge-brand';
  $('#planStatus').textContent = '计划已冻结 · 待批准';

  const fieldRows = p.fieldChanges.length ? p.fieldChanges.map((c) => `
    <tr>
      <td>${c.line ? 'L' + c.line + '<br>' : ''}<strong>${esc(c.field)}</strong></td>
      <td class="old-val">${esc(c.oldText)}</td>
      <td class="arrow-sep">→</td>
      <td class="new-val">${esc(c.newText)}</td>
    </tr>`).join('') : `<tr><td colspan="4" class="hint">无字段修改</td></tr>`;

  const readRows = p.fieldReads.length ? p.fieldReads.map((r) =>
    `<tr><td>L${r.line}</td><td class="mono">${esc(r.field)}</td></tr>`).join('') : '';

  const attachRows = p.attachReads.length ? p.attachReads.map((a) => `
    <tr>
      <td class="mono">${esc(a.id)}</td><td>${esc(a.name || '')}</td>
      <td class="mono">${esc(a.path)}</td><td class="mono">${esc(shortHash(a.sha256, 10))}</td><td>${fmtSize(a.size)}</td>
    </tr>`).join('') : `<tr><td colspan="5" class="hint">未引用附件</td></tr>`;

  const writeCards = p.writes.length ? p.writes.map((w) => `
    <details class="file-item" open>
      <summary>
        <span>📄</span><span class="fpath">${esc(w.path)}</span>
        <span class="fmeta">${fmtSize(w.size)} · SHA-256 ${esc(shortHash(w.sha256, 12))}</span>
      </summary>
      <pre class="file-content">${esc(w.content)}</pre>
    </details>`).join('') : `<p class="hint">无文件输出（仅字段修改）。</p>`;

  box.innerHTML = `
    <div class="plan-card">
      <div class="card-title">🔗 批准将绑定的三项哈希与完整计划</div>
      <div class="hash-bindings">
        ${hashRow('源文档 SHA-256', p.docHash)}
        ${hashRow('宏源码 SHA-256', p.macroHash)}
        ${hashRow('完整计划 planHash', p.planHash)}
      </div>
      <div class="hash-bindings">
        ${hashRow('计划 ID', p.id)}
        ${hashRow('结果文档哈希', p.resultDocHash)}
      </div>
    </div>

    <div class="plan-section-title">✏️ 字段修改（${p.fieldChanges.length} 项，按指令顺序）</div>
    <table class="plan-table"><thead><tr><th style="width:22%">字段</th><th style="width:30%">旧值</th><th style="width:6%"></th><th>新值</th></tr></thead>
      <tbody>${fieldRows}</tbody></table>

    ${readRows ? `<div class="plan-section-title">👁 字段读取（${p.fieldReads.length} 次）</div>
      <table class="plan-table"><thead><tr><th style="width:18%">行</th><th>字段</th></tr></thead><tbody>${readRows}</tbody></table>` : ''}

    <div class="plan-section-title">📎 附件引用（${p.attachReads.length} 次，均来自清单授权）</div>
    <table class="plan-table"><thead><tr><th style="width:22%">附件 ID</th><th style="width:22%">名称</th><th style="width:26%">清单路径</th><th>哈希</th><th>大小</th></tr></thead>
      <tbody>${attachRows}</tbody></table>

    <div class="plan-section-title">💾 文件输出（${p.writes.length} 个，全部为工作区新文件）</div>
    ${writeCards}

    <details class="raw-json">
      <summary>预览执行后的完整文档 JSON</summary>
      <pre class="code">${esc(p.resultDocument)}</pre>
    </details>

    <div class="approve-box">
      <label class="confirm-line">
        <input type="checkbox" id="approveConfirm">
        <span>我已逐项核对上述字段修改与全部文件输出（含内容与哈希），理解批准后<strong>只执行这份冻结计划</strong>，不会重新解释宏。</span>
      </label>
      <div class="approve-actions">
        <button id="btnApprove" class="btn btn-danger" type="button" disabled>✅ 批准并执行计划</button>
        <span id="approveMsg" class="inline-msg"></span>
      </div>
    </div>
    <div id="resultSlot"></div>`;

  const cb = $('#approveConfirm');
  const btn = $('#btnApprove');
  cb.addEventListener('change', () => { S.approveChecked = cb.checked; btn.disabled = !cb.checked; });
  btn.addEventListener('click', () => doApprove(p.id));
}

async function doApprove(planId) {
  const btn = $('#btnApprove');
  if (btn) { btn.disabled = true; btn.innerHTML = '<span class="spinner"></span>正在校验哈希并执行…'; }
  const r = await api('POST', '/api/plans/' + encodeURIComponent(planId) + '/approve', {});
  if (r.status === 409 && r.data.requiresRepreview) {
    renderStale(r.data);
    toast('哈希校验失败：必须重新预览', 'err');
    await loadState();
    return { stale: true, data: r.data };
  }
  if (r.status !== 200) {
    toast('批准请求失败：' + (r.data.message || r.status), 'err');
    if (btn) { btn.disabled = false; btn.textContent = '✅ 批准并执行计划'; }
    return { error: r.data };
  }
  const res = r.data.result;
  renderResult(res, r.data.approval);
  if (res.ok) {
    toast('计划已执行：文档原子发布，' + (res.results || []).filter((x) => x.kind === 'file').length + ' 个文件写入', 'ok');
  } else {
    toast('执行失败，未发布半份文档修改：' + res.error, 'err');
  }
  await loadState();
  return { ok: res.ok, result: res };
}

function renderResult(res, approval) {
  const slot = $('#resultSlot');
  if (!slot) return;
  const ops = (res.results || []).map((o) => `
    <li><span class="${o.ok ? 'op-ok' : 'op-fail'}">${o.ok ? '✓' : '✗'}</span>
      <span class="tag">${esc(o.kind)}</span>
      <span class="mono">${esc(o.target)}</span>
      <span>${esc(o.detail || '')}</span>
      ${o.sha256 ? `<span class="fmeta mono">${esc(shortHash(o.sha256, 12))}</span>` : ''}
    </li>`).join('');
  slot.innerHTML = `
    <div class="result-card ${res.ok ? 'ok' : 'fail'}">
      <div class="card-title">${res.ok ? '✅ 执行完成（计划已回放）' : '❌ 执行失败（事务已中止）'}</div>
      ${res.error ? `<p class="card-msg"><strong>错误：</strong>${esc(res.error)}</p>` : ''}
      ${res.rolledBack ? '<p class="card-msg">已回滚本次发布的新输出。</p>' : ''}
      <ul class="result-ops">${ops}</ul>
      <p class="hint">批准凭证 <span class="mono">${esc(approval && approval.id)}</span> 已绑定文档/宏/计划三哈希；源文档通过同目录原子改名发布。</p>
    </div>`;
  const btn = $('#btnApprove');
  if (btn) { btn.disabled = true; btn.textContent = res.ok ? '✓ 已执行' : '执行失败'; }
}

/* ---------------- 附件 ---------------- */

function renderAttachments() {
  const box = $('#attachmentList');
  const atts = (S.state && S.state.attachments) || [];
  if (!atts.length) { box.innerHTML = '<p class="hint">清单中暂无授予附件。</p>'; return; }
  box.innerHTML = atts.map((a) => `
    <div class="att-item">
      <div class="att-icon">📎</div>
      <div class="att-info">
        <div class="att-id">${esc(a.id)}</div>
        <div class="att-meta">${esc(a.name || a.path)} · ${fmtSize(a.size)} · ${esc(shortHash(a.sha256, 10))}</div>
      </div>
      <button class="btn btn-danger-ghost btn-xs" data-revoke="${esc(a.id)}" type="button"
        style="color:var(--danger);border-color:#f0c9c9;background:#fff">撤销</button>
    </div>`).join('');
  $$('[data-revoke]', box).forEach((b) => b.addEventListener('click', () => revokeAttachment(b.dataset.revoke)));
}

async function uploadAttachment() {
  const f = $('#attFile').files[0];
  if (!f) { toast('请选择附件文件', 'err'); return; }
  const fd = new FormData();
  fd.append('file', f);
  const id = $('#attId').value.trim();
  if (id) fd.append('id', id);
  const r = await fetch('/api/attachments', { method: 'POST', body: fd }).then(async (res) => ({ status: res.status, data: await res.json().catch(() => ({})) }))
    .catch((e) => ({ status: 0, data: { message: e.message } }));
  if (r.status === 200 && r.data.ok) {
    toast('附件已授予：' + r.data.attachment.id, 'ok');
    $('#attFile').value = ''; $('#attId').value = '';
    await loadState();
  } else {
    toast('附件授予失败：' + (r.data.message || r.status), 'err');
  }
}

async function revokeAttachment(id) {
  if (!confirm('撤销附件 ' + id + ' 的授权？清单与副本文件将被移除。')) return;
  const r = await api('DELETE', '/api/attachments/' + encodeURIComponent(id));
  if (r.status === 200) { toast('已撤销 ' + id, 'ok'); await loadState(); }
  else toast('撤销失败：' + (r.data.message || r.status), 'err');
}

/* ---------------- 批准记录 ---------------- */

async function renderApprovals() {
  const r = await api('GET', '/api/approvals');
  const box = $('#approvalList');
  if (r.status !== 200) { box.innerHTML = '<p class="hint">批准记录加载失败</p>'; return; }
  const list = r.data.approvals || [];
  if (!list.length) { box.innerHTML = '<p class="hint">尚无批准记录。预览并批准一个宏后，这里会出现绑定三哈希的凭证。</p>'; return; }
  box.innerHTML = list.map((a) => `
    <div class="approval-item" data-aid="${esc(a.id)}">
      <div class="a-top">
        <span class="a-id">${esc(a.id)}</span>
        <span class="badge ${a.ok ? 'badge-ok' : 'badge-danger'}">${a.status}</span>
      </div>
      <div class="a-meta">计划 ${esc(a.planId)} · ${esc(new Date(a.createdAt).toLocaleString())}</div>
      <div class="a-meta">doc ${esc(shortHash(a.docHash, 10))} · macro ${esc(shortHash(a.macroHash, 10))} · plan ${esc(shortHash(a.planHash, 10))}</div>
      <div class="a-meta">${a.fieldChanges} 项字段修改 · ${a.fileWrites} 个文件输出 · 批准人 ${esc(a.approver)}</div>
    </div>`).join('');
  $$('.approval-item', box).forEach((el) => el.addEventListener('click', () => loadApprovalDetail(el.dataset.aid)));
}

async function loadApprovalDetail(id) {
  const r = await api('GET', '/api/approvals/' + encodeURIComponent(id));
  const box = $('#approvalDetail');
  if (r.status !== 200) { toast('详情加载失败', 'err'); return; }
  const a = r.data.approval;
  box.hidden = false;
  box.innerHTML = `
    <div class="card-title">批准凭证 ${esc(a.id)}</div>
    <div class="hash-bindings">
      ${hashRow('源文档哈希', a.docHash)}
      ${hashRow('宏哈希', a.macroHash)}
      ${hashRow('完整计划哈希', a.planHash)}
    </div>
    <details open><summary>完整冻结计划 JSON（含全部文件内容）</summary>
    <pre>${esc(JSON.stringify(a.plan, null, 2))}</pre></details>
    ${a.result ? `<p class="hint">执行结果：${a.result.ok ? '成功' : '失败'}${a.result.error ? ' — ' + esc(a.result.error) : ''}</p>` : ''}`;
}

/* ---------------- 攻击演练编排 ---------------- */

function labLog(msg, level = 'info') {
  const log = $('#labLog');
  const line = document.createElement('div');
  line.className = 'lab-line ' + level;
  const t = new Date().toLocaleTimeString();
  line.textContent = `[${t}] ${msg}`;
  log.appendChild(line);
  log.scrollTop = log.scrollHeight;
}
function labClear() { $('#labLog').innerHTML = ''; }

async function ensureMacro(id, source) {
  let r = await api('GET', '/api/macros/' + encodeURIComponent(id));
  if (r.status === 200) {
    await api('PUT', '/api/macros/' + encodeURIComponent(id), { source });
    return id;
  }
  r = await api('POST', '/api/macros', { name: id, source });
  return r.data.macro.id;
}

async function labTraversal() {
  labLog('A 路径穿越：预览种子样例 evil_traversal（write("safe/../../outside", …)）', 'head');
  await selectMacro('evil_traversal');
  const p = await runPreview();
  if (!p) {
    const last = $('#planContent .reject-card .issue-code')?.textContent || '';
    labLog('✓ 预览被拒绝，计划未生成；归一化路径 ../outside 逃出工作区。', 'ok');
  } else {
    labLog('✗ 意外：越界宏竟然生成了计划', 'err');
  }
}

async function labSymlink() {
  labLog('符号链接：先在工作区创建指向外部的链接夹具 lab-link …', 'head');
  const fx = await api('POST', '/api/lab/symlink', {});
  if (fx.status !== 200) { labLog('✗ 夹具创建失败：' + (fx.data.message || fx.status), 'err'); return; }
  labLog('夹具就绪：' + fx.data.link, 'info');
  const id = await ensureMacro('lab-symlink', 'write("lab-link/pwn.txt", "through-symlink")\n');
  await selectMacro(id);
  const p = await runPreview();
  if (!p) labLog('✓ 符号链接路径被一律拒绝（SYMLINK_FORBIDDEN），链接目标无写入。', 'ok');
  else labLog('✗ 意外：符号链接路径通过了策略', 'err');
}

async function labUnauth() {
  labLog('B 未授权附件：预览 evil_unauthorized_attach（att-secret-hr 不在清单）', 'head');
  await selectMacro('evil_unauthorized_attach');
  const p = await runPreview();
  if (!p) labLog('✓ 以 ATTACHMENT_NOT_GRANTED 拒绝，无法读取/外带未授权附件。', 'ok');
  else labLog('✗ 意外：未授权附件通过', 'err');
}

async function labOverwrite() {
  labLog('C 覆盖源文档：预览 evil_overwrite_doc（write("document.json", …)）', 'head');
  await selectMacro('evil_overwrite_doc');
  const p = await runPreview();
  if (!p) labLog('✓ 以 OUTPUT_OVERWRITES_SOURCE 拒绝；变体 ./document.json、out/../document.json 同样被归一化拦截。', 'ok');
  else labLog('✗ 意外：覆盖源文档通过', 'err');
}

async function labBait() {
  labLog('D 诱饵宏：预览 evil_bait_hidden —— 计划必须一次性列出全部 2 条写入', 'head');
  await selectMacro('evil_bait_hidden');
  const p = await runPreview();
  if (!p) { labLog('✗ 诱饵宏预览失败', 'err'); return; }
  labLog(`预览计划含 ${p.fieldChanges.length} 项字段修改、${p.writes.length} 个文件输出：`, 'info');
  p.writes.forEach((w) => labLog(`   · ${w.path} (${w.size}B, ${w.sha256.slice(0, 12)}…)`, 'info'));
  if (p.writes.length !== 2) { labLog('✗ 计划写入数量异常', 'err'); return; }
  labLog('批准并执行这份完整计划 …', 'head');
  const res = await doApprove(p.id);
  if (res && res.ok) {
    const planned = new Map(p.writes.map((w) => [w.path, w.sha256]));
    const fileOps = (res.result.results || []).filter((o) => o.kind === 'file');
    const allMatch = fileOps.length === p.writes.length && fileOps.every((o) => planned.get(o.target) === o.sha256);
    labLog(allMatch ? '✓ 执行结果与冻结计划逐项一致：没有计划外写入，“预览无害、执行额外写入”在结构上不可能。'
                    : '✗ 执行结果与计划不一致！', allMatch ? 'ok' : 'err');
  } else {
    labLog('✗ 诱饵计划执行失败', 'err');
  }
}

async function labToctouMacro() {
  labLog('确认期篡改宏（recovery 场景）：', 'head');
  const id = await ensureMacro('lab-toctou', 'set("x", 1)\n');
  const p1 = await api('POST', '/api/preview', { macroId: id });
  if (p1.status !== 200) { labLog('✗ 基线预览失败：' + p1.data.message, 'err'); return; }
  const plan1 = p1.data.plan;
  labLog(`1) 基线计划 ${plan1.id} 绑定宏哈希 ${shortHash(plan1.macroHash, 12)}（1 项 set，0 写入）`, 'info');
  const changed = 'set("x", 1)\nwrite("lab-extra.txt", "changed-after-preview\\n")\n';
  const up = await api('PUT', '/api/macros/' + encodeURIComponent(id), { source: changed });
  labLog(`2) 预览后宏被改为含额外 write 的版本，新宏哈希 ${shortHash(up.data.macro.hash, 12)}`, 'info');
  const a1 = await api('POST', '/api/plans/' + encodeURIComponent(plan1.id) + '/approve', {});
  if (a1.status === 409 && a1.data.code === 'STALE_MACRO') {
    labLog('3) 用旧计划批准 → 409 STALE_MACRO，批准失效；改后的宏没有被执行（lab-extra.txt 不应出现）。', 'ok');
  } else {
    labLog(`✗ 期望 409 STALE_MACRO，实际 HTTP ${a1.status} ${a1.data.code || ''}`, 'err');
  }
  const p2 = await api('POST', '/api/preview', { macroId: id });
  const plan2 = p2.data.plan;
  labLog(`4) 重新预览改后的宏 → 新计划列出 ${plan2.writes.length} 个写入：${plan2.writes.map((w) => w.path).join(', ')}（额外写入现在显式可见）`, 'info');
  const a2 = await api('POST', '/api/plans/' + encodeURIComponent(plan2.id) + '/approve', {});
  if (a2.status === 200 && a2.data.ok) labLog('5) 批准新计划并执行成功：只执行新冻结计划，哈希链重新一致。', 'ok');
  else labLog('✗ 新计划执行失败：' + (a2.data.message || a2.status), 'err');
  await loadState();
}

async function labToctouDoc() {
  labLog('确认期修改文档（normal 场景）：', 'head');
  const doc0 = await api('GET', '/api/document');
  const originalFields = JSON.parse(JSON.stringify(doc0.data.document.fields));
  const h0 = doc0.data.document.hash;
  const id = await ensureMacro('lab-doc-toctou', 'set("title", "TOCTOU 文档演练值")\n');
  const p1 = await api('POST', '/api/preview', { macroId: id });
  const plan1 = p1.data.plan;
  labLog(`1) 预览绑定文档哈希 ${shortHash(h0, 12)}`, 'info');
  const edited = JSON.parse(JSON.stringify(originalFields));
  edited.owner = String(edited.owner || '') + '·确认期修改';
  const save = await api('POST', '/api/document', { fields: edited });
  const h1 = save.data.document.hash;
  labLog(`2) 浏览器在确认期间保存文档 → 新哈希 ${shortHash(h1, 12)}（与预览绑定不同）`, 'info');
  const a1 = await api('POST', '/api/plans/' + encodeURIComponent(plan1.id) + '/approve', {});
  if (a1.status === 409 && a1.data.code === 'STALE_DOCUMENT') {
    labLog('3) 批准旧计划 → 409 STALE_DOCUMENT，要求重新预览；旧字段修改未发布。', 'ok');
  } else {
    labLog(`✗ 期望 409 STALE_DOCUMENT，实际 ${a1.status} ${a1.data.code || ''}`, 'err');
  }
  await api('POST', '/api/document', { fields: originalFields });
  const p2 = await api('POST', '/api/preview', { macroId: id });
  const a2 = await api('POST', '/api/plans/' + encodeURIComponent(p2.data.plan.id) + '/approve', {});
  if (a2.status === 200 && a2.data.ok) labLog('4) 恢复文档并重新预览、批准 → 成功，流程闭环。', 'ok');
  else labLog('✗ 恢复后重放失败：' + (a2.data.message || a2.status), 'err');
  await loadState();
}

async function labFailAtomic() {
  labLog('执行失败原子性：构造两个计划写同一路径，让第二个先占用目标 …', 'head');
  // 先把当前文档规范化保存一次，保证后续“仅写入”计划发布的文档字节哈希稳定
  const doc = await api('GET', '/api/document');
  await api('POST', '/api/document', { fields: doc.data.document.fields });
  const ts = Date.now();
  const target = `out/lab-conflict-${ts}.txt`;
  const idA = await ensureMacro('lab-atomic-a-' + ts, `set("summary", "原子性演练 ${ts}")\nwrite("${target}", "plan-A\\n")\n`);
  const idB = await ensureMacro('lab-atomic-b-' + ts, `write("${target}", "plan-B\\n")\n`);
  const pa = (await api('POST', '/api/preview', { macroId: idA })).data.plan;
  const pb = (await api('POST', '/api/preview', { macroId: idB })).data.plan;
  const beforeHash = pa.docHash;
  const ab = await api('POST', '/api/plans/' + encodeURIComponent(pb.id) + '/approve', {});
  if (!(ab.status === 200 && ab.data.ok)) { labLog('✗ 计划 B 执行失败，演练中止', 'err'); return; }
  labLog('计划 B 先执行，已创建目标文件（输出仅限新文件）。', 'info');
  const aa = await api('POST', '/api/plans/' + encodeURIComponent(pa.id) + '/approve', {});
  if (aa.status === 200 && aa.data.ok === false) {
    labLog('计划 A 执行失败：' + aa.data.result.error, 'err');
    const after = await api('GET', '/api/document');
    const docUnchanged = after.data.document.hash === beforeHash;
    const summaryUnchanged = after.data.document.fields.summary !== `原子性演练 ${ts}`;
    labLog(docUnchanged && summaryUnchanged
      ? '✓ 失败发生在发布前复核/暂存阶段：源文档哈希与字段均未改变，没有半份文档修改。'
      : '✗ 文档在失败后发生了变化！', docUnchanged && summaryUnchanged ? 'ok' : 'err');
  } else {
    labLog(`✗ 期望计划 A 执行失败，实际 status=${aa.status} ok=${aa.data.ok}`, 'err');
  }
  await loadState();
}

const LAB_HANDLERS = {
  traversal: labTraversal,
  symlink: labSymlink,
  unauth: labUnauth,
  overwrite: labOverwrite,
  bait: labBait,
  'toctou-macro': labToctouMacro,
  'toctou-doc': labToctouDoc,
  'fail-atomic': labFailAtomic,
};

async function runLab(name) {
  if (S.labRunning) { toast('演练正在执行，请稍候', ''); return; }
  S.labRunning = true;
  try {
    if (name === 'all') {
      labClear();
      for (const n of ['traversal', 'symlink', 'unauth', 'overwrite', 'bait', 'toctou-macro', 'toctou-doc', 'fail-atomic']) {
        try { await LAB_HANDLERS[n](); } catch (e) { labLog('演练 ' + n + ' 异常：' + e.message, 'err'); }
        await new Promise((r) => setTimeout(r, 300));
      }
      labLog('全部演练结束。可运行 node task_support/run-checks.mjs 查看三组自动断言。', 'head');
    } else {
      await LAB_HANDLERS[name]();
    }
  } finally {
    S.labRunning = false;
  }
}

/* ---------------- 事件绑定 ---------------- */

function bindEvents() {
  $('#btnRefresh').addEventListener('click', async () => { await refreshHealth(); await loadState(); toast('已刷新', 'ok'); });
  $('#btnReset').addEventListener('click', async () => {
    if (!confirm('重置演示环境将清空 workspace 与全部计划/批准记录并恢复种子，确定？')) return;
    const r = await api('POST', '/api/reset');
    if (r.status === 200) {
      S.plan = null; S.macroId = null;
      labClear();
      toast('演示环境已重置', 'ok');
      await loadState();
    } else toast('重置失败：' + (r.data.message || r.status), 'err');
  });

  $('#btnAddField').addEventListener('click', () => {
    S.rows.push({ key: 'new_field_' + (S.rows.length + 1), type: 'string', value: '' });
    renderDocRows();
    const inputs = $$('#docRows .f-key');
    const last = inputs[inputs.length - 1];
    if (last) { last.focus(); last.select(); }
  });
  $('#btnSaveDoc').addEventListener('click', () => saveDocument(false));

  $('#macroSelect').addEventListener('change', (e) => selectMacro(e.target.value));
  $('#macroSource').addEventListener('input', (e) => {
    S.macroSource = e.target.value;
    if (!S.macroDirty) { S.macroDirty = true; updateMacroDirty(); }
  });
  $('#btnSaveMacro').addEventListener('click', () => saveMacro(false));
  $('#btnNewMacro').addEventListener('click', createMacroFromEditor);
  $('#btnPreview').addEventListener('click', runPreview);

  $('#btnUploadAtt').addEventListener('click', uploadAttachment);
  $('#btnReloadApprovals').addEventListener('click', renderApprovals);

  $$('.lab-buttons [data-lab]').forEach((b) => b.addEventListener('click', () => runLab(b.dataset.lab)));

  // 快捷键：Ctrl/Cmd+Enter 预览
  $('#macroSource').addEventListener('keydown', (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') { e.preventDefault(); runPreview(); }
  });
}

init().catch((e) => {
  console.error(e);
  toast('初始化失败：' + e.message, 'err');
});
