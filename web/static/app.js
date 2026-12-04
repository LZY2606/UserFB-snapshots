/* 文档宏安全工作台前端：原生 JS，无外部依赖。 */
'use strict';

const $ = (id) => document.getElementById(id);
const esc = (s) => String(s == null ? '' : s)
  .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
  .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
const shortHash = (h) => h ? (h.length > 16 ? h.slice(0, 12) + '…' + h.slice(-6) : h) : '—';
const fmtBytes = (n) => n == null ? '' : (n < 1024 ? n + ' B' : n < 1048576 ? (n / 1024).toFixed(1) + ' KB' : (n / 1048576).toFixed(2) + ' MB');

let state = null;
let preview = null;          // 最近一次预览结果
let previewedSource = null;  // 预览时的宏源码
let previewedRef = '';
let approval = null;         // 最近一次批准记录
let docDirty = false;
let macroDirtyAfterPreview = false;

function toast(msg, kind) {
  const t = $('toast');
  t.textContent = msg;
  t.className = 'toast' + (kind ? ' toast-' + kind : '');
  t.hidden = false;
  clearTimeout(toast._timer);
  toast._timer = setTimeout(() => { t.hidden = true; }, 3600);
}

async function api(path, body) {
  const opts = body === undefined
    ? { method: 'GET' }
    : { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) };
  const resp = await fetch(path, opts);
  let data = null;
  try { data = await resp.json(); } catch (_) { /* 非 JSON */ }
  if (!resp.ok) {
    const msg = data && data.error ? data.error.message : ('HTTP ' + resp.status);
    const err = new Error(msg);
    err.code = data && data.error ? data.error.code : 'HTTP_' + resp.status;
    err.status = resp.status;
    err.data = data;
    throw err;
  }
  return data;
}

/* ---------- 状态渲染 ---------- */

async function loadState() {
  state = await api('/api/state');
  $('wsPath').textContent = state.workspace;
  $('wsPath').title = state.workspace;
  renderDoc();
  renderManifest();
  renderMacroSamples();
  renderFiles();
  renderApprovals();
  renderAudit();
}

function renderDoc() {
  const d = state.doc;
  $('docMeta').innerHTML =
    `<span class="meta-chip">id: ${esc(d.id)}</span>` +
    `<span class="meta-chip">${esc(d.name)}</span>` +
    `<span class="meta-chip">${d.fields.length} 个字段</span>`;
  $('docHashBadge').textContent = 'doc sha256: ' + shortHash(state.docHash);
  $('docHashBadge').title = state.docHash;
  $('docFields').innerHTML = d.fields.map((f, i) => `
    <div class="field-row" data-index="${i}">
      <div class="field-key">${esc(f.key)}</div>
      <textarea class="field-input" rows="${Math.min(6, Math.max(1, String(f.value).split('\n').length + (String(f.value).length > 120 ? 1 : 0)))}"
        data-key="${esc(f.key)}">${esc(f.value)}</textarea>
    </div>`).join('');
  document.querySelectorAll('.field-input').forEach(el => {
    el.addEventListener('input', () => { docDirty = true; $('docSaveHint').textContent = '有未保存修改'; markPreviewStale(); });
  });
  docDirty = false;
  $('docSaveHint').textContent = '';
}

