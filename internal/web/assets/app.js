// app.js —— 浏览器界面逻辑。只与本机调试器 JSON API 通信，
// 用户源码仅交给 Go 内置解释器，页面本身不 eval 任何用户代码。
import {
  currentComp,
  compById,
  frameSource,
  frameVersionTable,
  groupBreakpoints,
  statementsOnLine,
  activeVersionMismatch,
  escapeHtml,
  parseReplayScript,
} from './model.js';

const state = {
  snapshot: null,
  selectedFrame: 0,
  selectedFn: '',
  pickerStmt: null,
};

const $ = (id) => document.getElementById(id);

async function api(path, body) {
  const opt = body === undefined
    ? { method: 'GET' }
    : { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) };
  const resp = await fetch(path, opt);
  const data = await resp.json();
  return { status: resp.status, data };
}

function setMsg(el, text, kind) {
  el.textContent = text || '';
  el.className = 'editor-msg' + (kind ? ' ' + kind : '');
}

async function refresh() {
  const { data } = await api('/api/state');
  state.snapshot = data.snapshot;
  if (state.selectedFrame >= state.snapshot.frames.length) {
    state.selectedFrame = state.snapshot.frames.length - 1;
  }
  render();
}

function render() {
  const snap = state.snapshot;
  renderControls(snap);
  renderFrames(snap);
  renderMismatch(snap);
  renderSource(snap);
  renderFunctions(snap);
  renderBreakpoints(snap);
  renderOutput(snap);
}

function renderControls(snap) {
  const pill = $('status-pill');
  pill.textContent = snap.status;
  pill.className = 'pill ' + snap.status;
  $('pause-why').textContent = snap.pauseWhy ? '暂停原因：' + snap.pauseWhy : '';
  const terminated = snap.status !== 'paused';
  for (const id of ['btn-into', 'btn-over', 'btn-out', 'btn-run', 'btn-replace']) {
    $(id).disabled = terminated;
  }
}

function renderFrames(snap) {
  const rows = frameVersionTable(snap);
  const curByFn = new Map();
  for (const c of snap.compilations || []) {
    if (c.current) curByFn.set(c.fnName, c.id);
  }
  $('frames').innerHTML = rows.map((f) => {
    const isOld = f.compId !== 0 && curByFn.get(f.fnName) !== undefined && curByFn.get(f.fnName) !== f.compId;
    const sel = f.index === state.selectedFrame ? 'selected' : '';
    return `<div class="frame-card ${sel} ${isOld ? 'old' : ''}" data-frame="${f.index}">
      <span class="fname">帧 #${f.index} · ${escapeHtml(f.fnName)}</span>
      <span class="ver">${escapeHtml(f.label)}${isOld ? '（旧版本）' : ''}</span>
      <div class="muted small">行 ${f.line} · compId=${f.compId}</div>
    </div>`;
  }).join('');
  $('frames').querySelectorAll('.frame-card').forEach((card) => {
    card.addEventListener('click', () => {
      state.selectedFrame = Number(card.dataset.frame);
      renderSource(state.snapshot);
      renderFrames(state.snapshot);
    });
  });
}

function renderMismatch(snap) {
  const box = $('mismatch');
  const mm = activeVersionMismatch(snap);
  if (mm.length === 0) {
    box.classList.add('hidden');
    return;
  }
  box.classList.remove('hidden');
  box.innerHTML = '⚠ 存在版本错位的存活帧：' + mm.map((m) =>
    `帧 #${m.frameIndex} 仍在执行 <strong>${escapeHtml(m.frameLabel)}</strong>，而全局名 ${escapeHtml(m.fnName)} 已指向 ${escapeHtml(m.currentLabel)}`).join('；')
    + '。这正是“旧调用不会自动变成新代码”：该帧继续用创建它时的函数体。';
}

