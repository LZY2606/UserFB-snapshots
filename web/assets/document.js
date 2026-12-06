// document.js —— 文档界面页接线：渲染权威模型、把 SSE 帧交给 DocumentActor、
// 绑定结构操作控件。核心逻辑全部在 document-model.js / actors.js。
import { connectSSE, postFrame, hhmmss } from './api.js';
import { createDocumentActor } from './actors.js';
import { orderedRows } from './menu-sync.js';

const $ = (id) => document.getElementById(id);
const logEl = $('log');

function log(text, level = 'info') {
  const line = document.createElement('span');
  line.className = `line lv-${level}`;
  line.innerHTML = `<span class="t">${hhmmss()}</span>${escapeHtml(text)}`;
  logEl.appendChild(line);
  while (logEl.children.length > 400) logEl.removeChild(logEl.firstChild);
  logEl.scrollTop = logEl.scrollHeight;
  $('log-count').textContent = String(logEl.children.length);
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, (ch) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));
}

async function postSafe(frame) {
  try {
    await postFrame(frame);
  } catch (err) {
    log(`发送失败 ${frame?.type}: ${err.message}`, 'err');
  }
}

const actor = createDocumentActor({
  post: postSafe,
  onClickResult: (r) => {
    if (r.ok) log(`点击被接受：${r.actionId} → ${r.executed ?? r.message}`, 'ok');
    else log(`点击被文档拒绝：${r.actionId} [${r.reason}] ${r.message}`, 'err');
  },
});
const model = actor.model;

// ---------- 渲染 ----------
function renderTabs() {
  const tabs = $('doc-tabs');
  tabs.innerHTML = '';
  for (const doc of model.docs().values()) {
    const b = document.createElement('button');
    b.className = 'doc-tab' + (doc.id === model.getActiveDocId() ? ' active' : '');
    b.innerHTML = `<span class="file-ico">${doc.kind === 'markdown' ? '📘' : '📝'}</span> ${escapeHtml(doc.title)}
      <span class="badge ${doc.id === model.getActiveDocId() ? 'blue' : 'gray'}">v${doc.version}</span>`;
    b.addEventListener('click', () => {
      model.switchDoc(doc.id);
      renderAll();
      log(`切换活动文档 → ${doc.id}（${doc.title}），发布快照 v${doc.version}`, 'warn');
    });
    tabs.appendChild(b);
  }
}

function renderEditor() {
  const doc = model.activeDoc();
  if (!doc) return;
  $('editor-pane').textContent = doc.text;
  $('doc-status').textContent = doc.status;
  $('pill-active-doc').textContent = `活动文档：${doc.id} · ${doc.title}`;

  const sess = model.getMenuSession();
  $('doc-kv').innerHTML = `
    <dt>docId</dt><dd>${doc.id}</dd>
    <dt>结构版本</dt><dd>v${doc.version}（每个结构事务 +1）</dd>
    <dt>编辑模式</dt><dd>${doc.mode} · 缩放 ${doc.zoom}% · 侧边栏 ${doc.sidebar ? '开' : '关'}</dd>
    <dt>撤销/重做</dt><dd>历史 ${doc.history.length} 步 / 重做 ${doc.redo.length} 步</dd>
    <dt>计数</dt><dd>保存 ${doc.counters.save} · 动作 ${doc.counters.actions} · 新建 ${doc.counters.new} · 关闭 ${doc.counters.close} · 清空 ${doc.counters.clear}</dd>
    <dt>信任的菜单会话</dt><dd>${sess ? `${sess.openId} @ ${sess.docId} v${sess.version}` : '无（菜单未打开）'}</dd>`;

  $('badge-version').textContent = `v${doc.version}`;
  $('authority-kv').innerHTML = `
    <dt>权威源</dt><dd>本页 DocumentModel（按 ID 的 Map）</dd>
    <dt>菜单项数</dt><dd>${doc.menu.size}</dd>
    <dt>点击复验顺序</dt><dd>doc_mismatch → session_stale → action_removed → action_disabled</dd>
    <dt>被删归档</dt><dd>${doc.deleted.length} 项（可恢复）</dd>`;

  const tbody = $('tree-tbody');
  tbody.innerHTML = '';
  for (const it of orderedRows(doc.menu)) {
    const tr = document.createElement('tr');
    const group = it.checkGroup
      ? `<span class="badge ${it.radio ? 'purple' : 'gray'}">${it.checkGroup}${it.checked ? ' ✓' : ''}</span>`
      : '<span class="faint">—</span>';
    tr.innerHTML = `
      <td class="mono">${escapeHtml(it.id)}${it.kind === 'submenu' ? ' 📂' : it.kind === 'separator' ? '—' : ''}</td>
      <td>${escapeHtml(it.label || '（分隔线）')}</td>
      <td class="mono faint">${escapeHtml(it.parent || '·root·')}</td>
      <td>${it.order}</td>
      <td>${group}</td>
      <td>${it.enabled ? '<span class="badge green">可用</span>' : '<span class="badge red">禁用</span>'}</td>`;
    tbody.appendChild(tr);
  }
  renderActionSelect();
  renderRadioSelect();
}

function renderActionSelect() {
  const sel = $('op-action');
  const doc = model.activeDoc();
  const current = sel.value;
  sel.innerHTML = '';
  for (const it of orderedRows(doc.menu)) {
    if (it.kind === 'separator') continue;
    const opt = document.createElement('option');
    opt.value = it.id;
    opt.textContent = `${it.id} — ${it.label || '（无标签）'}${it.enabled ? '' : ' [禁用]'}`;
    sel.appendChild(opt);
  }
  if (current && doc.menu.has(current)) sel.value = current;
  const restore = $('btn-restore');
  restore.disabled = doc.deleted.length === 0;
}