function renderManifest() {
  const m = state.manifest;
  const items = state.attachments.map(a => `
    <div class="perm-item">
      <label class="switch" title="切换授予状态（写入 manifest.json）">
        <input type="checkbox" data-id="${esc(a.id)}" ${a.granted ? 'checked' : ''} ${a.exists ? '' : 'disabled'}>
        <span class="slider"></span>
      </label>
      <span class="p-id">${esc(a.id)}</span>
      <span class="p-path">${esc(a.path)}${a.exists ? '' : '（文件缺失）'}</span>
      <span class="p-state" style="color:${a.granted ? 'var(--ok)' : 'var(--bad)'}">
        ${a.granted ? '● 已授予' : '○ 未授予'}${a.size != null ? ' · ' + fmtBytes(a.size) : ''}
      </span>
    </div>`).join('');
  const chips = m.fields.map(k => `<span class="field-chip">${esc(k)}</span>`).join('');
  $('permPanel').innerHTML =
    `<div class="perm-list">${items || '<p class="muted">清单中没有附件。</p>'}</div>` +
    `<div class="field-chips">${chips}</div>` +
    `<p class="policy-note">字段白名单（清单 fields）限定 read/set 可访问的键；附件开关即授予边界。` +
    `所有路径经归一化与符号链接检查，write 仅限创建新文件，且禁止覆盖源文档与 .workbench 内部目录。</p>`;
  document.querySelectorAll('#permPanel input[type=checkbox]').forEach(cb => {
    cb.addEventListener('change', async () => {
      const id = cb.dataset.id;
      try {
        await api('/api/manifest/grant', { id, granted: cb.checked });
        toast(`附件 ${id} 已${cb.checked ? '授予' : '撤销授予'}；旧预览已失效，请重新预览`, 'ok');
        clearPlan();
        await loadState();
      } catch (e) {
        toast('授权更新失败：' + e.message, 'error');
        cb.checked = !cb.checked;
      }
    });
  });
}

function renderMacroSamples() {
  const sel = $('macroSample');
  const current = sel.value;
  sel.innerHTML = '<option value="">— 选择内置宏样例 —</option>' +
    state.macros.map(m => `<option value="${esc(m.ref)}" data-source="${encodeURIComponent(m.source)}">${esc(m.name)}</option>`).join('');
  if (current) sel.value = current;
}

function loadSelectedSample() {
  const sel = $('macroSample');
  const opt = sel.selectedOptions[0];
  if (!opt || !opt.value) { toast('请先在下拉框选择一个宏样例'); return; }
  $('macroSource').value = decodeURIComponent(opt.dataset.source || '');
  previewedRef = opt.value;
  macroDirtyAfterPreview = false;
  clearPlan();
  $('macroHint').textContent = '已载入样例，点击预览查看完整计划';
}

function renderFiles() {
  const list = $('fileList');
  if (!state.files.length) { list.innerHTML = '<p class="muted">工作区暂无文件。</p>'; return; }
  list.innerHTML = state.files.map(f => `
    <div class="file-row" data-path="${esc(f.path)}">
      <span class="f-icon">📄</span>
      <span class="f-path">${esc(f.path)}</span>
      <span class="f-size">${fmtBytes(f.size)}</span>
    </div>`).join('');
  list.querySelectorAll('.file-row').forEach(row => {
    row.addEventListener('click', () => viewFile(row.dataset.path));
  });
}

function renderApprovals() {
  const box = $('approvalList');
  if (!state.approvals.length) { box.innerHTML = '<p class="muted">还没有批准记录。</p>'; return; }
  const statusLabel = { approved: ['已批准待执行', 'status-info'], applied: ['已执行', 'status-ok'], apply_failed: ['执行失败已回滚', 'status-bad'] };
  box.innerHTML = state.approvals.map(a => {
    const [label, cls] = statusLabel[a.status] || [a.status, 'status-idle'];
    return `<div class="approval-row" title="${esc(a.id)}">
      <span class="status-pill ${cls}" style="font-size:10.5px;padding:2px 9px">${label}</span>
      <span class="a-id">${esc(a.id)}</span>
      <span class="hint">${new Date(a.createdAt).toLocaleString('zh-CN')}</span>
      <span class="a-hash">doc ${shortHash(a.docHash)} · macro ${shortHash(a.macroHash)} · plan ${shortHash(a.planHash)}</span>
    </div>`;
  }).join('');
}

function renderAudit() {
  const lines = (state.audit || []).map(e => {
    const t = new Date(e.ts).toLocaleTimeString('zh-CN', { hour12: false });
    return `${t}  ${e.event.padEnd(20)} ${e.approvalId ? e.approvalId + ' ' : ''}${e.detail || ''}`;
  });
  $('auditLog').textContent = lines.join('\n') || '（暂无审计记录）';
}