function renderSource(snap) {
  const frame = snap.frames[state.selectedFrame];
  if (!frame) {
    $('source-view').textContent = '（无栈帧）';
    $('frame-meta').textContent = '';
    $('vars-view').innerHTML = '';
    return;
  }
  const fs = frameSource(snap, frame);
  $('frame-meta').innerHTML = `帧 #${frame.index} · 实际版本 <strong>${escapeHtml(fs.label)}</strong>`
    + (fs.isMain ? '（初始整程序源码）' : '')
    + ` · 当前行 ${frame.line}:${frame.col}`;

  const comp = frame.compId === 0 ? null : compById(snap, frame.compId);
  const breakable = new Map(); // line -> stmt refs
  for (const s of comp?.stmts || []) {
    if (!breakable.has(s.line)) breakable.set(s.line, []);
    breakable.get(s.line).push(s);
  }
  const bpByLine = new Map();
  for (const bp of snap.breakpoints || []) {
    if (bp.compId !== frame.compId) continue;
    if (!bpByLine.has(bp.line)) bpByLine.set(bp.line, []);
    bpByLine.get(bp.line).push(bp);
  }

  $('source-view').innerHTML = fs.lines.map((text, i) => {
    const line = i + 1;
    const isBreakable = breakable.has(line);
    const isHit = frame.line === line;
    const dots = (bpByLine.get(line) || []).map((bp) =>
      bp.state === 'suspended'
        ? '<span class="bp-dot" title="悬置断点">◌</span>'
        : '<span class="bp-dot" title="活动断点">●</span>').join('');
    return `<div class="code-line ${isBreakable ? 'breakable' : ''} ${isHit ? 'hit' : ''}" data-line="${line}">
      <span class="ln">${line}</span>
      <span>${dots || '<span class="bp-none"></span>'}</span>
      <span class="code">${escapeHtml(text)}</span>
    </div>`;
  }).join('');

  $('source-view').querySelectorAll('.code-line.breakable .ln').forEach((ln) => {
    ln.addEventListener('click', () => onLineClick(Number(ln.parentElement.dataset.line), comp));
  });

  $('vars-view').innerHTML = (frame.scopes || []).map((sc) => {
    const vars = (sc.vars || []).map((v) =>
      `<div class="var-row"><span class="var-name">${escapeHtml(v.name)}</span><span class="var-val">${escapeHtml(v.value)} <span class="muted small">(${v.kind})</span></span></div>`).join('');
    return `<div class="scope-block"><div class="scope-kind">${escapeHtml(sc.kind)}</div>${vars || '<div class="muted small">（无变量）</div>'}</div>`;
  }).join('');
}

async function onLineClick(line, comp) {
  if (!comp) return;
  const stmts = statementsOnLine(comp, line);
  if (stmts.length === 1) {
    const existing = (state.snapshot.breakpoints || []).find(
      (bp) => bp.compId === comp.id && bp.line === line && bp.state !== 'suspended');
    if (existing) {
      await api('/api/breakpoints/remove', { bpId: existing.id });
    } else {
      await api('/api/breakpoints', { compId: comp.id, stmt: stmts[0].stmt });
    }
    await refresh();
    return;
  }
  // 一行多语句：必须让用户明确选择，不擅自挑一条。
  const box = $('bp-confirm');
  box.classList.remove('hidden');
  box.innerHTML = `<div>第 ${line} 行有多条语句，请明确选择要绑定断点的一条：</div>`
    + stmts.map((s) => `<button type="button" data-stmt="${s.stmt}">${escapeHtml(s.kind)} · ${escapeHtml(s.lineText)}</button>`).join(' ');
  box.querySelectorAll('button').forEach((btn) => {
    btn.addEventListener('click', async () => {
      await api('/api/breakpoints', { compId: comp.id, stmt: Number(btn.dataset.stmt) });
      box.classList.add('hidden');
      await refresh();
    });
  });
}

function renderFunctions(snap) {
  const names = [...new Set((snap.compilations || []).map((c) => c.fnName))].sort();
  if (!state.selectedFn || !names.includes(state.selectedFn)) state.selectedFn = names[0] || '';
  const sel = $('fn-select');
  sel.innerHTML = names.map((n) => `<option value="${escapeHtml(n)}" ${n === state.selectedFn ? 'selected' : ''}>${escapeHtml(n)}</option>`).join('');

  const versions = (snap.compilations || []).filter((c) => c.fnName === state.selectedFn);
  $('version-chips').innerHTML = versions.map((c) =>
    `<span class="chip ${c.current ? 'current' : ''}">${escapeHtml(c.label)}${c.current ? '（当前全局绑定）' : ''}</span>`).join('');

  const cur = currentComp(snap, state.selectedFn);
  if (cur && document.activeElement !== $('editor')) {
    const [start, end] = cur.spanLines;
    $('editor').value = cur.lines.slice(start - 1, end).join('\n');
  }
}

