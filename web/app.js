/* 补丁审阅器前端：只负责渲染与调用同源 Go API；所有匹配、歧义、
   重叠与写盘判定都在 Go 标准库实现中完成。 */
'use strict';

const HUNK_COLORS = ['#2456d6', '#7a3fb8', '#0e7c86', '#b3541e', '#c0392b', '#4a7c2f'];

const EXAMPLES = {
  'duplicate-paragraph': {
    base: 'examples/duplicate-paragraph/base.conf',
    patch: 'examples/duplicate-paragraph/patch.json',
    work: 'examples/duplicate-paragraph/work.conf',
  },
  'adjacent-hunks': {
    base: 'examples/adjacent-hunks/base.conf',
    patch: 'examples/adjacent-hunks/patch.json',
    work: 'examples/adjacent-hunks/work.conf',
  },
  'mixed-eol': {
    base: 'examples/mixed-eol/base.conf',
    patch: 'examples/mixed-eol/patch.json',
    work: 'examples/mixed-eol/work.conf',
  },
  'overlap-reject': {
    base: 'examples/overlap-reject/base.conf',
    patch: 'examples/overlap-reject/patch.json',
    work: 'examples/overlap-reject/work.conf',
  },
};

const state = {
  plan: null,
  choices: {},          // hunkIndex -> chosen candidate start (1-based work line)
  selectedHunk: 0,
  workTab: 'current',   // 'current' | 'preview'
  currentFile: null,    // /api/file view of the on-disk work copy
  receipt: null,        // last apply receipt
  busy: false,
};

const $ = (id) => document.getElementById(id);

function hunkColor(i) { return HUNK_COLORS[i % HUNK_COLORS.length]; }

function el(tag, cls, text) {
  const node = document.createElement(tag);
  if (cls) node.className = cls;
  if (text !== undefined) node.textContent = text;
  return node;
}

function eolBadge(eol) {
  const label = eol === '\r\n' ? 'CRLF' : eol === '\n' ? 'LF' : '无换行';
  const cls = eol === '\r\n' ? 'eol-crlf' : eol === '\n' ? 'eol-lf' : 'eol-none';
  return el('span', 'eol-badge ' + cls, label);
}

function setMessage(kind, text) {
  const box = $('message');
  box.className = 'message' + (kind ? ' message-' + kind : '');
  box.textContent = text || '';
}

async function api(path, body) {
  const opts = body === undefined ? {} : {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  };
  const res = await fetch(path, opts);
  let data = null;
  try { data = await res.json(); } catch { /* non-json */ }
  if (!res.ok || (data && data.ok === false && data.error)) {
    throw new Error((data && data.error) || ('HTTP ' + res.status));
  }
  return data;
}

function currentRequest() {
  return {
    basePath: $('base-path').value.trim(),
    patchPath: $('patch-path').value.trim(),
    workPath: $('work-path').value.trim(),
    choices: state.choices,
  };
}

function pathsReady() {
  const r = currentRequest();
  return r.basePath && r.patchPath && r.workPath;
}

/* ---------------- 分析与选择 ---------------- */

async function runAnalyze() {
  if (!pathsReady()) {
    setMessage('err', '请先填写基线、补丁、工作副本三个文件路径（或点击内置示例）。');
    return;
  }
  setBusy(true);
  setMessage('info', '正在由 Go 核心建立 LCS 映射并计算候选位置…');
  try {
    const plan = await api('/api/plan', currentRequest());
    state.plan = plan;
    state.receipt = null;
    // 保留仍然有效的选择；失效的选择清掉，强制用户重新选。
    for (const hp of plan.hunkPlans) {
      const chosen = state.choices[hp.index];
      if (chosen !== undefined && !(hp.candidates || []).some((c) => c.start === chosen)) {
        delete state.choices[hp.index];
      }
      if (hp.status === 'resolved' && !hp.chosen && hp.target) {
        // 唯一候选无需记录选择。
      }
    }
    await refreshCurrentFile();
    renderAll();
    if (plan.resolvable) {
      setMessage('ok', '分析完成：所有补丁块均已定位且区间不重叠，可以确认写入。预览行号即写入后的最终行号。');
    } else if ((plan.overlaps || []).length > 0) {
      setMessage('err', '发现区间重叠：整批将被拒绝，请调整选择或补丁后重新分析（当前不会写盘）。');
    } else {
      const amb = plan.hunkPlans.filter((h) => h.status === 'ambiguous').length;
      const bad = plan.hunkPlans.filter((h) => h.status === 'unmatched' || h.status === 'error').length;
      setMessage('info', `分析完成：${amb} 个补丁块存在多个合理位置，请在补丁栏选择；${bad} 个无法定位。确认前不会写盘。`);
    }
  } catch (e) {
    state.plan = null;
    renderAll();
    setMessage('err', '分析失败：' + e.message);
  } finally {
    setBusy(false);
  }
}