async function viewFile(path) {
  try {
    const data = await api('/api/file?path=' + encodeURIComponent(path));
    $('fileModalTitle').textContent = data.path + '  ' + shortHash(data.sha256);
    $('fileModalContent').textContent = data.content + (data.truncated ? '\n…（内容超过 512KB，已截断）' : '');
    $('fileModal').hidden = false;
  } catch (e) { toast('读取文件失败：' + e.message, 'error'); }
}

/* ---------- 计划渲染 ---------- */

function setPlanStatus(text, cls) {
  const el = $('planStatus');
  el.textContent = text;
  el.className = 'status-pill ' + cls;
}

function clearPlan() {
  preview = null;
  approval = null;
  $('planBody').innerHTML = `
    <div class="empty-state">
      <div class="empty-icon">📋</div>
      <p>在左侧编辑文档与宏，点击<strong>「在副本上运行并生成效果计划」</strong>。</p>
      <p class="muted">预览只在内存副本上解释宏，<strong>不会写入任何文件</strong>；计划会逐项列出字段修改与文件输出。</p>
    </div>`;
  setPlanStatus('尚未预览', 'status-idle');
  $('approvalCard').hidden = true;
}

function markPreviewStale() {
  if (preview && preview.ok) {
    macroDirtyAfterPreview = true;
    const bar = $('approveBar');
    if (bar) { bar.outerHTML = renderApproveBar(); bindApprove(); }
    setPlanStatus('内容已变化，请重新预览', 'status-warn');
  }
}

function hashCell(label, h, full) {
  return `<div class="hash-cell"><span class="label">${label}</span><span class="value" title="${esc(full || h)}">${esc(shortHash(h))}</span></div>`;
}

function renderPreview(res, source) {
  preview = res;
  previewedSource = source;
  macroDirtyAfterPreview = false;
  const body = $('planBody');

  if (!res.ok && res.error) {
    setPlanStatus('解释失败 · 已拒绝', 'status-bad');
    body.innerHTML = `
      <div class="error-box">
        <h3 style="margin:0 0 6px">宏无法解释，预览终止（未生成计划、不能批准）</h3>
        <div>${esc(res.error.message || res.error.Msg || JSON.stringify(res.error))}</div>
        <p class="muted" style="margin:10px 0 0">解释器只接受 read / set / write / attach 四个白名单指令；任何命令执行或网络请求写法都会在这一阶段被拒绝。</p>
      </div>
      <div class="plan-hashes">${hashCell('文档哈希（当前）', res.docHash, res.docHash)}${hashCell('宏哈希', res.macroHash, res.macroHash)}<div class="hash-cell"><span class="label">计划哈希</span><span class="value">—</span></div></div>`;
    $('approvalCard').hidden = true;
    return;
  }

  const p = res.plan;
  const violations = res.violations || [];
  if (!res.ok || violations.length) {
    setPlanStatus(`预览被拒绝 · ${violations.length} 项违规`, 'status-bad');
    const vItems = violations.map(v => `
      <div class="violation-item">
        <span class="violation-code">${esc(v.code)}</span>
        <div>${v.line ? `第 ${v.line} 行：` : ''}${esc(v.message)}${v.path ? ` <code>${esc(v.path)}</code>` : ''}</div>
      </div>`).join('');
    body.innerHTML = `
      <div class="violation-box">
        <h3>⛔ 安全校验未通过：批准前拒绝</h3>
        ${vItems}
        <p style="margin:8px 0 0;font-size:12.5px">整份宏的全部指令已一次性解释并枚举；存在任一违规即不生成预览会话与批准入口，<strong>不会</strong>因为前面有“无害”指令而放行。</p>
      </div>
      ${p ? renderPlanDetails(p, res, false) : ''}`;
    $('approvalCard').hidden = true;
    return;
  }

  setPlanStatus('计划有效 · 待批准', 'status-ok');
  body.innerHTML = renderPlanDetails(p, res, true) + renderApproveBar();
  bindApprove();
  $('approvalCard').hidden = true;
}

