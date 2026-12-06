// Browser client for the borrow-graph editor. Plain ES modules, no build
// step and no external services: it only talks to the local Go server.
//
// The editor holds the same JSON shape as materials/borrow-program.json:
//
//   {"flags":["b"], "program":["own A", ..., {"if":"b","then":[...],...}]}
//
// The Go checker is the single source of truth for the language; this file
// never re-implements instruction semantics.
//
// Witnesses are hash-bound: every trace/replay call sends the programHash
// returned by the last check. If the editor changed in the meantime, the
// server answers 409 "stale witness" and nothing is replayed against the
// new instruction text.

const api = {
  async post(path, body) {
    const res = await fetch(path, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    });
    let data = null;
    try {
      data = await res.json();
    } catch {
      data = null;
    }
    if (!res.ok) {
      const err = new Error((data && data.error) || `HTTP ${res.status}`);
      err.status = res.status;
      err.stale = Boolean(data && data.stale);
      throw err;
    }
    return data;
  },
};

const EXAMPLES = {
  shared: {
    label: '正常共享',
    body: {
      flags: ['b'],
      program: [
        'own A',
        'shared A as r',
        'shared A as s',
        'read r',
        'read A',
        'end r',
        'read s',
      ],
    },
  },
  reborrow: {
    label: '重借用冻结',
    body: {
      flags: ['b'],
      program: [
        'own A',
        'mut A as p',
        'mut p as c',
        'write p',
        'read c',
        'end c',
        'write p',
      ],
    },
  },
  branch: {
    label: '相关分支',
    body: {
      flags: ['b'],
      program: [
        'own A',
        { if: 'b', then: ['shared A as r'], else: ['mut A as r'] },
        'write r',
        'end r',
      ],
    },
  },
  recovery: {
    label: '分支不误报',
    body: {
      flags: ['b'],
      program: [
        'own A',
        'own B',
        { if: 'b', then: ['mut A as r'], else: ['mut B as r'] },
        { if: 'b', then: ['write B'], else: ['write A'] },
        'end r',
      ],
    },
  },
};

const els = {
  program: document.getElementById('programInput'),
  gutter: document.getElementById('gutter'),
  check: document.getElementById('checkBtn'),
  status: document.getElementById('status'),
  summary: document.getElementById('summary'),
  diagList: document.getElementById('diagList'),
  diagDetail: document.getElementById('diagDetail'),
  assignmentSelect: document.getElementById('assignmentSelect'),
  prev: document.getElementById('prevStep'),
  next: document.getElementById('nextStep'),
  reset: document.getElementById('resetStep'),
  stepLabel: document.getElementById('stepLabel'),
  traceSteps: document.getElementById('traceSteps'),
  graph: document.getElementById('graph'),
  stateNote: document.getElementById('stateNote'),
  pathRows: document.getElementById('pathRows'),
  tabs: document.getElementById('tabs'),
};

const ui = {
  result: null,      // last /api/check response
  hash: '',          // programHash of the checked program
  checkedRaw: '',    // editor text at check time
  trace: null,       // concrete trace for the selected assignment
  traceIndex: -1,
  assignment: -1,
};

// ---------------------------------------------------------------------------
// Editor plumbing
// ---------------------------------------------------------------------------

function readEditor() {
  const text = els.program.value;
  let parsed;
  try {
    parsed = JSON.parse(text);
  } catch (err) {
    throw new Error(`编辑区必须是 JSON：${err.message}`);
  }
  if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
    throw new Error('编辑区必须是 {"flags":[...], "program":[...]} 形式的对象');
  }
  const flags = parsed.flags === undefined ? [] : parsed.flags;
  if (!Array.isArray(flags)) throw new Error('顶层 flags 必须是数组');
  const program = parsed.program !== undefined ? parsed.program : parsed.instructions;
  if (!Array.isArray(program)) throw new Error('顶层 program 必须是数组');
  return { flags, program };
}