async function chooseCandidate(hunkIndex, start) {
  state.choices[hunkIndex] = start;
  state.selectedHunk = hunkIndex;
  setBusy(true);
  try {
    const plan = await api('/api/plan', currentRequest());
    state.plan = plan;
    renderAll();
    const hp = plan.hunkPlans[hunkIndex];
    if (hp && hp.status === 'resolved') {
      setMessage('ok', `补丁块 #${hunkIndex + 1} 已选择工作副本第 ${hp.target.start}–${hp.target.end} 行；预览已按该位置重新计算。`);
    }
  } catch (e) {
    setMessage('err', '重新分析失败：' + e.message);
  } finally {
    setBusy(false);
  }
}

async function refreshCurrentFile() {
  const workPath = $('work-path').value.trim();
  if (!workPath) { state.currentFile = null; return; }
  try {
    state.currentFile = await api('/api/file?path=' + encodeURIComponent(workPath));
  } catch {
    state.currentFile = null;
  }
}

async function applyPatch() {
  if (!state.plan || !state.plan.resolvable) {
    setMessage('err', '当前计划不可应用：请先解决歧义与重叠。');
    return;
  }
  setBusy(true);
  setMessage('info', '正在备份原始工作副本并原子写入…');
  try {
    const rec = await api('/api/apply', currentRequest());
    state.receipt = rec;
    if (!rec.ok) {
      renderAll();
      setMessage('err', '写入被拒绝（未改动文件）：' + (rec.message || rec.code));
      return;
    }
    await refreshCurrentFile();
    state.workTab = 'current';
    renderAll();
    setMessage('ok', `写入成功：已原子更新 ${rec.workPath}；原始字节备份在 ${rec.backupPath}。可点击“撤销上次写入”逐字节恢复。`);
  } catch (e) {
    setMessage('err', '写入失败：' + e.message);
  } finally {
    setBusy(false);
  }
}

async function undoLast() {
  const workPath = $('work-path').value.trim();
  if (!workPath) return;
  setBusy(true);
  setMessage('info', '正在用备份逐字节恢复工作副本…');
  try {
    const rec = await api('/api/undo', { workPath });
    if (!rec.ok) {
      setMessage('err', '撤销失败：' + (rec.message || rec.code));
    } else {
      state.receipt = null;
      delete state.choices;
      state.choices = {};
      await refreshCurrentFile();
      await runAnalyzeKeepMessage();
      state.workTab = 'current';
      renderAll();
      setMessage('ok', '撤销完成：工作副本已恢复为应用前的逐字节内容（行尾与末尾换行均还原）。');
    }
  } catch (e) {
    setMessage('err', '撤销失败：' + e.message);
  } finally {
    setBusy(false);
  }
}

async function runAnalyzeKeepMessage() {
  try {
    const plan = await api('/api/plan', currentRequest());
    state.plan = plan;
  } catch { /* 撤销后刷新失败由渲染兜底 */ }
}

function setBusy(busy) {
  state.busy = busy;
  $('analyze-btn').disabled = busy;
  $('apply-btn').disabled = busy || !(state.plan && state.plan.resolvable);
  $('undo-btn').disabled = busy || !$('work-path').value.trim();
  document.body.style.cursor = busy ? 'progress' : '';
}

