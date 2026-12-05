import { DraftModel } from '../src/draft-model.mjs';
import { sanitizeHtml, htmlToText } from '../src/sanitize.mjs';

const STORAGE_KEY = 'eml-draft-builder-state-v1';
const $ = (id) => document.getElementById(id);
const model = new DraftModel();

function log(msg) {
  const el = $('status');
  el.textContent = `[${new Date().toLocaleTimeString()}] ${msg}\n` + el.textContent;
}

function fmtSize(n) {
  if (n < 1024) return n + ' B';
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB';
  return (n / 1024 / 1024).toFixed(2) + ' MB';
}

function renderResources() {
  const tbody = $('resource-table').querySelector('tbody');
  tbody.innerHTML = '';
  const select = $('insert-target');
  select.innerHTML = '';
  for (const r of model.state.resources) {
    const tr = document.createElement('tr');

    const tdName = document.createElement('td');
    const nameInput = document.createElement('input');
    nameInput.type = 'text';
    nameInput.value = r.name;
    nameInput.addEventListener('change', () => {
      model.renameResource(r.cid, nameInput.value);
      log(`已重命名为「${nameInput.value}」，正文 cid 引用 ${r.cid} 不变`);
    });
    tdName.append(nameInput);

    const tdCid = document.createElement('td');
    tdCid.textContent = r.cid;
    tdCid.className = 'cid';

    const tdType = document.createElement('td');
    tdType.textContent = r.mediaType;

    const tdSize = document.createElement('td');
    tdSize.textContent = fmtSize(r.bytes.length);

    const tdRole = document.createElement('td');
    const roleSel = document.createElement('select');
    for (const v of ['inline', 'attachment']) {
      const opt = document.createElement('option');
      opt.value = v; opt.textContent = v === 'inline' ? '内联' : '普通附件';
      if (r.role === v) opt.selected = true;
      roleSel.append(opt);
    }
    roleSel.addEventListener('change', () => model.setRole(r.cid, roleSel.value));
    tdRole.append(roleSel);

    const tdOps = document.createElement('td');
    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.textContent = '删除';
    delBtn.addEventListener('click', () => requestRemove(r.cid));
    tdOps.append(delBtn);

    tr.append(tdName, tdCid, tdType, tdSize, tdRole, tdOps);
    tbody.append(tr);

    const opt = document.createElement('option');
    opt.value = r.cid;
    opt.textContent = `${r.name}  (${r.cid})`;
    select.append(opt);
  }
}

function requestRemove(cid) {
  const result = model.removeResource(cid); // 未确认调用
  if (result.removed) {
    renderResources();
    log('资源已删除（正文无引用）');
    return;
  }
  if (result.blocked) {
    // 先列出引用位置，由用户确认后才移除对应图片元素。
    $('ref-count').textContent = String(result.references.length);
    const ul = $('ref-list');
    ul.innerHTML = '';
    for (const ref of result.references) {
      const li = document.createElement('li');
      li.textContent = `第 ${ref.line} 行：${ref.snippet || ref.outerHtml}`;
      ul.append(li);
    }
    const dialog = $('confirm-dialog');
    dialog.returnValue = '';
    dialog.showModal();
    dialog.querySelector('form').onsubmit = () => {};
    dialog.addEventListener('close', function onClose() {
      dialog.removeEventListener('close', onClose);
      if (dialog.returnValue === 'confirm') {
        const done = model.removeResource(cid, { confirm: true });
        renderResources();
        syncEditorFromModel();
        log(done.references.length
          ? `已删除资源并移除 ${done.references.length} 处图片元素`
          : '资源已删除');
      }
    });
  }
}

function syncEditorFromModel() {
  $('to').value = model.state.to;
  $('subject').value = model.state.subject;
  $('text-body').value = model.state.textBody;
  $('html-body').value = model.state.htmlBody;
  renderResources();
  renderPreview();
}

function renderPreview() {
  const iframe = $('preview');
  const doc = iframe.contentDocument;
  doc.open();
  doc.write(`<!doctype html><meta charset="utf-8"><body>${model.state.htmlBody}</body>`);
  doc.close();
}

// ---------- 事件绑定 ----------

$('to').addEventListener('change', (e) => model.setHeaders({ to: e.target.value }));
$('subject').addEventListener('change', (e) => model.setHeaders({ subject: e.target.value }));
$('text-body').addEventListener('change', (e) => model.setText(e.target.value));

$('file-picker').addEventListener('change', async (e) => {
  for (const file of e.target.files) {
    const bytes = new Uint8Array(await file.arrayBuffer());
    const r = model.addResource({
      name: file.name, bytes, mediaType: file.type || 'application/octet-stream',
      role: $('as-attachment').checked ? 'attachment' : 'inline',
    });
    log(`已加入 ${r.name}，分配 Content-ID: ${r.cid}`);
  }
  e.target.value = '';
  renderResources();
});

$('btn-sanitize').addEventListener('click', () => {
  const raw = $('html-body').value;
  model.setHtml(raw);
  $('html-body').value = model.state.htmlBody;
  if (!$('text-body').value.trim()) {
    model.setText(htmlToText(model.state.htmlBody));
    $('text-body').value = model.state.textBody;
  }
  renderPreview();
  log('HTML 已按白名单清洗');
});

$('btn-insert-img').addEventListener('click', () => {
  const cid = $('insert-target').value;
  if (!cid) return log('没有可选图片');
  model.insertImageReference(cid);
  $('html-body').value = model.state.htmlBody;
  renderPreview();
  log(`已插入引用 cid:${cid}`);
});

$('btn-export').addEventListener('click', () => {
  model.setHeaders({ to: $('to').value, subject: $('subject').value });
  model.setText($('text-body').value);
  model.setHtml($('html-body').value);
  const bytes = model.exportEml();
  const blob = new Blob([bytes], { type: 'message/rfc822' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = (model.state.subject || 'draft').replace(/[^\w.-]+/g, '_') + '.eml';
  a.click();
  URL.revokeObjectURL(a.href);
  log(`已导出 ${a.download}（${fmtSize(bytes.length)}），未发送任何邮件`);
});

$('eml-picker').addEventListener('change', async (e) => {
  const file = e.target.files[0];
  if (!file) return;
  try {
    const imported = DraftModel.importEml(new Uint8Array(await file.arrayBuffer()));
    Object.assign(model.state, imported.state);
    syncEditorFromModel();
    log(`已重新导入草稿：${model.state.resources.length} 个资源，文本版与 HTML 版均保留`);
  } catch (err) {
    log('导入失败（只接受本工具导出的子集）：' + err.message);
  }
  e.target.value = '';
});

$('btn-save-local').addEventListener('click', () => {
  localStorage.setItem(STORAGE_KEY, JSON.stringify(model.toJSON()));
  log('草稿（含 Base64 字节）已保存到本机浏览器 localStorage');
});

$('btn-load-local').addEventListener('click', () => {
  const raw = localStorage.getItem(STORAGE_KEY);
  if (!raw) return log('本机没有已保存的草稿');
  const loaded = DraftModel.fromJSON(JSON.parse(raw));
  Object.assign(model.state, loaded.state);
  syncEditorFromModel();
  log('已从本机浏览器读取草稿');
});

renderResources();
log('就绪：离线运行，无账号、无外发。');
