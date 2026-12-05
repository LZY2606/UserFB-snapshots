/**
 * Browser UI for the offline message editor.
 *
 * Imports the very same parser module the server uses, so a syntax error is
 * detected identically on both sides. All network traffic goes to the local
 * server under /api; nothing leaves the machine.
 */

import {parseMessage} from '/core/message-syntax.mjs';

const LANGUAGE_ORDER = ['en', 'zh'];
const DEFAULT_SAMPLES = {n: 2, count: 2, who: 'Ann', release: 'Beta'};

const state = {
  messages: [],
  currentId: null,
  message: null,
  baseRevision: null,
  samples: {...DEFAULT_SAMPLES},
  renamePreview: null,
  renameTimer: null,
};

const els = {
  list: document.getElementById('message-list'),
  workspace: document.getElementById('workspace'),
  empty: document.getElementById('empty-state'),
  name: document.getElementById('message-name'),
  revision: document.getElementById('revision-label'),
  banner: document.getElementById('status-banner'),
  from: document.getElementById('rename-from'),
  to: document.getElementById('rename-to'),
  options: document.getElementById('variable-options'),
  previewRename: document.getElementById('btn-preview-rename'),
  applyRename: document.getElementById('btn-apply-rename'),
  renameResult: document.getElementById('rename-result'),
  submit: document.getElementById('btn-submit'),
  reopen: document.getElementById('btn-reopen'),
  undo: document.getElementById('btn-undo'),
};

const pane = (language) => ({
  article: document.querySelector(`article.pane[data-language="${language}"]`),
  editor: document.getElementById(`editor-${language}`),
  overlay: document.getElementById(`overlay-${language}`),
  meta: document.getElementById(`meta-${language}`),
  problems: document.getElementById(`problems-${language}`),
  preview: document.getElementById(`preview-${language}`),
  previewSource: document.getElementById(`preview-source-${language}`),
  samples: document.getElementById(`samples-${language}`),
  discard: document.querySelector(`button[data-discard="${language}"]`),
});
const panes = {en: pane('en'), zh: pane('zh')};

/* ------------------------------------------------------------------ helpers */