/* ---------------- 渲染 ---------------- */

function renderAll() {
  renderHealth();
  renderSummary();
  renderBase();
  renderPatch();
  renderWork();
  renderReceipt();
  $('apply-btn').disabled = state.busy || !(state.plan && state.plan.resolvable);
  $('undo-btn').disabled = state.busy || !$('work-path').value.trim();
}

function renderHealth() {
  const pill = $('health-pill');
  if (state.plan) {
    pill.textContent = 'Go 核心已连接 · 计划就绪';
    pill.className = 'pill pill-ok';
  } else {
    pill.textContent = 'API 已连接';
    pill.className = 'pill pill-ok';
  }
}

function renderSummary() {
  const bar = $('summary-bar');
  const plan = state.plan;
  if (!plan) { bar.hidden = true; bar.innerHTML = ''; return; }
  bar.hidden = false;
  bar.className = 'summary-bar';
  bar.innerHTML = '';
  const total = plan.hunkPlans.length;
  const resolved = plan.hunkPlans.filter((h) => h.status === 'resolved').length;
  const ambiguous = plan.hunkPlans.filter((h) => h.status === 'ambiguous').length;
  const bad = plan.hunkPlans.filter((h) => h.status === 'unmatched' || h.status === 'error').length;

  const addItem = (cls, text) => {
    const s = el('span', 'sum-item ' + cls);
    s.appendChild(el('span', 'sum-dot'));
    s.lastChild.style.background = 'currentColor';
    s.appendChild(document.createTextNode(text));
    bar.appendChild(s);
  };
  addItem('sum-good', `补丁块 ${total} 个 · 已定位 ${resolved}`);
  if (ambiguous) addItem('sum-warn', `歧义 ${ambiguous} 个待选位置`);
  if (bad) addItem('sum-bad', `无法定位 ${bad} 个`);
  if (plan.overlaps.length) {
    const txt = plan.overlaps.map((o) => `#${o.hunks[0] + 1} 与 #${o.hunks[1] + 1} 区间 ${fmtInterval(o.intervals[0])} / ${fmtInterval(o.intervals[1])} 重叠`).join('；');
    addItem('sum-bad', '重叠拒绝：' + txt);
    bar.classList.add('sum-bad');
  } else if (plan.resolvable) {
    addItem('sum-good', '区间互不重叠（含相邻块），可原子写入');
  }
}

function fmtInterval([s, e]) { return s === e ? `第${s}行` : `第${s}–${e}行`; }

function renderBase() {
  const view = $('base-view');
  view.innerHTML = '';
  const plan = state.plan;
  if (!plan) { view.appendChild(el('div', 'empty-hint', '点击“分析并生成预览”后显示基线文件。')); $('base-meta').textContent = ''; return; }
  const hp = plan.hunkPlans[state.selectedHunk];
  const range = hp ? hp.baseInterval : null;
  $('base-meta').textContent = `${plan.base.length} 行 · sha256 ${plan.baseSha256.slice(0, 12)}…`;
  const table = el('div', 'line-table');
  for (const ln of plan.base) {
    const row = el('div', 'line-row');
    const inRange = range && ln.n >= range[0] && ln.n <= range[1];
    if (inRange) row.classList.add('hl-base');
    row.appendChild(el('span', 'ln', String(ln.n)));
    row.appendChild(el('span', 'code', ln.text === '' ? ' ' : ln.text));
    row.appendChild(eolBadge(ln.eol));
    table.appendChild(row);
  }
  view.appendChild(table);
  if (range) {
    const target = view.querySelector('.hl-base');
    if (target) target.scrollIntoView({ block: 'nearest' });
  }
}