function renderGutter() {
  const lines = els.program.value.split('\n').length;
  els.gutter.textContent = Array.from({ length: lines }, (_, i) => String(i + 1)).join('\n');
  els.gutter.scrollTop = els.program.scrollTop;
}

els.program.addEventListener('input', () => {
  renderGutter();
  onEdited();
});
els.program.addEventListener('scroll', () => {
  els.gutter.scrollTop = els.program.scrollTop;
});

function onEdited() {
  if (!ui.result) return;
  if (els.program.value !== ui.checkedRaw) {
    setStatus('编辑已改变，旧见证已失效；请重新检查', 'bad');
    invalidateWitnesses();
  }
}

function invalidateWitnesses() {
  ui.result = null;
  ui.hash = '';
  ui.trace = null;
  ui.traceIndex = -1;
  ui.assignment = -1;
  ui.checkedRaw = '';
  els.assignmentSelect.innerHTML = '';
  els.traceSteps.innerHTML = '';
  els.graph.innerHTML = '';
  els.stateNote.textContent = '请先检查，再选择一条路径单步查看冻结与恢复。';
  els.stepLabel.textContent = '';
  els.diagDetail.hidden = true;
  els.diagList.innerHTML = '<p class="state-note">旧诊断与见证已失效。</p>';
  els.pathRows.innerHTML = '';
  els.summary.className = 'summary';
  els.summary.textContent = '';
  els.prev.disabled = true;
  els.next.disabled = true;
}

// ---------------------------------------------------------------------------
// Check
// ---------------------------------------------------------------------------

async function runCheck(fixed) {
  let data;
  try {
    data = fixed || readEditor();
  } catch (err) {
    setStatus(`编辑区错误：${err.message}`, 'bad');
    return;
  }
  setStatus('检查中…');
  els.check.disabled = true;
  try {
    const res = await api.post('/api/check', { flags: data.flags, program: data.program });
    applyResult(res);
    setStatus(res.legal
      ? `合法：已检查 ${res.checkedAssignments} 条布尔赋值`
      : `发现 ${res.diagnostics.length} 个违规位置，已检查 ${res.checkedAssignments} 条布尔赋值`,
    res.legal ? 'ok' : 'bad');
  } catch (err) {
    setStatus(`检查失败：${err.message}`, 'bad');
    invalidateWitnesses();
  } finally {
    els.check.disabled = false;
  }
}

function applyResult(res) {
  ui.result = res;
  ui.hash = res.programHash;
  ui.checkedRaw = els.program.value;
  ui.trace = null;
  ui.traceIndex = -1;
  ui.assignment = -1;
  renderSummary(res);
  renderDiagnostics(res);
  renderPaths(res);
  renderAssignments(res);
  els.diagDetail.hidden = true;
  els.traceSteps.innerHTML = '';
  els.graph.innerHTML = '';
  els.stateNote.textContent = '选择一条路径与步骤后，这里会显示冻结与恢复。';
  els.stepLabel.textContent = '';
  switchTab('diagnostics');
}

function renderSummary(res) {
  if (res.legal) {
    els.summary.className = 'summary ok';
    els.summary.innerHTML =
      `<strong>所有路径合法。</strong> 共检查 ${res.checkedAssignments} 个布尔赋值（${escapeHtml(res.flags.join(', ') || '无 flag')}）。` +
      '代码里看不到的开关组合也被逐一验证：对象仍然存活，不代表这条访问一定合法。';
  } else {
    els.summary.className = 'summary bad';
    els.summary.innerHTML =
      `<strong>存在违规。</strong> 已检查 ${res.checkedAssignments} 个布尔赋值。` +
      `违规位置：${escapeHtml(res.diagnostics.map((d) => `第${d.line + 1}条`).join('、'))}。` +
      '每条诊断带最小条件见证，并由独立重放器核对。';
  }
}