function renderPlanDetails(p, res, withChecklist) {
  // 哈希行
  let html = `<div class="plan-hashes">
    ${hashCell('源文档哈希', res.docHash, res.docHash)}
    ${hashCell('宏哈希', res.macroHash, res.macroHash)}
    ${hashCell('完整计划哈希', res.planHash, res.planHash)}
  </div>`;

  // 字段修改
  const changes = p.fieldChanges || [];
  html += `<section class="plan-section">
    <h3>字段修改 <span class="count-badge">${changes.length}</span></h3>`;
  if (!changes.length) {
    html += '<p class="muted">本宏不修改文档字段。</p>';
  } else {
    html += `<table class="diff-table"><thead><tr><th>字段</th><th></th><th>原值（预览快照）</th><th>新值（计划）</th></tr></thead><tbody>`;
    for (const c of changes) {
      html += `<tr>
        <td class="key-cell">${esc(c.key)}${c.changed ? '' : ' <span class="no-change">（无变化）</span>'}</td>
        <td class="arrow-cell">→</td>
        <td>${c.old === '' && !fieldExisted(p, c.key) ? '<span class="no-change">（字段不存在，新建）</span>' : `<span class="old-val">${esc(c.old)}</span>`}</td>
        <td><span class="new-val">${esc(c.new)}</span></td>
      </tr>`;
    }
    html += '</tbody></table>';
  }
  html += '</section>';

  // 文件输出
  const writes = p.fileWrites || [];
  html += `<section class="plan-section">
    <h3>文件输出 <span class="count-badge">${writes.length}</span></h3>`;
  if (!writes.length) {
    html += '<p class="muted">本宏不写文件。</p>';
  } else {
    for (const f of writes) {
      const normalized = f.requestedPath !== f.path;
      html += `<div class="file-op">
        <div class="file-op-head">
          <span class="file-path">📄 ${esc(f.path)}</span>
          ${normalized ? `<span class="path-arrow">${esc(f.requestedPath)} ⇒ ${esc(f.path)}</span>` : ''}
          <span class="tag tag-new">新建文件</span>
          <span class="tag tag-info">第 ${f.line} 行指令</span>
        </div>
        <div class="file-meta">
          <span>${fmtBytes(f.bytes)}</span><span>sha256: ${shortHash(f.afterSha256)}</span>
          <span title="${esc(f.afterSha256)}">${esc(f.afterSha256.slice(0, 32))}…</span>
        </div>
        <pre class="content-preview">${esc(f.content)}</pre>
      </div>`;
    }
  }
  html += '</section>';

  // 附件引用
  const atts = p.attachments || [];
  html += `<section class="plan-section">
    <h3>附件引用 <span class="count-badge">${atts.length}</span></h3>`;
  if (!atts.length) {
    html += '<p class="muted">本宏未引用附件。</p>';
  } else {
    html += '<div class="attach-chips">' + atts.map(a => `
      <span class="attach-chip"><span class="dot"></span><code>${esc(a.ref)}</code>
        <span class="hint">${fmtBytes(a.bytes)} · ${shortHash(a.sha256)}</span></span>`).join('') + '</div>';
  }
  html += '</section>';

  if (withChecklist) {
    html += `<section class="plan-section">
      <h3>批准前安全校验</h3>
      <ul class="checklist">
        <li><span class="icon-ok">✓</span>指令白名单解析通过（仅 read/set/write/attach）</li>
        <li><span class="icon-ok">✓</span>所有路径归一化后位于工作区内</li>
        <li><span class="icon-ok">✓</span>路径组件无符号链接</li>
        <li><span class="icon-ok">✓</span>输出不指向源文档 ${esc(p.docPath)}</li>
        <li><span class="icon-ok">✓</span>输出目标均为尚不存在的新文件</li>
        <li><span class="icon-ok">✓</span>附件均在清单中且已授予</li>
        <li><span class="icon-ok">✓</span>计划含全部具体值并计算 planHash</li>
        <li><span class="icon-ok">✓</span>预览在副本上完成，工作区未改动</li>
      </ul>
    </section>`;
  }
  return html;
}

