let docs = [];
let currentDoc = null;
let tasks = [];
let selectedTask = null;
let pollTimer = null;
let dirtyTimers = new Map();

const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));

function toast(msg, kind='info') {
  const el = $('#toast');
  el.textContent = msg;
  el.style.borderLeftColor = kind === 'error' ? 'var(--bad)' : kind === 'ok' ? 'var(--ok)' : 'var(--accent)';
  el.classList.add('show');
  clearTimeout(el._t);
  el._t = setTimeout(() => el.classList.remove('show'), 5200);
}

async function api(method, path, body) {
  const opts = {method, headers: {}};
  if (body instanceof FormData) { opts.body = body; }
  else if (body !== undefined) { opts.headers['Content-Type'] = 'application/json'; opts.body = JSON.stringify(body); }
  const res = await fetch(path, opts);
  let data = null;
  try { data = await res.json(); } catch {}
  if (!res.ok) throw new Error((data && data.error) || (res.status + ' ' + res.statusText));
  return data;
}

async function loadDocs() {
  const data = await api('GET', '/api/documents');
  docs = data.documents || [];
  renderDocs();
  if (currentDoc && !docs.find(d => d.id === currentDoc.id)) { currentDoc = null; renderEditor(); }
}
async function loadDoc(id) {
  currentDoc = await api('GET', '/api/documents/' + encodeURIComponent(id));
  renderEditor();
  renderDocs();
}
function renderDocs() {
  const el = $('#docList');
  if (!docs.length) { el.innerHTML = '<div class="empty">还没有文档。</div>'; return; }
  el.innerHTML = docs.map(d => `
    <div class="doc-item ${currentDoc && currentDoc.id===d.id?'active':''}" data-id="${esc(d.id)}">
      <div class="name">${esc(d.name)}</div>
      <div class="meta">rev ${d.revision} · ${d.pageCount} 篇 · ${d.attachmentCount} 附件</div>
    </div>`).join('');
  el.querySelectorAll('.doc-item').forEach(n => n.onclick = () => loadDoc(n.dataset.id));
}
function renderEditor() {
  const el = $('#editor');
  if (!currentDoc) { el.innerHTML = '<div class="empty">选择或新建一个文档。</div>'; return; }
  const d = currentDoc;
  el.innerHTML = `
    <div class="card">
      <div class="row">
        <input id="docName" type="text" class="grow" value="${esc(d.name)}">
        <button id="renameBtn">重命名</button>
        <button id="deleteDocBtn" class="danger">删除文档</button>
      </div>
      <div class="small muted" style="margin-top:6px">id <span class="mono">${esc(d.id)}</span> · revision ${d.revision} · 每次保存都会产生新的 revision</div>
    </div>
    <div id="pages"></div>
    <div class="row" style="margin-bottom:12px">
      <input id="newPageTitle" type="text" placeholder="新篇目标题" class="grow">
      <button id="addPageBtn">添加篇目</button>
    </div>
    <div class="card">
      <h2 style="margin-bottom:8px">本地附件</h2>
      <div class="row" style="margin-bottom:6px">
        <input id="attFile" type="file" aria-label="选择附件文件">
        <button id="uploadBtn">上传</button>
      </div>
      <div id="atts"></div>
    </div>
    <div class="card">
      <h2 style="margin-bottom:8px">导出</h2>
      <div class="row">
        <input id="taskName" type="text" class="grow" placeholder="任务名称（默认取文档名）">
        <button id="submitBtn" class="primary">提交导出</button>
      </div>
      <div class="spacer"></div>
      <div class="pause-opts">
        <label class="chk"><input type="checkbox" id="pause1"> 收集完成后暂停（after-collect）</label>
        <label class="chk"><input type="checkbox" id="pause2"> 打包完成后暂停（after-pack）</label>
        <label class="chk"><input type="checkbox" id="pause3"> 原子改名之前暂停（before-rename）</label>
      </div>
      <div class="small muted" style="margin-top:6px">暂停是任务创建时确定的检查点，不依赖真实耗时；在右侧点“继续”释放。</div>
    </div>`;
  renderPages();
  renderAtts();
  $('#renameBtn').onclick = () => run(async () => {
    const name = $('#docName').value;
    currentDoc = await api('PATCH', '/api/documents/' + d.id, {rename: name});
    renderEditor(); await loadDocs(); toast('已重命名（新 revision）', 'ok');
  });
  $('#deleteDocBtn').onclick = () => run(async () => {
    if (!confirm('删除文档？已创建的任务快照不受影响。')) return;
    await api('DELETE', '/api/documents/' + d.id);
    currentDoc = null; renderEditor(); await loadDocs(); toast('文档已删除；既有任务仍按快照执行', 'ok');
  });
  $('#addPageBtn').onclick = () => run(async () => {
    const title = $('#newPageTitle').value.trim();
    currentDoc = await api('PATCH', '/api/documents/' + d.id, {addPage: {title: title || '新篇目', body: '', refs: [], attachments: []}});
    renderEditor(); await loadDocs();
  });
  $('#uploadBtn').onclick = () => run(async () => {
    const f = $('#attFile').files[0];
    if (!f) throw new Error('请选择文件');
    const fd = new FormData(); fd.append('file', f);
    await api('POST', '/api/documents/' + d.id + '/attachments', fd);
    await loadDoc(d.id); await loadDocs(); toast('附件已上传（新 revision）', 'ok');
  });
  $('#submitBtn').onclick = () => run(async () => {
    const pauseAt = [];
    if ($('#pause1').checked) pauseAt.push('after-collect');
    if ($('#pause2').checked) pauseAt.push('after-pack');
    if ($('#pause3').checked) pauseAt.push('before-rename');
    const task = await api('POST', '/api/tasks', {documentId: d.id, name: $('#taskName').value, pauseAt});
    selectedTask = task.id;
    await loadTasks();
    toast('已创建任务 ' + task.id + '\n快照 rev ' + task.documentRevision, 'ok');
  });
}
function renderPages() {
  const d = currentDoc;
  if (!d || !d.pages.length) { $('#pages').innerHTML = '<div class="empty">没有篇目。</div>'; return; }
  const allPages = d.pages.map(p => p.id);
  const atts = d.attachments || [];
  $('#pages').innerHTML = d.pages.map(p => `
    <div class="page" data-pid="${esc(p.id)}">
      <div class="head">
        <span class="pid">${esc(p.id)}</span>
        <input type="text" class="grow page-title" value="${esc(p.title)}">
        <button class="danger del-page">删除</button>
      </div>
      <textarea class="page-body">${esc(p.body)}</textarea>
      <div class="spacer"></div>
      <div class="small muted">引用篇目（逗号分隔）：</div>
      <input type="text" class="page-refs" value="${esc((p.refs||[]).join(', '))}">
      <div class="small muted">引用附件（逗号分隔）：</div>
      <input type="text" class="page-atts" value="${esc((p.attachments||[]).join(', '))}">
      <div class="spacer"></div>
      <div class="row">
        <span class="small muted">可用篇目: ${esc(allPages.join(', '))}</span>
      </div>
    </div>`).join('');
  $('#pages').querySelectorAll('.page').forEach(card => {
    const pid = card.dataset.pid;
    // Keep every field of the page in one debounced save so a partially typed
    // page cannot be persisted with a mix of old and new field values.
    card.querySelector('.page-title').oninput = () => scheduleSave(pid);
    card.querySelector('.page-body').oninput = () => scheduleSave(pid);
    card.querySelector('.page-refs').oninput = () => scheduleSave(pid);
    card.querySelector('.page-atts').oninput = () => scheduleSave(pid);
    card.querySelector('.del-page').onclick = () => run(async () => {
      if (!confirm('删除篇目 ' + pid + '？')) return;
      currentDoc = await api('PATCH', '/api/documents/' + d.id, {deletePage: pid});
      renderEditor(); await loadDocs();
    });
  });
}
function scheduleSave(pid) {
  clearTimeout(dirtyTimers.get(pid));
  dirtyTimers.set(pid, setTimeout(() => run(async () => {
    if (!currentDoc) return;
    const card = [...document.querySelectorAll('.page')].find(n => n.dataset.pid === pid);
    if (!card) return;
    const payload = {
      pageId: pid,
      title: card.querySelector('.page-title').value,
      body: card.querySelector('.page-body').value,
      refs: card.querySelector('.page-refs').value.split(',').map(s => s.trim()).filter(Boolean),
      attachments: card.querySelector('.page-atts').value.split(',').map(s => s.trim()).filter(Boolean),
    };
    const docId = currentDoc.id;
    const saved = await api('PATCH', '/api/documents/' + docId, payload);
    if (currentDoc && currentDoc.id === docId) {
      const idx = currentDoc.pages.findIndex(p => p.id === pid);
      if (idx >= 0) Object.assign(currentDoc.pages[idx], {title: payload.title, body: payload.body, refs: payload.refs, attachments: payload.attachments});
      currentDoc.revision = saved.revision;
    }
    renderDocs();
    toast('已保存篇目 ' + pid + '（rev ' + saved.revision + '）', 'ok');
  }), 450));
}
function renderAtts() {
  const el = $('#atts');
  const list = (currentDoc && currentDoc.attachments) || [];
  if (!list.length) { el.innerHTML = '<div class="empty">没有附件。</div>'; return; }
  el.innerHTML = list.map(a => `
    <div class="att">
      <span class="fn">${esc(a.id)}</span>
      <span class="grow">${esc(a.name)}</span>
      <span class="muted">${a.size} bytes</span>
      <button class="danger del-att" data-id="${esc(a.id)}">删除</button>
    </div>`).join('');
  el.querySelectorAll('.del-att').forEach(b => b.onclick = () => run(async () => {
    if (!confirm('删除附件 ' + b.dataset.id + '？')) return;
    await api('DELETE', '/api/documents/' + currentDoc.id + '/attachments', {attachmentId: b.dataset.id});
    await loadDoc(currentDoc.id); await loadDocs();
  }));
}