function renderDiagnostics(res) {
  els.diagList.innerHTML = '';
  if (res.diagnostics.length === 0) {
    els.diagList.innerHTML = '<p class="state-note">没有诊断。</p>';
    return;
  }
  res.diagnostics.forEach((d, i) => {
    const item = document.createElement('div');
    item.className = 'diag-item';
    item.dataset.index = String(i);
    const badge = d.verified
      ? '<span class="badge ok">已独立重放</span>'
      : '<span class="badge bad">重放失败</span>';
    item.innerHTML = `
      <div class="diag-head">
        <span class="diag-line">第 ${d.line + 1} 条 · ${escapeHtml(d.code)}</span>
        ${badge}
      </div>
      <div class="diag-text">${escapeHtml(d.text)}</div>
      <div class="diag-msg">${escapeHtml(d.message)}</div>
      <div class="diag-msg">
        <span class="badge">见证：${escapeHtml(d.witness.display)}</span>
        <span class="badge">出现于 ${d.occurrences} 条路径</span>
      </div>`;
    item.addEventListener('click', () => selectDiagnostic(i));
    els.diagList.appendChild(item);
  });
}

async function selectDiagnostic(i) {
  const res = ui.result;
  if (!res) return;
  const d = res.diagnostics[i];
  for (const node of els.diagList.querySelectorAll('.diag-item')) {
    node.classList.toggle('active', Number(node.dataset.index) === i);
  }
  els.diagDetail.hidden = false;
  els.diagDetail.innerHTML = `
    <h3>最小条件见证</h3>
    <div class="kv">
      <div class="k">位置</div><div>第 ${d.line + 1} 条</div>
      <div class="k">指令</div><div><code>${escapeHtml(d.text)}</code></div>
      <div class="k">条件</div><div><code>${escapeHtml(d.witness.display)}</code></div>
      <div class="k">见证赋值</div><div><code>${escapeHtml(assignmentText(res.flags, d.witness.values))}</code></div>
      <div class="k">借用链</div><div class="chain" id="chainBox">加载中…</div>
    </div>
    <p>${escapeHtml(d.message)}</p>
    <p class="${d.verified ? 'verify ok' : 'verify bad'}">${
      d.verified
        ? '独立重放器未调用分析器的内部传播函数，直接按该见证重放指令，在同一行得到同一条诊断。'
        : `重放核对失败：${escapeHtml(d.verifyNote || 'unknown')}`
    }</p>
    <button type="button" class="replay-btn" id="jumpTrace">在此见证的路径上单步查看</button>`;

  document.getElementById('jumpTrace').addEventListener('click', () => {
    switchTab('trace');
    const idx = d.witness.assignment;
    if (ui.result.assignments[idx]) {
      els.assignmentSelect.value = String(idx);
      loadTrace(idx);
    }
  });

  // Load the concrete trace for the witness assignment so the borrow chain
  // can be annotated with real kinds and frozen flags from the actual state.
  try {
    const tr = await fetchTrace(d.witness.assignment);
    const box = document.getElementById('chainBox');
    if (!box) return;
    if (!d.chain || d.chain.length === 0) {
      box.innerHTML = '<span class="state-note">无借用链</span>';
      return;
    }
    const step = tr.steps.find((s) => s.line === d.line);
    const bindings = new Map(((step && step.state.bindings) || []).map((b) => [b.name, b]));
    box.innerHTML = d.chain.map((n) => {
      const b = bindings.get(n);
      const kind = b ? b.kind : '';
      const frozen = Boolean(b && b.frozen);
      const cls = frozen ? 'frozen' : kind || '';
      return `<span class="node ${cls}">${escapeHtml(n)}<span class="kind">${escapeHtml(kind)}${frozen ? ' · 冻结' : ''}</span></span>`;
    }).join('<span class="arrow">→</span>');
  } catch (err) {
    const box = document.getElementById('chainBox');
    if (box) box.innerHTML = `<span class="verify bad">${escapeHtml(err.message)}</span>`;
  }
}