function fieldExisted(p, key) {
  // 简化判断：FieldChanges 中 Old 为空且步骤里有 set 且文档原字段未知；
  // 服务端对新建字段 Old="" 且 Changed=true，这里用 changed 标记辅助。
  const c = (p.fieldChanges || []).find(x => x.key === key);
  return c ? c.changed && c.old !== '' : true;
}

function renderApproveBar() {
  const stale = macroDirtyAfterPreview || docDirty;
  return `<div class="approve-bar" id="approveBar">
    ${stale ? `<div class="stale-warning">⚠ 预览之后文档或宏已修改：批准会被服务器拒绝。请重新点击「运行预览」。</div>` : ''}
    <button id="btnApprove" class="btn btn-approve" type="button" ${stale ? 'disabled' : ''}>✅ 批准此完整计划（绑定三哈希）</button>
    <span class="hint">批准记录将保存到 .workbench/approvals/，执行时只运行冻结计划</span>
  </div>`;
}

function bindApprove() {
  const btn = $('btnApprove');
  if (!btn) return;
  btn.addEventListener('click', async () => {
    btn.disabled = true;
    btn.textContent = '正在创建批准记录…';
    try {
      const data = await api('/api/approve', { previewId: preview.previewId, macro: $('macroSource').value });
      approval = data.approval;
      renderApproval();
      toast('已批准：' + approval.id + '（文档/宏/计划哈希已绑定）', 'ok');
      loadState();
    } catch (e) {
      toast('批准被拒绝：' + e.message, 'error');
      setPlanStatus('批准失败：' + e.code, 'status-bad');
      renderPreview(preview, previewedSource); // 重绘以恢复按钮与提示
    }
  });
}

/* ---------- 批准 / 执行 ---------- */

function renderApproval() {
  if (!approval) return;
  $('approvalCard').hidden = false;
  const a = approval;
  $('approvalStatus').textContent = '已批准 · 等待执行';
  $('approvalStatus').className = 'status-pill status-info';
  $('approvalBody').innerHTML = `
    <div class="approval-box">
      <div class="approval-id">${esc(a.id)}</div>
      <div class="approval-hashes">
        ${hashCell('绑定文档哈希', a.docHash, a.docHash)}
        ${hashCell('绑定宏哈希', a.macroHash, a.macroHash)}
        ${hashCell('绑定计划哈希', a.planHash, a.planHash)}
      </div>
      <p class="hint">创建于 ${new Date(a.createdAt).toLocaleString('zh-CN')}；${a.fileBacked ? '宏来自文件 ' + esc(a.macroRef) + '，执行前会再次核对文件哈希。' : '宏来自编辑器文本，执行只使用冻结计划。'}</p>
      <div class="card-actions">
        <button id="btnApply" class="btn btn-execute" type="button">⚙ 执行冻结计划（事务提交）</button>
        <span class="hint">执行器不再解析宏；文件先提交、文档最后原子发布，失败自动回滚</span>
      </div>
      <div id="applyResult"></div>
    </div>`;
  $('btnApply').addEventListener('click', applyApproval);
  $('approvalCard').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
}