function renderWork() {
  const view = $('work-view');
  view.innerHTML = '';
  const plan = state.plan;
  $('tab-current').classList.toggle('tab-active', state.workTab === 'current');
  $('tab-preview').classList.toggle('tab-active', state.workTab === 'preview');
  $('tab-current').setAttribute('aria-selected', String(state.workTab === 'current'));
  $('tab-preview').setAttribute('aria-selected', String(state.workTab === 'preview'));

  if (state.workTab === 'preview') {
    if (!plan || !plan.preview) {
      view.appendChild(el('div', 'empty-hint', '所有补丁块定位且无重叠后，这里显示应用后的预览（行号即最终行号）。'));
      $('work-meta').textContent = '';
      return;
    }
    $('work-meta').textContent = `预览 ${plan.preview.length} 行（初始 ${plan.work.length} 行）· 绿色为补丁新行`;
    const table = el('div', 'line-table');
    for (const pl of plan.preview) {
      const row = el('div', 'line-row');
      row.appendChild(el('span', 'ln', String(pl.n)));
      if (pl.role === 'new') {
        row.classList.add('role-new');
        const marker = el('span', 'hunk-marker hunk-color-' + (pl.hunk % HUNK_COLORS.length), 'H' + (pl.hunk + 1));
        row.appendChild(marker);
      }
      row.appendChild(el('span', 'code', pl.text === '' ? ' ' : pl.text));
      row.appendChild(eolBadge(pl.eol));
      table.appendChild(row);
    }
    view.appendChild(table);
    return;
  }

  // 当前磁盘工作副本：优先用 /api/file 的最新内容（写入/撤销后刷新）。
  const lines = state.currentFile ? state.currentFile.lines : (plan ? plan.work : null);
  if (!lines) {
    view.appendChild(el('div', 'empty-hint', '工作副本将在分析后显示；也可直接填写路径。'));
    $('work-meta').textContent = '';
    return;
  }
  const applied = state.receipt && state.receipt.ok ? state.receipt.finalIntervals : null;
  $('work-meta').textContent = state.currentFile
    ? `${lines.length} 行 · sha256 ${(state.currentFile.sha256 || '').slice(0, 12)}… · 末尾换行：${state.currentFile.eofNewline ? '有' : '无'}`
    : `${lines.length} 行`;

  const table = el('div', 'line-table');
  for (const ln of lines) {
    const row = el('div', 'line-row');
    row.dataset.line = String(ln.n);
    let marked = null;
    if (applied) {
      applied.forEach((c, hi) => {
        if (ln.n >= c.start && ln.n <= c.end) { row.classList.add('applied'); marked = hi; }
      });
    } else if (plan) {
      const hpSel = plan.hunkPlans[state.selectedHunk];
      // 选中块的候选区间（歧义时全部标出，可点击选择）。
      if (hpSel && hpSel.status === 'ambiguous') {
        for (const c of hpSel.candidates || []) {
          if (ln.n >= c.start && ln.n <= c.end) {
            row.classList.add('hl-candidate');
            row.addEventListener('click', () => chooseCandidate(hpSel.index, c.start));
          }
        }
      }
      // 已生效目标区间高亮。
      for (const hp of plan.hunkPlans) {
        if (hp.target && ln.n >= hp.target.start && ln.n <= hp.target.end) {
          if (!row.classList.contains('hl-candidate')) row.classList.add('hl-target');
          marked = hp.index;
        }
      }
    }
    row.appendChild(el('span', 'ln', String(ln.n)));
    if (marked !== null) {
      row.appendChild(el('span', 'hunk-marker hunk-color-' + (marked % HUNK_COLORS.length), 'H' + (marked + 1)));
    }
    row.appendChild(el('span', 'code', ln.text === '' ? ' ' : ln.text));
    row.appendChild(eolBadge(ln.eol));
    table.appendChild(row);
  }
  view.appendChild(table);

  // 滚动到选中块的目标/候选。
  const firstHL = view.querySelector('.hl-target, .hl-candidate, .applied');
  if (firstHL) firstHL.scrollIntoView({ block: 'nearest' });
}