/* ---- tasks ---- */
const PHASE_LABEL = {collect:'收集', pack:'打包', publish:'发布'};
const PHASE_ORDER = ['collect','pack','publish'];
const STATE_LABEL = {
  collecting:'收集中', packing:'打包中', publishing:'发布中', paused:'已暂停',
  completed:'已完成', canceled:'已取消', interrupted:'已中断', failed:'失败', canceling:'取消中'
};
async function loadTasks() {
  const data = await api('GET', '/api/tasks');
  tasks = data.tasks || [];
  renderTasks();
}
function renderTasks() {
  const el = $('#taskList');
  if (!tasks.length) { el.innerHTML = '<div class="empty">还没有导出任务。提交导出后会在这里实时显示。</div>'; renderTaskDetail(); return; }
  const sorted = [...tasks].sort((a,b) => (a.createdAt < b.createdAt ? 1 : -1));
  el.innerHTML = sorted.map(t => {
    const ph = t.phases || {};
    const cls = t.state === 'completed' ? 'done' : (t.state === 'paused' ? 'blocked' : '');
    return `<div class="task ${cls}" data-id="${esc(t.id)}">
      <div class="row">
        <strong class="grow" style="overflow:hidden;text-overflow:ellipsis;white-space:nowrap">${esc(t.name)}</strong>
        <span class="badge ${esc(t.state)}">${esc(STATE_LABEL[t.state] || t.state)}</span>
      </div>
      <div class="mono muted">${esc(t.id)}</div>
      <div class="phase-track">
        ${PHASE_ORDER.map(p => `<div class="phase ${esc((ph[p]||{}).state||'pending')}" title="${esc(p)}">${PHASE_LABEL[p]}·${esc((ph[p]||{}).state||'pending')}</div>`).join('')}
      </div>
      <div class="small muted">
        rev ${t.documentRevision} · ${esc(t.documentName||'')}
        ${t.pausedAt ? ` · 暂停点 <span class="mono">${esc(t.pausedAt)}</span>` : ''}
        ${t.phases?.[t.currentPhase || '']?.detail ? ` · ${esc(t.phases[t.currentPhase].detail)}` : ''}
        ${t.committed ? ' · 已发布' : ''}
      </div>
      ${t.downloadAvailable ? `<div class="small" style="margin-top:6px">下载：<a class="mono" href="${esc(t.downloadUrl)}" download>${esc(t.downloadName||t.downloadUrl)}</a></div>` : ''}
      <div class="row" style="margin-top:8px">
        ${t.state === 'paused' ? `<button class="resume">继续</button>` : ''}
        ${(t.state === 'paused' || t.state === 'collecting' || t.state === 'packing' || t.state === 'publishing') ? `<button class="danger cancel">取消</button>` : ''}
        ${t.state === 'completed' ? `<a class="badge done" href="${esc(t.downloadUrl)}" download>下载 ZIP</a>` : ''}
        <button class="details">详情</button>
      </div>
    </div>`;
  }).join('');
  el.querySelectorAll('.task').forEach(card => {
    const id = card.dataset.id;
    card.querySelector('.resume')?.addEventListener('click', () => run(async () => {
      await api('POST', `/api/tasks/${id}/resume`); await loadTasks(); toast('已释放暂停', 'ok');
    }));
    card.querySelector('.details')?.addEventListener('click', () => { selectedTask = id; renderTaskDetail(); });
    card.querySelector('.cancel')?.addEventListener('click', () => run(async () => {
      await api('POST', `/api/tasks/${id}/cancel`); await loadTasks(); toast('取消已处理；若已跨过提交点则返回已完成', 'ok');
    }));
  });
  renderTaskDetail();
}
function renderTaskDetail() {
  const t = tasks.find(x => x.id === selectedTask);
  if (!t) { $('#taskDetail').innerHTML = ''; return; }
  $('#taskDetail').innerHTML = `<div class="card">
    <h2 style="margin-bottom:6px">任务详情</h2>
    <div class="mono muted">${esc(t.id)}</div>
    <div class="mono muted" style="margin:4px 0 8px">${esc(t.downloadUrl)}</div>
    <div class="small">状态: <strong>${esc(STATE_LABEL[t.state] || t.state)}</strong></div>
    <div class="small">提交时文档 rev: ${t.documentRevision}（之后编辑不会进入此任务）</div>
    <div class="small">快照摘要: <span class="mono">${esc(t.snapshotDigest||'-')}</span></div>
    <div class="spacer"></div>
    ${PHASE_ORDER.map(p => {
      const v = t.phases?.[p] || {state:'pending'};
      return `<div class="small"><span class="badge ${esc(v.state)}">${esc(v.state)}</span> ${PHASE_LABEL[p]} ${v.startedAt ? '· ' + new Date(v.startedAt).toLocaleTimeString() : ''} ${v.finishedAt ? '→ ' + new Date(v.finishedAt).toLocaleTimeString() : ''} ${v.detail ? '· ' + esc(v.detail) : ''}</div>`;
    }).join('')}
    ${t.error ? `<div class="small" style="color:var(--bad)">${esc(t.error)}</div>` : ''}
  </div>`;
}

function run(fn) {
  Promise.resolve().then(fn).catch(e => toast(e.message || String(e), 'error'));
}

async function tick() {
  try {
    await loadTasks();
    $('#conn').textContent = '实时同步中';
    $('#conn').style.color = 'var(--ok)';
  } catch (e) {
    $('#conn').textContent = '连接失败：' + e.message;
    $('#conn').style.color = 'var(--bad)';
  }
}

(async function init() {
  try {
    await loadDocs();
    if (docs.length) await loadDoc(docs[0].id);
    await loadTasks();
    pollTimer = setInterval(tick, 600);
  } catch (e) { toast('初始化失败：' + e.message, 'error'); }
})();
$('#newDocBtn').onclick = () => run(async () => {
  const name = $('#newDocName').value.trim() || '未命名文档';
  const d = await api('POST', '/api/documents', {name});
  $('#newDocName').value = '';
  await loadDocs(); await loadDoc(d.id); toast('已创建 ' + d.id, 'ok');
});