async function applyApproval() {
  const btn = $('btnApply');
  btn.disabled = true;
  btn.textContent = '正在事务执行…';
  const box = $('applyResult');
  box.innerHTML = '<div class="loading">执行中…</div>';
  try {
    const data = await api('/api/apply', { approvalId: approval.id });
    const rep = data.report;
    if (rep.ok) {
      box.innerHTML = `
        <div class="result-banner result-ok">✅ 计划已完整提交：文档原子发布 + ${rep.steps.filter(s => s.kind === 'file').length} 个文件输出。</div>
        <div class="report-steps">
          ${rep.steps.map(s => `<div class="step-line"><span class="step-ok">✓</span>
            <span class="tag tag-${s.kind === 'document' ? 'info' : 'new'}">${s.kind === 'document' ? '文档发布' : '文件写入'}</span>
            <span class="file-path">${esc(s.path)}</span><span class="hint">${fmtBytes(s.bytes)} · ${shortHash(s.sha256)}</span></div>`).join('')}
        </div>`;
      $('approvalStatus').textContent = '已执行';
      $('approvalStatus').className = 'status-pill status-ok';
      toast('执行成功，效果与批准计划逐字节一致', 'ok');
      approval.status = 'applied';
      await loadState();
      renderDoc();
    } else {
      box.innerHTML = `
        <div class="result-banner result-bad">⛔ 执行失败并已回滚：${esc(rep.error)}</div>
        <div class="report-steps">
          ${(rep.steps || []).map(s => `<div class="step-line"><span class="step-ok">✓</span>
            <span class="tag tag-new">${s.kind === 'document' ? '文档发布' : '文件写入'}</span><span class="file-path">${esc(s.path)}</span></div>`).join('')}
          ${(rep.rollback || []).map(r => `<div class="step-line"><span class="step-fail">↩</span><span class="rollback-line">${esc(r)}</span></div>`).join('')}
        </div>
        <p class="hint">源文档与工作区已恢复到执行前状态，没有发布半份修改。</p>`;
      $('approvalStatus').textContent = '执行失败 · 已回滚';
      $('approvalStatus').className = 'status-pill status-bad';
      toast('执行失败，事务已回滚', 'error');
      await loadState();
    }
  } catch (e) {
    box.innerHTML = `<div class="result-banner result-bad">⛔ 执行被闸门拒绝：${esc(e.message)}<br>
      <span class="hint">这正是哈希绑定的保护：文档或宏在确认期间变化时，旧批准失效，必须重新预览。</span></div>`;
    $('approvalStatus').textContent = '批准失效';
    $('approvalStatus').className = 'status-pill status-bad';
    btn.disabled = false;
    btn.textContent = '⚙ 重新尝试执行';
    toast('执行被拒绝：' + e.code, 'error');
    await loadState();
  }
}

/* ---------- 自检 / 模态框 ---------- */

async function runSelfTest() {
  const modal = $('selfTestModal');
  modal.hidden = false;
  $('selfTestBody').innerHTML = '<div class="loading">正在独立临时工作区运行解释器与事务场景…</div>';
  try {
    const data = await api('/api/selftest', {});
    const items = data.items || [];
    const passed = items.filter(i => i.pass).length;
    const summary = `<div class="st-summary ${passed === items.length ? 'all-pass' : 'has-fail'}">
      ${passed === items.length ? '✅ 全部安全性质验证通过' : '❌ 存在未通过项'}：${passed}/${items.length} 项
      （含 normal / counterexample / recovery 三组强制场景与恶意样例）</div>`;
    $('selfTestBody').innerHTML = summary + items.map(i => `
      <div class="st-item ${i.pass ? 'pass' : 'fail'}">
        <div class="st-head">
          <span class="st-icon">${i.pass ? '✅' : '❌'}</span>
          <span class="st-title">${esc(i.title)}</span>
          <span class="tag ${i.pass ? 'tag-new' : 'tag-bad'}">${i.pass ? 'PASS' : 'FAIL'}</span>
        </div>
        <div class="st-expected"><strong>预期：</strong>${esc(i.expected)}</div>
        <div class="st-evidence">${esc(i.evidence)}</div>
      </div>`).join('');
  } catch (e) {
    $('selfTestBody').innerHTML = `<div class="error-box">自检运行失败：${esc(e.message)}</div>`;
  }
}