function renderBreakpoints(snap) {
  const { active, suspended } = groupBreakpoints(snap);
  const item = (bp) => {
    const note = bp.note ? `<div class="bp-note">${escapeHtml(bp.note)}</div>` : '';
    const target = bp.state === 'suspended' ? compById(snap, bp.targetCompId) : null;
    let candidates = '';
    if (bp.state === 'suspended') {
      candidates = `<div class="bp-candidates">` + (bp.candidates || []).map((s) =>
        `<button type="button" data-bp="${bp.id}" data-stmt="${s.stmt}">绑定到第 ${s.line} 行 · ${escapeHtml(s.kind)} · ${escapeHtml(s.lineText)}</button>`).join(' ')
        + ` <button type="button" class="warn" data-bp="${bp.id}" data-stmt="0">删除该断点</button></div>`;
    }
    return `<div class="bp-item ${bp.state}">
      <strong>#${bp.id} ${escapeHtml(bp.fnName)}</strong>
      <span class="bp-state ${bp.state}">${bp.state === 'suspended' ? '悬置（待确认）' : '活动'}</span>
      <div class="muted small">版本 v${bp.version} · 第 ${bp.line} 行 · 语句 ${bp.stmt} · 路径 ${escapeHtml(bp.path || '?')}${target ? ' → 目标 ' + escapeHtml(target.label) : ''}</div>
      ${note}${candidates}
      ${bp.state === 'active' ? `<button type="button" data-remove="${bp.id}">移除</button>` : ''}
    </div>`;
  };
  const all = [...suspended, ...active];
  $('bp-list').innerHTML = all.length ? all.map(item).join('') : '<div class="muted small">暂无断点</div>';

  $('bp-list').querySelectorAll('button[data-remove]').forEach((btn) =>
    btn.addEventListener('click', async () => {
      await api('/api/breakpoints/remove', { bpId: Number(btn.dataset.remove) });
      await refresh();
    }));
  $('bp-list').querySelectorAll('button[data-stmt]').forEach((btn) =>
    btn.addEventListener('click', async () => {
      await api('/api/breakpoints/confirm', { bpId: Number(btn.dataset.bp), stmt: Number(btn.dataset.stmt) });
      await refresh();
    }));
}

function renderOutput(snap) {
  $('output').textContent = (snap.output || []).join('\n') + (snap.runtimeError ? '\n[错误] ' + snap.runtimeError.msg : '');
}

// ---- 控件事件 ----
for (const [id, mode] of [['btn-into', 'into'], ['btn-over', 'over'], ['btn-out', 'out'], ['btn-run', 'run']]) {
  $(id).addEventListener('click', async () => {
    const { data } = await api('/api/step', { mode });
    if (!data.ok) setMsg($('editor-msg'), data.error, 'err');
    await refresh();
  });
}

$('btn-reset').addEventListener('click', async () => {
  let source = defaultInitialSource();
  const pasted = safeInitial();
  if (pasted) source = pasted;
  const { data } = await api('/api/reset', { source });
  if (!data.ok) alert('重置被拒绝：' + data.error);
  await refresh();
});

function safeInitial() {
  try { return parseReplayScript($('replay-box').value).initial; } catch { return null; }
}
function defaultInitialSource() {
  // 直接用当前主帧源码作为重置来源。
  const main = state.snapshot.frames.find((f) => f.compId === 0);
  return main ? main.source : '';
}

$('fn-select').addEventListener('change', (e) => {
  state.selectedFn = e.target.value;
  renderFunctions(state.snapshot);
});

$('btn-check').addEventListener('click', async () => {
  const { data } = await api('/api/check-source', { name: state.selectedFn, source: $('editor').value });
  if (data.ok) setMsg($('editor-msg'), `草稿可编译：${data.label}，参数 ${data.arity} 个，语句 ${data.statements} 条。尚未发布，当前程序不受影响。`, 'ok');
  else setMsg($('editor-msg'), '草稿被拒绝（当前程序不变）：' + data.error, 'err');
});

$('btn-replace').addEventListener('click', async () => {
  const { data } = await api('/api/replace', { name: state.selectedFn, source: $('editor').value });
  if (!data.ok) {
    setMsg($('editor-msg'), '替换被拒绝，当前程序继续运行旧版本：' + data.error, 'err');
  } else {
    const r = data.extra.report;
    setMsg($('editor-msg'), `已发布 ${r.newLabel}。自动迁移断点 ${r.migrated.length} 个，悬置 ${r.suspended.length} 个；存活旧帧：${(r.activeFrames || []).join(', ') || '无'}。`, 'ok');
  }
  await refresh();
});

$('btn-actions').addEventListener('click', async () => {
  const { data } = await api('/api/actions');
  $('replay-box').value = JSON.stringify(data.script, null, 2);
  setMsg($('replay-msg'), `已导出 ${data.actions.length} 个动作。`, 'ok');
});

$('btn-download').addEventListener('click', () => {
  const blob = new Blob([$('replay-box').value || '{}'], { type: 'application/json' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = 'replay.json';
  a.click();
  URL.revokeObjectURL(url);
});

$('btn-replay').addEventListener('click', async () => {
  let script;
  try {
    script = parseReplayScript($('replay-box').value);
  } catch (e) {
    setMsg($('replay-msg'), '重放失败：' + e.message, 'err');
    return;
  }
  const { data } = await api('/api/replay', { script });
  if (!data.ok) setMsg($('replay-msg'), '重放失败：' + data.error, 'err');
  else {
    setMsg($('replay-msg'), `重放完成，共重演 ${data.extra.actions.length} 个动作。`, 'ok');
    await refresh();
  }
});

refresh().catch((e) => {
  document.body.innerHTML = '<pre style="padding:24px;color:#ef6f6f">初始化失败：' + escapeHtml(String(e)) + '</pre>';
});