function renderRadioSelect() {
  const doc = model.activeDoc();
  const groupSel = $('radio-group');
  const groups = [...new Set([...doc.menu.values()].filter((i) => i.radio).map((i) => i.checkGroup))];
  const gCurrent = groupSel.value && groups.includes(groupSel.value) ? groupSel.value : groups[0];
  groupSel.innerHTML = groups.map((g) => `<option value="${g}">${g}</option>`).join('');
  if (gCurrent) groupSel.value = gCurrent;
  const optSel = $('radio-option');
  optSel.innerHTML = '';
  for (const it of doc.menu.values()) {
    if (it.checkGroup !== gCurrent || !it.radio) continue;
    const o = document.createElement('option');
    o.value = it.id;
    o.textContent = `${it.label}${it.checked ? '（当前勾选）' : ''}`;
    optSel.appendChild(o);
  }
}

function renderAll() {
  renderTabs();
  renderEditor();
}

// ---------- 控件 ----------
function selectedAction() { return $('op-action').value; }

$('btn-edit-tick').addEventListener('click', () => {
  const msg = model.simulateEdit(model.getActiveDocId());
  renderAll();
  log(`模拟编辑：${msg}；已发送 availability 刷新撤销/重做`, 'info');
});
$('btn-refresh-metrics').addEventListener('click', () => { model.emitMetrics(); renderAll(); });

$('btn-delete').addEventListener('click', () => {
  const id = selectedAction();
  const d = model.deleteAction(model.getActiveDocId(), id);
  if (d) { renderAll(); log(`删除动作 ${id}：发布 delta v${d.version}（base v${d.baseVersion}）`, 'warn'); }
});
$('btn-restore').addEventListener('click', () => {
  const doc = model.activeDoc();
  const last = doc.deleted[doc.deleted.length - 1];
  if (!last) return;
  const d = model.restoreAction(doc.id, last.item.id);
  if (d) { renderAll(); log(`恢复动作 ${last.item.id}：发布 delta v${d.version}`, 'ok'); }
});
$('btn-move-up').addEventListener('click', () => {
  const d = model.moveAction(model.getActiveDocId(), selectedAction(), -1);
  if (d) { renderAll(); log(`上移 ${selectedAction()}：delta v${d.version}`, 'info'); }
});
$('btn-move-down').addEventListener('click', () => {
  const d = model.moveAction(model.getActiveDocId(), selectedAction(), 1);
  if (d) { renderAll(); log(`下移 ${selectedAction()}：delta v${d.version}`, 'info'); }
});
$('btn-rename').addEventListener('click', () => {
  const label = $('op-label').value.trim();
  if (!label) return;
  const d = model.renameAction(model.getActiveDocId(), selectedAction(), label);
  if (d) { renderAll(); log(`重命名 ${selectedAction()} → ${label}：delta v${d.version}`, 'info'); }
});
$('btn-enable').addEventListener('click', () => {
  model.setEnabled(model.getActiveDocId(), selectedAction(), true);
  renderAll(); log(`availability：${selectedAction()} → 可用（实时通道）`, 'ok');
});
$('btn-disable').addEventListener('click', () => {
  model.setEnabled(model.getActiveDocId(), selectedAction(), false);
  renderAll(); log(`availability：${selectedAction()} → 不可用（实时通道）`, 'warn');
});
$('radio-group').addEventListener('change', renderRadioSelect);
$('btn-radio').addEventListener('click', () => {
  const group = $('radio-group').value;
  const actionId = $('radio-option').value;
  const d = model.switchRadio(model.getActiveDocId(), group, actionId);
  if (d) {
    renderAll();
    log(`单选组 ${group} 原子切换到 ${actionId}：一个 delta 含两个勾选 ops，v${d.version}`, 'info');
  }
});
$('btn-clear-log').addEventListener('click', () => { logEl.innerHTML = ''; $('log-count').textContent = '0'; });

// ---------- SSE ----------
connectSSE('document', {
  hello: () => { $('dot-sse').classList.add('live'); $('dot-sse').classList.remove('off'); log('SSE 已连接到 Go 中继', 'ok'); },
  error: () => { $('dot-sse').classList.remove('live'); $('dot-sse').classList.add('off'); },
  frame: (frame) => {
    if (frame.type === 'click') {
      log(`收到点击：doc=${frame.docId} open=${frame.openId} action=${frame.actionId} renderV=${frame.renderVersion}`, 'info');
    } else if (frame.type === 'menu-open') {
      log(`菜单打开会话 ${frame.openId}（${frame.docId} @ v${frame.version}）`, 'info');
    } else if (frame.type === 'menu-close') {
      log(`菜单关闭会话 ${frame.openId}${frame.reason ? `（${frame.reason}）` : ''}`, 'dim');
    } else if (frame.type === 'snapshot-request') {
      log(`菜单请求完整快照（have v${frame.haveVersion}：${frame.reason}）→ 发布当前快照`, 'warn');
    } else if (frame.type === 'control-cmd') {
      log(`控制台命令：${frame.command}${frame.actionId ? ' ' + frame.actionId : ''}${frame.docId ? ' @' + frame.docId : ''}`, 'info');
    }
    void actor.ingest(frame).then(renderAll);
  },
  reset: () => {
    model.reset();
    renderAll();
    log('收到中继会话重置广播：模型恢复初始种子并重新发布 doc-a 快照 v1', 'warn');
  },
});

renderAll();
log('文档界面就绪：权威模型已播种 doc-a/doc-b，初始快照已发布', 'ok');