async function api(path, {method = 'GET', body} = {}) {
  const response = await fetch(path, {
    method,
    headers: body === undefined ? {} : {'content-type': 'application/json'},
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  let data = null;
  try {
    data = await response.json();
  } catch {
    data = null;
  }
  if (!response.ok || !data || data.ok === false) {
    const error = new Error((data && data.message) || `请求失败 (${response.status})`);
    error.status = response.status;
    error.code = data && data.code;
    error.failures = data && data.failures;
    error.currentRevision = data && data.currentRevision;
    throw error;
  }
  return data;
}

function showBanner(kind, message) {
  els.banner.hidden = message === null;
  if (message === null) {
    els.banner.textContent = '';
    delete els.banner.dataset.kind;
    return;
  }
  els.banner.dataset.kind = kind;
  els.banner.textContent = message;
}

function describeApiFailure(error) {
  const lines = [error.message];
  if (error.failures) {
    for (const failure of error.failures) {
      const where = failure.language ? `[${failure.language}] ` : '';
      lines.push(`${where}${failure.message || failure.reason}`);
      if (failure.errors) {
        for (const item of failure.errors) {
          lines.push(`  · ${item.message} (第 ${item.line} 行，第 ${item.column} 列)`);
        }
      }
      if (failure.targetReferences && failure.targetReferences.length) {
        lines.push(
          `  · 已存在 ${failure.targetReferences.length} 处目标变量引用，合并会被拒绝`,
        );
      }
    }
  }
  return lines.join('\n');
}

/* -------------------------------------------------------------------- load */

async function loadMessageList() {
  try {
    const data = await api('/api/messages');
    state.messages = data.messages;
    renderMessageList();
  } catch (error) {
    showBanner('error', `无法读取消息列表：${error.message}`);
  }
}

function renderMessageList() {
  els.list.innerHTML = '';
  for (const item of state.messages) {
    const li = document.createElement('li');
    const button = document.createElement('button');
    button.type = 'button';
    button.dataset.id = item.id;
    button.textContent = item.name;
    if (item.draft) {
      const dot = document.createElement('span');
      dot.className = 'draft-dot';
      dot.textContent = '● 草稿';
      button.append(dot);
    }
    if (item.id === state.currentId) button.setAttribute('aria-current', 'true');
    button.addEventListener('click', () => openMessage(item.id));
    li.append(button);
    els.list.append(li);
  }
}

async function openMessage(id, {keepBanner = false} = {}) {
  state.currentId = id;
  renderMessageList();
  if (!keepBanner) {
    els.empty.hidden = false;
    els.empty.textContent = '正在载入…';
  }
  try {
    const data = await api(`/api/messages/${encodeURIComponent(id)}`);
    applyLoadedMessage(data.message);
    if (!keepBanner) showBanner(null);
  } catch (error) {
    showBanner('error', `无法读取消息：${error.message}`);
  }
}

function applyLoadedMessage(message) {
  state.message = message;
  state.baseRevision = message.revision;
  state.renamePreview = null;
  els.renameResult.hidden = true;
  els.applyRename.disabled = true;
  els.workspace.hidden = false;
  els.empty.hidden = true;
  els.name.textContent = message.name;
  els.revision.textContent = `revision ${message.revision}`;
  els.undo.disabled = !message.canUndo;

  for (const language of LANGUAGE_ORDER) {
    const lang = message.languages[language];
    const p = panes[language];
    // The committed text is the editing base. A saved draft, if any, takes
    // precedence so reopening reproduces exactly what the user was typing.
    p.editor.value = lang.draft ? lang.draft.text : lang.committed.text;
    p.editor.dataset.revision = String(message.revision);
    p.samples.innerHTML = '';
    for (const name of collectVariables(lang.committed.text)) {
      addSampleInput(p, name);
    }
    refreshPane(language);
  }
  refreshVariableOptions();
}

function collectVariables(text) {
  const parsed = parseMessage(text);
  return parsed.variables;
}

function addSampleInput(p, name) {
  if ([...p.samples.querySelectorAll('input')].some((input) => input.dataset.name === name)) {
    return;
  }
  if (p.samples.querySelector('.placeholder-label') === null && p.samples.children.length === 0) {
    const label = document.createElement('span');
    label.className = 'placeholder-label';
    label.textContent = '示例值：';
    p.samples.append(label);
  }
  const label = document.createElement('label');
  label.textContent = name;
  const input = document.createElement('input');
  input.type = 'text';
  input.dataset.name = name;
  input.value = state.samples[name] ?? '';
  input.addEventListener('input', () => {
    state.samples[name] = input.value;
    refreshPreviewOnly();
  });
  label.append(input);
  p.samples.append(label);
}

/* -------------------------------------------------------- pane re-rendering */

function refreshPane(language) {
  const p = panes[language];
  const text = p.editor.value;
  const lang = state.message?.languages?.[language];
  const parsed = parseMessage(text, {locale: lang?.locale || language});

  p.article.dataset.invalid = String(!parsed.valid);

  // Translation text and literals are shown but never editable through the
  // rename path; invalid ranges are underlined in the overlay.
  const marks = [];
  for (const error of parsed.errors) {
    marks.push({start: error.start, end: Math.max(error.end, error.start + 1), kind: 'error'});
  }
  if (state.renamePreview && state.renamePreview.languages?.[language]) {
    const impact = state.renamePreview.languages[language];
    for (const ref of impact.affected || []) {
      marks.push({start: ref.start, end: ref.end, kind: 'ref'});
    }
    for (const ref of impact.targetReferences || []) {
      marks.push({start: ref.start, end: ref.end, kind: 'target'});
    }
  }
  renderOverlay(p.overlay, text, marks);

  // Problems list.
  p.problems.innerHTML = '';
  if (!parsed.valid) {
    for (const error of parsed.errors) {
      const div = document.createElement('div');
      div.className = 'problem';
      const message = document.createElement('span');
      message.textContent = `${error.message} `;
      const range = document.createElement('span');
      range.className = 'caret-note';
      range.textContent = `(${formatRange(error)})`;
      div.append(message, range);
      p.problems.append(div);
    }
    p.problems.append(
      makeProblem(
        'warn',
        '草稿已保留。预览仍使用最近一次有效版本，修正语法后可提交。',
      ),
    );
  } else if (lang && lang.draft && lang.draft.parsed.valid === false) {
    p.problems.append(
      makeProblem('warn', '服务器保存的草稿语法无效；当前编辑框已修正。重新打开前需要提交或丢弃草稿。'),
    );
  } else if (parsed.valid) {
    p.problems.append(makeProblem('ok', '语法有效'));
  }

  p.meta.textContent = `revision ${state.message?.revision ?? '—'} · ${
    lang ? lang.label : language
  } · 变量：${parsed.variables.length ? parsed.variables.join(', ') : '无'}`;

  // Preview always uses the most recent valid text. The current buffer when it
  // parses, otherwise the server-provided last valid text.
  let previewText = null;
  let previewSource = '';
  if (parsed.valid) {
    previewText = text;
    previewSource = '当前有效草稿';
  } else if (lang && typeof lang.previewText === 'string') {
    previewText = lang.previewText;
    previewSource =
      lang.previewText === lang.committed.text ? '已提交版本' : '最近一次有效草稿';
  }
  p.previewSource.textContent = previewText === null ? '' : `（${previewSource}）`;
  renderPreview(p.preview, previewText, lang?.locale || language);
  refreshVariableOptions();
}

function refreshPreviewOnly() {
  for (const language of LANGUAGE_ORDER) {
    const p = panes[language];
    const lang = state.message?.languages?.[language];
    const parsed = parseMessage(p.editor.value, {locale: lang?.locale || language});
    const previewText = parsed.valid ? p.editor.value : lang?.previewText;
    if (previewText) renderPreview(p.preview, previewText, lang?.locale || language);
  }
}

function makeProblem(kind, text) {
  const div = document.createElement('div');
  div.className = `problem ${kind}`;
  div.textContent = text;
  return div;
}

function formatRange(item) {
  if (item.line === item.endLine) {
    return `第 ${item.line} 行，第 ${item.column}–${item.endColumn} 列，范围 ${item.start}–${item.end}`;
  }
  return `第 ${item.line}:${item.column} – 第 ${item.endLine}:${item.endColumn}，范围 ${item.start}–${item.end}`;
}
/**
 * Paint highlight spans behind the transparent textarea. We rebuild the
 * overlay as one absolutely positioned string, preserving every character so
 * the spacing matches the textarea exactly.
 */
function renderOverlay(overlay, text, marks) {
  overlay.innerHTML = '';
  if (marks.length === 0) {
    overlay.textContent = text.endsWith('\n') ? `${text} ` : text;
    return;
  }
  const sorted = [...marks]
    .filter((mark) => mark.start < text.length)
    .sort((a, b) => a.start - b.start || b.end - a.end);
  let cursor = 0;
  const container = document.createElement('span');
  for (const mark of sorted) {
    const start = Math.max(cursor, mark.start);
    const end = Math.min(text.length, Math.max(mark.end, start + 1));
    if (start > cursor) {
      container.append(document.createTextNode(text.slice(cursor, start)));
    }
    const span = document.createElement('span');
    span.className = `mark mark-${mark.kind}`;
    span.textContent = text.slice(start, end);
    container.append(span);
    cursor = end;
  }
  if (cursor < text.length) container.append(document.createTextNode(text.slice(cursor)));
  // Trailing newline handling keeps the overlay the same height as the textarea.
  container.append(document.createTextNode(text.endsWith('\n') ? ' ' : ''));
  overlay.append(container);
}

/**
 * Render preview text without executing any markup. Placeholders and literals
 * are detected through the already-parsed AST, then rendered as spans, so a
 * stray `<script>` in a translated string stays literal text.
 */
function renderPreview(container, text, locale) {
  container.innerHTML = '';
  if (text === null || text === undefined) {
    container.textContent = '（尚无有效版本）';
    return;
  }
  const parsed = parseMessage(text, {locale});
  if (!parsed.valid) {
    container.textContent = '（最近一次有效版本不可用）';
    return;
  }
  container.append(renderMessageNode(parsed.ast, state.samples, locale));
}

function renderMessageNode(node, samples, locale) {
  const fragment = document.createDocumentFragment();
  for (const child of node.children || []) {
    if (child.type === 'text') {
      fragment.append(document.createTextNode(child.value));
      continue;
    }
    if (child.type === 'literal') {
      const span = document.createElement('span');
      span.className = 'preview-literal';
      span.textContent = child.value;
      fragment.append(span);
      continue;
    }
    if (child.type === 'argument') {
      const span = document.createElement('span');
      span.className = 'preview-var';
      const value = samples[child.name];
      span.textContent = value === undefined ? `{${child.name}}` : String(value);
      fragment.append(span);
      continue;
    }
    if (child.type === 'plural') {
      const raw = samples[child.name];
      const count = raw === undefined || raw === '' ? 1 : Number(raw);
      const branch = selectPreviewBranch(child, Number.isFinite(count) ? count : 1, locale);
      if (branch) fragment.append(renderMessageNode(branch.body, samples, locale));
      continue;
    }
  }
  return fragment;
}

function selectPreviewBranch(plural, count, locale) {
  for (const branch of plural.branches) {
    if (
      branch.selector.kind === 'exact' &&
      branch.selector.value !== null &&
      branch.selector.value === count
    ) {
      return branch;
    }
  }
  let category = 'other';
  try {
    category = new Intl.PluralRules(locale || 'en').select(count);
  } catch {
    category = 'other';
  }
  return (
    plural.branches.find(
      (branch) => branch.selector.kind === 'category' && branch.selector.name === category,
    ) ||
    plural.branches.find(
      (branch) => branch.selector.kind === 'category' && branch.selector.name === 'other',
    ) ||
    plural.branches[plural.branches.length - 1] ||
    null
  );
}

/* ----------------------------------------------------------- rename preview */

function refreshVariableOptions() {
  const names = new Set();
  for (const language of LANGUAGE_ORDER) {
    const text = panes[language].editor.value;
    const parsed = parseMessage(text);
    for (const name of parsed.variables) names.add(name);
  }
  els.options.innerHTML = '';
  for (const name of [...names].sort()) {
    const option = document.createElement('option');
    option.value = name;
    els.options.append(option);
  }
}

function scheduleRenamePreview() {
  clearTimeout(state.renameTimer);
  state.renameTimer = setTimeout(() => requestRenamePreview(), 250);
}

async function requestRenamePreview() {
  const from = els.from.value.trim();
  const to = els.to.value.trim();
  state.renamePreview = null;
  if (!from || !to || from === to) {
    els.renameResult.hidden = true;
    els.applyRename.disabled = true;
    refreshAllPanes();
    return;
  }
  const languages = {};
  for (const language of LANGUAGE_ORDER) languages[language] = panes[language].editor.value;
  try {
    const data = await api('/api/rename-preview', {method: 'POST', body: {from, to, languages}});
    state.renamePreview = data;
    renderRenameResult(data);
  } catch (error) {
    showBanner('error', `无法检查重命名：${error.message}`);
    els.renameResult.hidden = true;
    els.applyRename.disabled = true;
  }
  refreshAllPanes();
}

function renderRenameResult(data) {
  els.renameResult.hidden = false;
  els.renameResult.innerHTML = '';
  let allOk = true;
  for (const language of LANGUAGE_ORDER) {
    const lang = data.languages[language];
    const block = document.createElement('div');
    block.className = 'rename-lang';
    if (!lang.ok) {
      allOk = false;
      block.dataset.state = lang.reason === 'invalid-syntax' ? 'invalid' : 'conflict';
      const title = document.createElement('h4');
      title.textContent = `${language.toUpperCase()} · ${lang.reason === 'merge' ? '拒绝：参数合并' : lang.reason === 'invalid-syntax' ? '语法无效' : '无法重命名'}`;
      block.append(title);
      const reason = document.createElement('p');
      reason.className = 'hint';
      reason.textContent = lang.message || '';
      block.append(reason);
      if (lang.errors) {
        for (const error of lang.errors) {
          const line = document.createElement('p');
          line.className = 'problem';
          line.textContent = `${error.message}（${formatRange(error)}）`;
          block.append(line);
        }
      }
    } else {
      block.dataset.state = 'ok';
      const title = document.createElement('h4');
      title.textContent = `${language.toUpperCase()} · 将修改 ${lang.affected.length} 处语法引用`;
      block.append(title);
      const list = document.createElement('ol');
      list.className = 'rename-impact';
      for (const ref of lang.affected) {
        const item = document.createElement('li');
        item.textContent = `${ref.kind === 'plural' ? 'plural 参数' : '占位符'} ${ref.name} · 路径 ${
          ref.path || '根'
        } · 第 ${ref.line} 行第 ${ref.column} 列 · 范围 ${ref.start}–${ref.end} · ${ref.context}`;
        list.append(item);
      }
      block.append(list);
      const after = document.createElement('p');
      after.className = 'hint';
      after.textContent = `预览结果：${lang.after}`;
      block.append(after);
    }
    els.renameResult.append(block);
  }
  els.applyRename.disabled = !allOk;
  if (!allOk) {
    els.applyRename.title = '存在冲突或语法错误，不能执行重命名';
  } else {
    els.applyRename.title = '两个文件将同时写入';
  }
}

/* ----------------------------------------------------------------- actions */

let draftTimers = {en: null, zh: null};

async function saveDraft(language) {
  const text = panes[language].editor.value;
  try {
    const data = await api(
      `/api/messages/${encodeURIComponent(state.currentId)}/draft/${language}`,
      {
        method: 'PUT',
        body: {text, fromRevision: state.baseRevision},
      },
    );
    state.baseRevision = data.revision;
    if (state.message) state.message.revision = data.revision;
    els.revision.textContent = `revision ${data.revision}`;
    const lang = state.message?.languages?.[language];
    if (lang) {
      lang.draft = {text: data.draft.text, parsed: data.draft.parsed};
      // Even an invalid draft returns the last valid text for preview.
      lang.previewText = data.previewText;
      if (typeof data.savedAt === 'string') lang.draft.savedAt = data.savedAt;
    }
  } catch (error) {
    showBanner('error', `保存草稿失败：${describeApiFailure(error)}`);
  }
}

function scheduleDraftSave(language) {
  // Each editor keeps its own debounce so typing in one language cannot cancel
  // the pending save of the other.
  clearTimeout(draftTimers[language]);
  draftTimers[language] = setTimeout(() => {
    draftTimers[language] = null;
    saveDraft(language);
  }, 500);
}

function flushDraftSave(language) {
  if (draftTimers[language] !== null) {
    clearTimeout(draftTimers[language]);
    draftTimers[language] = null;
    saveDraft(language);
  }
}

async function submit() {
  // Persist the editor buffers first so submit always commits what the user
  // sees, even if they click within the draft debounce window.
  for (const language of LANGUAGE_ORDER) await flushDraftSave(language);
  const languages = {};
  for (const language of LANGUAGE_ORDER) {
    languages[language] = {text: panes[language].editor.value, fromRevision: state.baseRevision};
  }
  try {
    const data = await api(`/api/messages/${encodeURIComponent(state.currentId)}/submit`, {
      method: 'POST',
      body: {languages},
    });
    showBanner('ok', `已提交 revision ${data.revision}，两个语言文件都已写入。`);
    await openMessage(state.currentId, {keepBanner: true});
  } catch (error) {
    showBanner('rejected', `提交被拒绝：\n${describeApiFailure(error)}`);
  }
}

async function applyRename() {
  const from = els.from.value.trim();
  const to = els.to.value.trim();
  if (!from || !to) return;
  for (const language of LANGUAGE_ORDER) await flushDraftSave(language);
  const languages = {};
  for (const language of LANGUAGE_ORDER) {
    languages[language] = {text: panes[language].editor.value, fromRevision: state.baseRevision};
  }
  try {
    const data = await api(`/api/messages/${encodeURIComponent(state.currentId)}/rename`, {
      method: 'POST',
      body: {from, to, languages},
    });
    const total = LANGUAGE_ORDER.reduce(
      (sum, language) => sum + data.files[language].affected.length,
      0,
    );
    showBanner(
      'ok',
      `已将 ${from} 重命名为 ${to}，共修改 ${total} 处语法引用；两个语言文件同时写入（revision ${data.revision}）。`,
    );
    state.renamePreview = null;
    await openMessage(state.currentId, {keepBanner: true});
  } catch (error) {
    showBanner('rejected', `重命名被拒绝，两个文件均未写入：\n${describeApiFailure(error)}`);
    // Keep impacts visible for the losing language.
  }
}

async function undo() {
  try {
    const data = await api(`/api/messages/${encodeURIComponent(state.currentId)}/undo`, {
      method: 'POST',
    });
    showBanner('ok', `已撤销上一次 ${data.reverted}，两个语言文件同时恢复到 revision ${data.revision}。`);
    await openMessage(state.currentId, {keepBanner: true});
  } catch (error) {
    showBanner('warn', `无法撤销：${describeApiFailure(error)}`);
  }
}

async function discardDraft(language) {
  for (const code of LANGUAGE_ORDER) flushDraftSave(code);
  try {
    await api(
      `/api/messages/${encodeURIComponent(state.currentId)}/draft/${language}`,
      {method: 'DELETE'},
    );
    showBanner('warn', `已丢弃 ${language} 草稿，恢复为已提交版本。`);
    await openMessage(state.currentId, {keepBanner: true});
  } catch (error) {
    showBanner('error', `丢弃草稿失败：${describeApiFailure(error)}`);
  }
}

function reopen() {
  if (!state.currentId) return;
  for (const language of LANGUAGE_ORDER) {
    clearTimeout(draftTimers[language]);
    draftTimers[language] = null;
  }
  showBanner('warn', '已重新打开：编辑框与预览都来自服务器保存的状态。');
  openMessage(state.currentId, {keepBanner: true});
}

/* ------------------------------------------------------------------ wiring */

function refreshAllPanes() {
  for (const language of LANGUAGE_ORDER) refreshPane(language);
}

for (const language of LANGUAGE_ORDER) {
  const p = panes[language];
  p.editor.addEventListener('input', () => {
    refreshPane(language);
    scheduleDraftSave(language);
  });
  p.editor.addEventListener('scroll', () => {
    p.overlay.scrollTop = p.editor.scrollTop;
    p.overlay.scrollLeft = p.editor.scrollLeft;
  });
  p.discard.addEventListener('click', () => discardDraft(language));
}

els.from.addEventListener('input', scheduleRenamePreview);
els.to.addEventListener('input', scheduleRenamePreview);
els.previewRename.addEventListener('click', requestRenamePreview);
els.applyRename.addEventListener('click', applyRename);
els.submit.addEventListener('click', submit);
els.undo.addEventListener('click', undo);
els.reopen.addEventListener('click', reopen);

window.addEventListener('beforeunload', (event) => {
  const pending = LANGUAGE_ORDER.some((language) => {
    const lang = state.message?.languages?.[language];
    if (!lang) return false;
    const text = panes[language].editor.value;
    return text !== lang.committed.text && (!lang.draft || text !== lang.draft.text);
  });
  if (pending) {
    event.preventDefault();
    event.returnValue = '';
  }
});

loadMessageList().then(() => {
  if (state.messages.length > 0) openMessage(state.messages[0].id);
});