/* ---------- 事件绑定 ---------- */

$('btnSaveDoc').addEventListener('click', async () => {
  const fields = Array.from(document.querySelectorAll('.field-input')).map(el => ({ key: el.dataset.key, value: el.value }));
  const btn = $('btnSaveDoc');
  btn.disabled = true;
  try {
    const data = await api('/api/doc/save', { fields });
    docDirty = false;
    $('docHashBadge').textContent = 'doc sha256: ' + shortHash(data.docHash);
    $('docHashBadge').title = data.docHash;
    $('docSaveHint').textContent = '已保存 ' + new Date().toLocaleTimeString('zh-CN', { hour12: false });
    toast('文档已原子保存，哈希已更新', 'ok');
    await loadState();
    if (preview && preview.ok) markPreviewStale();
  } catch (e) {
    toast('保存失败：' + e.message, 'error');
  } finally {
    btn.disabled = false;
  }
});

$('btnLoadSample').addEventListener('click', loadSelectedSample);
$('macroSample').addEventListener('change', loadSelectedSample);

$('macroSource').addEventListener('input', () => {
  if (preview && preview.ok) {
    macroDirtyAfterPreview = $('macroSource').value !== previewedSource;
    if (macroDirtyAfterPreview) markPreviewStale();
    else { const bar = $('approveBar'); if (bar) bar.outerHTML = renderApproveBar(); bindApprove(); }
  }
});

$('btnPreview').addEventListener('click', async () => {
  const source = $('macroSource').value;
  if (!source.trim()) { toast('请先编写或载入宏'); return; }
  const btn = $('btnPreview');
  btn.disabled = true;
  btn.textContent = '解释中…（副本上运行）';
  try {
    const ref = $('macroSample').value || previewedRef || '';
    const res = await api('/api/preview', { macro: source, macroRef: ref });
    renderPreview(res, source);
    if (res.ok) toast('计划已生成：' + res.plan.fileWrites.length + ' 个文件输出、' + res.plan.fieldChanges.length + ' 项字段修改');
    else toast('预览被拒绝，请查看违规原因', 'error');
  } catch (e) {
    toast('预览请求失败：' + e.message, 'error');
  } finally {
    btn.disabled = false;
    btn.textContent = '▶ 在副本上运行并生成效果计划';
  }
});

$('btnSelfTest').addEventListener('click', runSelfTest);
$('btnCloseSelfTest').addEventListener('click', () => { $('selfTestModal').hidden = true; });
$('btnCloseFile').addEventListener('click', () => { $('fileModal').hidden = true; });
$('selfTestModal').addEventListener('click', (e) => { if (e.target === $('selfTestModal')) $('selfTestModal').hidden = true; });
$('fileModal').addEventListener('click', (e) => { if (e.target === $('fileModal')) $('fileModal').hidden = true; });

$('btnReset').addEventListener('click', async () => {
  if (!confirm('确定重置演示工作区？\n\n将恢复种子文档/清单/附件/宏样例，并清空 outputs、批准记录与审计日志。')) return;
  try {
    await api('/api/reset', {});
    clearPlan();
    $('macroSource').value = '';
    $('macroSample').value = '';
    approval = null;
    await loadState();
    toast('演示环境已重置为种子状态', 'ok');
  } catch (e) { toast('重置失败：' + e.message, 'error'); }
});

document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') { $('selfTestModal').hidden = true; $('fileModal').hidden = true; }
});

loadState()
  .then(() => {
    // 首次打开自动载入安全样例，便于直接点“运行预览”。
    if (!$('macroSource').value && state && state.macros.length) {
      const sel = $('macroSample');
      const opt = Array.from(sel.options).find(o => o.value === 'macros/safe-report.macro') || sel.options[1];
      if (opt) { sel.value = opt.value; loadSelectedSample(); }
    }
  })
  .catch(e => toast('加载状态失败：' + e.message, 'error'));