function renderPatch() {
  const view = $('patch-view');
  view.innerHTML = '';
  const plan = state.plan;
  if (!plan) {
    view.appendChild(el('div', 'empty-hint', '补丁块将以卡片形式显示：基线区间、旧行（红）、新行（绿）、LCS 映射与候选位置。'));
    $('patch-meta').textContent = '';
    return;
  }
  $('patch-meta').textContent = `补丁格式 ${plan.patch.format || 'line-patch/1'} · ${plan.hunkPlans.length} 块`;
  plan.hunkPlans.forEach((hp) => {
    const card = el('section', 'hunk-card hunk-color-' + (hp.index % HUNK_COLORS.length) + (state.selectedHunk === hp.index ? ' selected' : ''));

    const head = el('header', 'hunk-head');
    head.appendChild(el('span', 'hunk-index', String(hp.index + 1)));
    head.appendChild(el('span', 'hunk-title', `补丁块 ${hp.index + 1}`));
    head.appendChild(el('span', 'hunk-interval', `基线 ${fmtInterval(hp.baseInterval)}`));
    const badge = el('span', 'badge badge-' + hp.status, statusText(hp.status, hp.chosen));
    head.appendChild(badge);
    head.addEventListener('click', (e) => {
      if (e.target.closest('.cand-btn')) return;
      state.selectedHunk = hp.index;
      renderAll();
    });
    card.appendChild(head);

    const diff = el('div', 'diff-lines');
    hp.old.forEach((t) => diff.appendChild(diffRow('-', t, 'diff-old')));
    hp.new.forEach((t) => diff.appendChild(diffRow('+', t, 'diff-new')));
    card.appendChild(diff);

    const body = el('div', 'hunk-body');
    if (hp.message) body.appendChild(el('div', 'hunk-msg' + (hp.status === 'error' || hp.status === 'unmatched' ? ' err' : ''), hp.message));

    if (hp.alignment && hp.alignment.length) {
      const pairs = hp.alignment.filter((p) => p.base >= hp.baseInterval[0] && p.base <= hp.baseInterval[1]);
      if (pairs.length) {
        const first = pairs[0];
        const last = pairs[pairs.length - 1];
        const map = el('div', 'map-line');
        map.appendChild(document.createTextNode('LCS 映射：基线第 '));
        map.appendChild(el('strong', null, String(first.base)));
        map.appendChild(document.createTextNode(' 行 → 工作第 '));
        map.appendChild(el('strong', null, String(first.work)));
        map.appendChild(document.createTextNode(first.base === last.base ? ' 行' : `–${last.base} 行（区间对应工作第 ${first.work}–${last.work} 行）`));
        body.appendChild(map);
      }
    }

    if (hp.status === 'ambiguous' && hp.candidates && hp.candidates.length) {
      const list = el('div', 'cand-list');
      hp.candidates.forEach((c, ci) => {
        const btn = el('button', 'cand-btn' + (state.choices[hp.index] === c.start ? ' cand-active' : ''));
        btn.type = 'button';
        const prevText = candidatePreview(plan, c);
        btn.appendChild(el('span', 'cand-range', fmtInterval([c.start, c.end])));
        btn.appendChild(el('span', 'cand-preview', prevText));
        if (state.choices[hp.index] === c.start) btn.appendChild(el('span', 'cand-check', '✓ 已选'));
        btn.addEventListener('click', (ev) => { ev.stopPropagation(); chooseCandidate(hp.index, c.start); });
        list.appendChild(btn);
      });
      body.appendChild(list);
      body.appendChild(el('div', 'hunk-msg', '多个位置都符合最优 LCS 映射，请点击选择正确位置；未选择前不会写盘。也可以直接点击右侧工作副本中蓝色高亮的行。'));
    }

    if (hp.target && hp.finalInterval) {
      body.appendChild(el('div', 'final-line', `应用后最终位置：工作副本第 ${hp.finalInterval.start}–${hp.finalInterval.end} 行（与“应用预览”行号一致）`));
    } else if (hp.target && hp.status === 'resolved' && !hp.finalInterval && plan.resolvable) {
      // preview 已生成时 finalInterval 一定存在。
    }
    card.appendChild(body);
    view.appendChild(card);
  });
}