function renderPaths(res) {
  els.pathRows.innerHTML = '';
  for (const a of res.assignments) {
    const tr = document.createElement('tr');
    const verdict = a.legal ? '<span class="badge ok">合法</span>' : '<span class="badge bad">违规</span>';
    const lines = a.violations.length ? a.violations.map((l) => l + 1).join(', ') : '—';
    tr.innerHTML = `<td>${a.index}</td><td><code>${escapeHtml(a.display)}</code></td><td>${verdict}</td><td>${escapeHtml(lines)}</td>`;
    els.pathRows.appendChild(tr);
  }
}

function renderAssignments(res) {
  els.assignmentSelect.innerHTML = '';
  for (const a of res.assignments) {
    const opt = document.createElement('option');
    opt.value = String(a.index);
    opt.textContent = `${a.index}: ${a.display}${a.legal ? '' : ' （违规）'}`;
    els.assignmentSelect.appendChild(opt);
  }
  if (res.assignments.length) els.assignmentSelect.value = '0';
  els.prev.disabled = true;
  els.next.disabled = !res.assignments.length;
}

// ---------------------------------------------------------------------------
// Trace / step mode
// ---------------------------------------------------------------------------

async function fetchTrace(index) {
  const res = ui.result;
  if (!res) throw new Error('请先检查');
  const a = res.assignments[index];
  if (!a) throw new Error('未知路径');
  const data = readEditor();
  return api.post('/api/trace', {
    flags: data.flags,
    program: data.program,
    values: a.values,
    programHash: res.programHash,
  });
}

async function loadTrace(index) {
  if (!ui.result) return;
  setStatus('加载路径…');
  try {
    const tr = await fetchTrace(index);
    ui.trace = tr;
    ui.assignment = index;
    ui.traceIndex = tr.steps.length ? 0 : -1;
    renderTrace();
    const a = ui.result.assignments[index];
    setStatus(`路径 ${index}：${a.display}`, a.legal ? 'ok' : 'bad');
  } catch (err) {
    if (err.stale) {
      invalidateWitnesses();
      setStatus('编辑已改变，旧见证已失效；请重新检查', 'bad');
    } else {
      setStatus(`路径加载失败：${err.message}`, 'bad');
    }
  }
}

function renderTrace() {
  const tr = ui.trace;
  els.traceSteps.innerHTML = '';
  if (!tr || tr.steps.length === 0) {
    els.stepLabel.textContent = '';
    return;
  }
  tr.steps.forEach((s, i) => {
    const row = document.createElement('div');
    row.className = 'step';
    if (i === ui.traceIndex) row.classList.add('current');
    if (s.action === 'violation') row.classList.add('violation');
    if (s.action === 'branch') row.classList.add('branch');
    let tag = '';
    if (s.action === 'violation') tag = `违规 · ${s.code}`;
    else if (s.action === 'branch') tag = s.takeThen ? 'then' : 'else';
    row.innerHTML = `<span class="idx">${i + 1}</span><span class="txt">${escapeHtml(s.text)}</span><span class="tag">${escapeHtml(tag)}</span>`;
    row.addEventListener('click', () => {
      ui.traceIndex = i;
      renderTrace();
    });
    els.traceSteps.appendChild(row);
  });
  const cur = tr.steps[ui.traceIndex];
  if (cur) {
    const rows = els.traceSteps.querySelectorAll('.step');
    rows[ui.traceIndex]?.scrollIntoView({ block: 'nearest' });
    renderGraph(cur);
  }
  els.stepLabel.textContent = `第 ${ui.traceIndex + 1} / ${tr.steps.length} 步`;
  els.prev.disabled = ui.traceIndex <= 0;
  els.next.disabled = ui.traceIndex >= tr.steps.length - 1;
}