function diffRow(sign, text, cls) {
  const row = el('div', 'diff-row ' + cls);
  row.appendChild(el('span', 'diff-sign', sign));
  row.appendChild(el('span', 'diff-code', text === '' ? ' ' : text));
  return row;
}

function candidatePreview(plan, c) {
  const lines = plan.work || [];
  const parts = [];
  for (let n = c.start; n <= c.end && n <= lines.length; n++) {
    parts.push(lines[n - 1].text);
  }
  return parts.join(' / ');
}

function statusText(status, chosen) {
  switch (status) {
    case 'resolved': return chosen ? '已选择位置' : '已定位';
    case 'ambiguous': return '歧义 · 待选';
    case 'unmatched': return '未匹配';
    case 'error': return '补丁错误';
    default: return status;
  }
}

function renderReceipt() {
  const panel = $('receipt-panel');
  const rec = state.receipt;
  if (!rec || !rec.ok) { panel.hidden = true; panel.innerHTML = ''; return; }
  panel.hidden = false;
  panel.innerHTML = '';
  panel.appendChild(el('h2', null, '写入回执（原子完成）'));
  const grid = el('div', 'receipt-grid');
  const add = (k, v) => {
    const d = el('div');
    d.appendChild(el('span', 'k', k));
    d.appendChild(el('code', null, v || ''));
    grid.appendChild(d);
  };
  add('工作副本', rec.workPath);
  add('写入前 sha256', rec.beforeSha256);
  add('写入后 sha256', rec.afterSha256);
  add('撤销备份', rec.backupPath);
  add('最终区间', (rec.finalIntervals || []).map((c, i) => `H${i + 1}:${fmtInterval([c.start, c.end])}`).join('，'));
  panel.appendChild(grid);
}

/* ---------------- 初始化 ---------------- */

async function loadTree() {
  try {
    const data = await api('/api/tree');
    const list = $('file-list');
    list.innerHTML = '';
    for (const e of data.entries || []) {
      if (e.dir) continue;
      const opt = document.createElement('option');
      opt.value = e.path;
      list.appendChild(opt);
    }
  } catch {
    /* 树加载失败不阻塞手动输入 */
  }
}

function bindEvents() {
  $('analyze-btn').addEventListener('click', runAnalyze);
  $('apply-btn').addEventListener('click', applyPatch);
  $('undo-btn').addEventListener('click', undoLast);
  $('tab-current').addEventListener('click', () => { state.workTab = 'current'; renderWork(); });
  $('tab-preview').addEventListener('click', () => { state.workTab = 'preview'; renderWork(); });
  document.querySelectorAll('[data-example]').forEach((btn) => {
    btn.addEventListener('click', () => {
      const ex = EXAMPLES[btn.dataset.example];
      $('base-path').value = ex.base;
      $('patch-path').value = ex.patch;
      $('work-path').value = ex.work;
      state.choices = {};
      state.receipt = null;
      state.selectedHunk = 0;
      state.workTab = 'current';
      runAnalyze();
    });
  });
  for (const id of ['base-path', 'patch-path', 'work-path']) {
    $(id).addEventListener('change', () => { state.receipt = null; });
  }
}

async function init() {
  bindEvents();
  await loadTree();
  const pill = $('health-pill');
  try {
    const h = await api('/api/health');
    pill.textContent = `本地服务在线 · ${h.root}`;
    pill.className = 'pill pill-ok';
  } catch {
    pill.textContent = '无法连接 Go 服务（请用 go run ./cmd/patchreview serve 启动）';
    pill.className = 'pill pill-err';
    return;
  }
  // 默认载入重复段落示例，打开页面即可看到歧义选位流程。
  const ex = EXAMPLES['duplicate-paragraph'];
  $('base-path').value = ex.base;
  $('patch-path').value = ex.patch;
  $('work-path').value = ex.work;
  runAnalyze();
}

init();