function renderGraph(step) {
  const bindings = step.state.bindings || [];
  els.graph.innerHTML = '';
  if (bindings.length === 0) {
    els.graph.innerHTML = '<p class="state-note">尚无绑定。</p>';
    els.stateNote.textContent = describeStep(step);
    return;
  }
  const byName = new Map(bindings.map((b) => [b.name, b]));
  const roots = bindings.filter((b) => !b.parent || !byName.has(b.parent));
  const row = (b, depth) => {
    const el = document.createElement('div');
    el.className = 'tree-row';
    const pills = [`<span class="pill ${b.kind}">${b.kind}</span>`];
    if (b.kind === 'mut') {
      pills.push(b.frozen ? '<span class="pill frozen">冻结</span>' : '<span class="pill restored">可读写</span>');
    }
    el.innerHTML = `<span class="indent">${'    '.repeat(depth)}${depth ? '└ ' : ''}</span>` +
      `<span class="name">${escapeHtml(b.name)}</span>${pills.join('')}`;
    return el;
  };
  const walk = (b, depth) => {
    els.graph.appendChild(row(b, depth));
    for (const c of b.children || []) {
      const child = byName.get(c);
      if (child) walk(child, depth + 1);
    }
  };
  for (const r of roots) walk(r, 0);
  els.stateNote.textContent = describeStep(step);
}

function describeStep(step) {
  const frozen = (step.state.bindings || [])
    .filter((b) => b.kind === 'mut' && b.frozen)
    .map((b) => b.name);
  const parts = [`第 ${step.line + 1} 条：${step.text}`];
  if (step.action === 'violation') parts.push(`违规（${step.code}）：${step.message}，状态保持不变。`);
  else if (step.action === 'branch') parts.push(`选择 ${step.takeThen ? 'then' : 'else'} 分支（${step.cond}）。`);
  else parts.push('执行成功。');
  parts.push(frozen.length ? `当前冻结的独占引用：${frozen.join(', ')}。` : '当前没有冻结的独占引用。');
  return parts.join(' ');
}

// ---------------------------------------------------------------------------
// Tabs and wiring
// ---------------------------------------------------------------------------

function switchTab(name) {
  for (const t of els.tabs.querySelectorAll('.tab')) {
    const on = t.dataset.tab === name;
    t.classList.toggle('active', on);
    t.setAttribute('aria-selected', on ? 'true' : 'false');
  }
  for (const id of ['diagnostics', 'trace', 'paths']) {
    document.getElementById(id).hidden = id !== name;
  }
}

els.tabs.addEventListener('click', (e) => {
  const t = e.target.closest('.tab');
  if (t) switchTab(t.dataset.tab);
});

els.check.addEventListener('click', () => runCheck());

els.prev.addEventListener('click', () => {
  if (!ui.trace) return;
  ui.traceIndex = Math.max(0, ui.traceIndex - 1);
  renderTrace();
});
els.next.addEventListener('click', () => {
  if (!ui.trace) return;
  ui.traceIndex = Math.min(ui.trace.steps.length - 1, ui.traceIndex + 1);
  renderTrace();
});
els.reset.addEventListener('click', () => {
  if (!ui.trace) return;
  ui.traceIndex = ui.trace.steps.length ? 0 : -1;
  renderTrace();
});
els.assignmentSelect.addEventListener('change', () => {
  if (ui.result) loadTrace(Number(els.assignmentSelect.value));
});

for (const btn of document.querySelectorAll('[data-example]')) {
  btn.addEventListener('click', () => {
    const ex = EXAMPLES[btn.dataset.example];
    els.program.value = JSON.stringify(ex.body, null, 2);
    renderGutter();
    runCheck(ex.body);
  });
}

function setStatus(text, kind) {
  els.status.textContent = text;
  els.status.className = 'status' + (kind ? ' ' + kind : '');
}

function escapeHtml(s) {
  return String(s == null ? '' : s)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

function assignmentText(flags, values) {
  const t = flags.map((f) => `${f}=${values[f] ? 'true' : 'false'}`);
  return t.length ? t.join(', ') : '无 flag';
}

// ---------------------------------------------------------------------------
// Boot
// ---------------------------------------------------------------------------

function boot() {
  const ex = EXAMPLES.shared;
  els.program.value = JSON.stringify(ex.body, null, 2);
  renderGutter();
  switchTab('diagnostics');
  runCheck(ex.body);
}

boot();
