// app.js — native browser controller for the borrow-graph editor page.
// All analysis lives in the Go service; this module only edits the DSL, calls
// the JSON API, renders witnesses/chains and drives the single-step trace.
import {
  parseDSL, formatDSL, assignmentAtRank, shortHash, OP_LABELS, CODE_LABELS,
} from './editor.mjs';

const $ = (id) => document.getElementById(id);

const state = {
  examples: [],
  currentExampleId: null,
  checkedAst: null,
  report: null,
  dirty: false,
  traces: new Map(),
  traceResp: null,
  stepIndex: 0,
  playing: false,
  playTimer: null,
};

function escapeHtml(s) {
  return String(s ?? '').replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[c]));
}

let toastTimer = null;
function toast(message, kind = '') {
  const el = $('toast');
  el.textContent = message;
  el.className = 'toast' + (kind === 'error' ? ' error' : '');
  el.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { el.hidden = true; }, 3600);
}

async function api(path, options = {}) {
  const r = await fetch(path, {
    ...options,
    headers: { 'content-type': 'application/json', ...(options.headers || {}) },
  });
  const text = await r.text();
  let body;
  try { body = JSON.parse(text); } catch { throw new Error(`服务返回非 JSON（HTTP ${r.status}）`); }
  if (!r.ok) throw new Error(body?.error?.message || `HTTP ${r.status}`);
  return body;
}

// ---------------------------------------------------------------------------
// Editor
// ---------------------------------------------------------------------------

function updateGutter() {
  const n = $('dslInput').value.split('\n').length;
  $('gutter').textContent = Array.from({ length: n }, (_, i) => i + 1).join('\n');
  $('gutter').scrollTop = $('dslInput').scrollTop;
}

function renderParseErrors(errors) {
  const box = $('parseErrors');
  if (!errors.length) { box.hidden = true; box.innerHTML = ''; return; }
  box.hidden = false;
  box.innerHTML = `<div class="err-line">发现 ${errors.length} 个语法问题：</div><ul>${
    errors.map((e) => `<li>第 ${e.line} 行：${escapeHtml(e.message)}</li>`).join('')}</ul>`;
}

function markDirty() {
  if (!state.report || state.dirty) return;
  state.dirty = true;
  $('staleBanner').hidden = false;
  renderDiagnostics(state.report); // re-render cards as stale snapshots
}

function setCheckBusy(busy) {
  const btn = $('checkBtn');
  btn.disabled = busy;
  btn.querySelector('.btn-icon').textContent = busy ? '…' : '▶';
}

// ---------------------------------------------------------------------------
// Check flow
// ---------------------------------------------------------------------------

async function runCheck() {
  stopPlay();
  const parsed = parseDSL($('dslInput').value);
  const status = $('parseStatus');
  if (!parsed.ok) {
    renderParseErrors(parsed.errors);
    status.textContent = '解析失败';
    status.className = 'parse-status bad';
    return;
  }
  renderParseErrors([]);
  status.textContent = `语法 OK · ${parsed.flags.length} 个开关 · ${parsed.program.length} 个顶层节点`;
  status.className = 'parse-status ok';

  setCheckBusy(true);
  try {
    const payload = { flags: parsed.flags, program: parsed.program };
    const rep = await api('/api/check', { method: 'POST', body: JSON.stringify(payload) });
    state.report = rep;
    state.checkedAst = payload;
    state.dirty = false;
    state.traces.clear();
    $('staleBanner').hidden = true;
    $('staleVerdict').textContent = '';
    renderSummary(rep);
    renderDiagnostics(rep);
    renderMatrix(rep);
    const first = rep.diagnostics[0];
    const flags = rep.flags || [];
    const assignment = first ? first.witness.assignment : assignmentAtRank(flags, 0);
    await loadTrace(assignment, first ? first.step : 0);
    toast(rep.diagnostics.length
      ? `检查完成：${rep.diagnostics.length} 个违规位置，已给出最小见证`
      : `检查完成：全部 ${rep.assignmentCount} 个取值路径合法`);
  } catch (err) {
    showServiceError(err);
  } finally {
    setCheckBusy(false);
  }
}

function showServiceError(err) {
  toast(`检查服务请求失败：${err.message}`, 'error');
  $('summaryBar').innerHTML = `<div class="summary-empty" style="color:var(--bad)">
    无法连接 Go 检查服务：${escapeHtml(err.message)}。<br>
    请在仓库根目录启动服务：<code>go run ./cmd/borrowcheck -addr 127.0.0.1:8765</code>，
    然后用浏览器打开 <code>http://127.0.0.1:8765/</code>（页面由该服务的 <code>web/</code> 目录提供）。</div>`;
}

function renderSummary(rep) {
  const bad = rep.diagnostics.length;
  $('summaryBar').innerHTML = `
    <div class="stat ${bad ? 'bad' : 'ok'}"><span class="num">${bad}</span><span class="lbl">违规位置</span></div>
    <div class="stat info"><span class="num">${rep.flagCount}</span><span class="lbl">只读 flag（≤8）</span></div>
    <div class="stat"><span class="num">${rep.assignmentCount}</span><span class="lbl">已检查开关取值</span></div>
    <div class="stat"><span class="num">${rep.instructionCount}</span><span class="lbl">简单指令位置</span></div>
    <div class="hash-pill">programHash ${shortHash(rep.programHash)}</div>`;
}

// ---------------------------------------------------------------------------
// Diagnostics + witnesses + chains
// ---------------------------------------------------------------------------

function chainNodeHTML(n) {
  const tag = n.frozen && n.blocking
    ? '<span class="cn-tag block-tag">冻结·阻断</span>'
    : n.frozen ? '<span class="cn-tag freeze-tag">冻结</span>'
    : n.blocking ? '<span class="cn-tag block-tag">阻断</span>' : '';
  return `<span class="chain-node ${n.role}${n.frozen ? ' frozen' : ''}${n.blocking ? ' blocking' : ''}">
    ${tag}
    <span class="cn-name">${escapeHtml(n.name)}</span>
    <span class="cn-role">${escapeHtml(n.roleLabel)}</span>
    <span class="cn-res">${escapeHtml(n.resource)}</span>
  </span>`;
}

function renderChainHTML(chain) {
  if (!chain || !chain.length) {
    return '<div class="muted" style="font-size:12px">（该违规不涉及具体借用链）</div>';
  }
  const details = chain.filter((n) => n.detail).map((n) => `<div class="chain-detail">· ${escapeHtml(n.name)}：${escapeHtml(n.detail)}</div>`).join('');
  return `<div class="chain-row">${chain.map(chainNodeHTML).join('<span class="chain-arrow">→</span>')}</div>${details}`;
}

function frameChipsHTML(frame) {
  if (!frame || !frame.length) return '';
  return `<div class="frame-chips">${frame.map((f) =>
    `<span class="frame-chip ${f.value ? 't' : 'f'}">if ${escapeHtml(f.expr)} = ${f.value ? 'true' : 'false'} → ${f.branch === 'then' ? 'then' : 'else'}</span>`).join('')}</div>`;
}

function renderDiagnostics(rep) {
  const box = $('diagnostics');
  box.innerHTML = '';
  if (!rep.diagnostics.length) {
    box.innerHTML = `<div class="all-good"><span class="big">✓</span><div>
      <strong>全部 ${rep.assignmentCount} 个开关取值下，所有执行路径均合法。</strong><br>
      <span class="muted">路径敏感枚举保持同一开关在多个 if 间的关联，且不合并互斥路径的状态。</span></div></div>`;
    return;
  }
  for (const d of rep.diagnostics) {
    const card = document.createElement('article');
    card.className = 'diag-card' + (state.dirty ? ' is-stale' : '');
    card.dataset.loc = String(d.loc);
    const w = d.witness;
    const wOrder = w.order || [];
    card.innerHTML = `
      <div class="diag-head">
        <span class="loc-badge">第 ${d.loc + 1} 条</span>
        <span class="op-badge">${escapeHtml(d.op)}</span>
        <span class="code-badge">${escapeHtml(CODE_LABELS[d.code] || d.code)}</span>
        ${state.dirty ? '<span class="stale-ribbon">旧版本见证 · 编辑后已失效</span>' : ''}
      </div>
      <div class="diag-text">${escapeHtml(d.text)}</div>
      ${frameChipsHTML(d.frame)}
      <div class="diag-msg">${escapeHtml(d.message)}</div>
      <div class="witness-box">
        <div class="witness-title">最小条件见证 · ${wOrder.length
          ? `排序 ${escapeHtml(wOrder.join(' &lt; '))}（false &lt; true）· `
          : '无开关 · '}第 ${w.rank + 1}/${w.total} 个枚举取值</div>
        <div class="witness-values">
          ${wOrder.map((f) => `<span class="wflag ${w.assignment[f] ? 'true' : 'false'}">${escapeHtml(f)} = ${w.assignment[f] ? 'true' : 'false'}</span>`).join('')}
          <span class="wrank">hash ${shortHash(w.programHash)}</span>
        </div>
      </div>
      <div class="chain-block">
        <div class="chain-title">借用链（该见证路径上的违规时刻）</div>
        ${renderChainHTML(d.chain)}
      </div>
      <div class="card-actions">
        <button class="btn small primary" data-action="step" type="button" ${state.dirty ? 'disabled' : ''}>🧭 单步查看该见证</button>
        <button class="btn small" data-action="replay" type="button" ${state.dirty ? 'disabled' : ''}>🔁 独立重放见证</button>
        <button class="btn small" data-action="copy" type="button" ${state.dirty ? 'disabled' : ''}>📋 复制见证 JSON</button>
      </div>
      <div class="replay-verdict" id="rv-${d.loc}"></div>`;
    box.appendChild(card);
  }
}

$('diagnostics').addEventListener('click', async (e) => {
  const btn = e.target.closest('button[data-action]');
  if (!btn || btn.disabled) return;
  const card = btn.closest('.diag-card');
  const loc = Number(card.dataset.loc);
  const d = state.report?.diagnostics.find((x) => x.loc === loc);
  if (!d) return;
  if (btn.dataset.action === 'step') {
    await loadTrace(d.witness.assignment, d.step);
    document.querySelector('.stepper-panel').scrollIntoView({ behavior: 'smooth', block: 'center' });
  } else if (btn.dataset.action === 'replay') {
    await replayWitness(d, btn);
  } else if (btn.dataset.action === 'copy') {
    copyWitness(d);
  }
});

async function replayWitness(d) {
  const slot = $(`rv-${d.loc}`);
  slot.className = 'replay-verdict show';
  slot.textContent = '独立重放器（internal/replay，不调用分析器）执行中…';
  try {
    const v = await api('/api/replay', {
      method: 'POST',
      body: JSON.stringify({ program: state.checkedAst, loc: d.loc, witness: d.witness }),
    });
    if (v.stale) {
      slot.className = 'replay-verdict show stale';
      slot.textContent = `⚠ ${v.note || '见证版本不一致，已拒绝重放。'}`;
      return;
    }
    if (v.reproduces && v.code === d.code) {
      slot.className = 'replay-verdict show good';
      slot.innerHTML = `✅ 独立重放复现第 ${d.loc + 1} 条违规：${escapeHtml(CODE_LABELS[v.code] || v.code)}（重放路径 ${v.steps} 步，违规码与分析器一致）。<br>
        由独立重放器 <code>internal/replay</code> 重新解码、选路并执行该见证，未调用分析器内部传播函数。
        <div style="margin-top:6px">${renderChainHTML(v.chain)}</div>`;
    } else if (v.reproduces) {
      slot.className = 'replay-verdict show bad';
      slot.textContent = `重放复现了违规但判定码不同：重放=${v.code}，分析=${d.code}`;
    } else {
      slot.className = 'replay-verdict show bad';
      slot.textContent = `❌ 独立重放未复现该违规：${v.note || v.code || '无更多信息'}`;
    }
  } catch (err) {
    slot.className = 'replay-verdict show bad';
    slot.textContent = `重放请求失败：${err.message}`;
  }
}

async function copyWitness(d) {
  const text = JSON.stringify({ loc: d.loc, instruction: d.text, witness: d.witness }, null, 2);
  try {
    await navigator.clipboard.writeText(text);
    toast('见证 JSON 已复制');
  } catch {
    const ta = document.createElement('textarea');
    ta.value = text; document.body.appendChild(ta); ta.select();
    document.execCommand('copy'); ta.remove();
    toast('见证 JSON 已复制');
  }
}

// ---------------------------------------------------------------------------
// Flag matrix
// ---------------------------------------------------------------------------

function renderMatrix(rep) {
  const box = $('flagMatrix');
  box.innerHTML = '';
  const flags = rep.flags || [];
  $('matrixInfo').textContent = `${rep.flagCount} 个开关 → ${rep.assignmentCount} 个取值（${flags.join('、') || '无开关'}，按 flagID 排序、false<true）`;
  const witnessRanks = new Set(rep.diagnostics.map((d) => d.witness.rank));
  for (const run of rep.runs) {
    const cell = document.createElement('button');
    cell.type = 'button';
    cell.className = 'matrix-cell';
    cell.dataset.rank = String(run.rank);
    const bad = run.illegalLocs.length > 0;
    const dot = bad ? (witnessRanks.has(run.rank) ? 'dot-witness' : 'dot-bad') : 'dot-ok';
    const assignStr = flags.length
      ? flags.map((f) => `${f}=${run.assignment[f] ? 1 : 0}`).join(' ')
      : '（无开关）';
    cell.innerHTML = `
      <span class="mc-rank">rank #${run.rank}</span>
      <span class="mc-assign">${escapeHtml(assignStr)}</span>
      <span><span class="mc-dot ${dot}"></span>${bad ? `${run.illegalLocs.length} 处违规` : '全部合法'}</span>
      ${bad ? `<span class="mc-locs">loc ${run.illegalLocs.join(', ')}</span>` : ''}`;
    cell.title = `rank ${run.rank}：${flags.map((f) => `${f}=${run.assignment[f]}`).join(', ')}`;
    cell.addEventListener('click', () => loadTrace(run.assignment, 0));
    box.appendChild(cell);
  }
}

function markMatrixActive(rank) {
  document.querySelectorAll('.matrix-cell').forEach((c) => {
    c.classList.toggle('active', Number(c.dataset.rank) === rank);
  });
}

// ---------------------------------------------------------------------------
// Stepper + graph
// ---------------------------------------------------------------------------

async function loadTrace(assignment, jump = 0) {
  stopPlay();
  const key = JSON.stringify(assignment);
  let resp = state.traces.get(key);
  if (!resp) {
    resp = await api('/api/trace', {
      method: 'POST',
      body: JSON.stringify({ program: state.checkedAst, assignment }),
    });
    state.traces.set(key, resp);
  }
  state.traceResp = resp;
  const n = resp.trace.steps.length;
  state.stepIndex = Math.max(0, Math.min(jump, n - 1));
  markMatrixActive(resp.rank);
  renderStepper();
}

function renderStepper() {
  const tr = state.traceResp?.trace;
  const range = $('stepRange');
  if (!tr || !tr.steps.length) {
    range.max = 0; range.value = 0;
    $('stepInfo').textContent = '尚未加载轨迹。点击诊断卡片的「单步查看」或上方矩阵中的某个取值。';
    $('stepFrame').innerHTML = '';
    $('stepNarrative').className = 'step-narrative';
    $('stepNarrative').textContent = '';
    $('stepGraph').innerHTML = '<div class="graph-empty">借用图将在此逐步绘制</div>';
    $('stepBindings').innerHTML = '';
    updateStepButtons();
    return;
  }
  const i = state.stepIndex;
  const s = tr.steps[i];
  range.max = tr.steps.length - 1;
  range.value = i;
  $('stepInfo').innerHTML = `
    <span class="step-seq">步骤 ${i + 1}/${tr.steps.length}</span>
    <span class="op-badge">${escapeHtml(OP_LABELS[s.op] || s.op)}</span>
    <span class="step-text">${escapeHtml(s.text)}</span>
    <span class="step-verdict ${s.ok ? 'ok' : 'bad'}">${s.ok ? '✓ 合法' : '✗ 拒绝'}</span>`;
  $('stepFrame').innerHTML = frameChipsHTML(s.frame);

  const nar = $('stepNarrative');
  nar.className = 'step-narrative';
  if (!s.ok) {
    nar.classList.add('bad');
    nar.textContent = `诊断 ${s.code}：${s.message}（状态不变，继续该路径）`;
  } else if ((s.event || '').includes('恢复')) {
    nar.classList.add('recover');
    nar.textContent = s.event;
  } else if ((s.event || '').includes('冻结')) {
    nar.classList.add('freeze');
    nar.textContent = s.event;
  } else {
    nar.textContent = s.event || '本步未改变借用关系。';
  }

  const blockingNames = new Set((s.chain || []).filter((n) => n.blocking).map((n) => n.name));
  renderGraph(s.state, blockingNames);
  renderBindingsTable(s.state);
  updateStepButtons();
}

function updateStepButtons() {
  const n = state.traceResp?.trace?.steps.length || 0;
  $('stepFirst').disabled = state.stepIndex <= 0;
  $('stepPrev').disabled = state.stepIndex <= 0;
  $('stepNext').disabled = state.stepIndex >= n - 1;
  $('stepLast').disabled = state.stepIndex >= n - 1;
  $('stepPlay').disabled = n === 0;
  $('stepPlay').textContent = state.playing ? '⏸' : '▶';
}

function graphNodeHTML(b, blockingNames) {
  const blocking = blockingNames.has(b.name);
  const badge = b.frozen
    ? '<span class="gn-badge freeze">❄ 冻结</span>'
    : blocking ? '<span class="gn-badge block">阻断</span>' : '';
  return `<span class="graph-node ${b.kind}${b.frozen ? ' frozen' : ''}${blocking ? ' blocking' : ''}${b.active ? '' : ' ended'}">
    ${badge}
    <span class="gn-name">${escapeHtml(b.name)}</span>
    <span class="gn-role">${escapeHtml(b.roleLabel)}</span>
    <span class="gn-meta">${escapeHtml(b.resource)}${b.parent ? ' · 父:' + escapeHtml(b.parent) : ''}</span>
  </span>`;
}

function renderGraph(stateSnap, blockingNames) {
  const box = $('stepGraph');
  const active = stateSnap.bindings.filter((b) => b.active);
  if (!active.length) {
    box.innerHTML = '<div class="graph-empty">（当前没有活跃绑定）</div>';
    return;
  }
  const byParent = new Map();
  for (const b of active) {
    const key = b.parent || '__root__';
    if (!byParent.has(key)) byParent.set(key, []);
    byParent.get(key).push(b);
  }
  const rids = stateSnap.resources.filter((rid) => active.some((b) => b.resource === rid));
  box.innerHTML = rids.map((rid) => {
    const owner = active.find((b) => b.resource === rid && b.kind === 'owner');
    if (!owner) return `<div class="graph-resource"><div class="graph-rid">${escapeHtml(rid)}</div><div class="graph-empty">无活跃所有者</div></div>`;
    const tree = renderTree(owner, byParent, blockingNames);
    return `<div class="graph-resource"><div class="graph-rid">资源 ${escapeHtml(rid)} · 借用图</div>${tree}</div>`;
  }).join('');
}

function renderTree(b, byParent, blockingNames) {
  const node = graphNodeHTML(b, blockingNames);
  const kids = byParent.get(b.name) || [];
  if (!kids.length) return `<div class="tree-branch">${node}</div>`;
  return `<div class="tree-branch">${node}<span class="tree-arrow">→</span>
    <div class="tree-children">${kids.map((k) =>
      `<div class="tree-child-row">${renderTree(k, byParent, blockingNames)}</div>`).join('')}</div></div>`;
}

function renderBindingsTable(snap) {
  $('stepBindings').innerHTML = `<table class="bindings-table">
    <thead><tr><th>名称</th><th>种类</th><th>资源</th><th>父绑定</th><th>状态</th><th>活跃子引用</th></tr></thead>
    <tbody>${snap.bindings.map((b) => `<tr class="${b.active ? '' : 'inactive'}">
      <td>${escapeHtml(b.name)}</td>
      <td><span class="tag ${b.kind}">${escapeHtml(b.roleLabel)}</span></td>
      <td>${escapeHtml(b.resource)}</td>
      <td>${b.parent ? escapeHtml(b.parent) : '—'}</td>
      <td>${b.active
        ? (b.frozen ? '<span class="tag frozen">❄ 冻结中</span>' : '<span class="tag active">活跃</span>')
        : '<span class="tag dead">已结束</span>'}</td>
      <td>${(b.children || []).map(escapeHtml).join('、') || '—'}</td>
    </tr>`).join('')}</tbody></table>`;
}

// Step controls
function gotoStep(i) {
  const n = state.traceResp?.trace?.steps.length || 0;
  state.stepIndex = Math.max(0, Math.min(i, n - 1));
  renderStepper();
}
function stopPlay() {
  state.playing = false;
  clearInterval(state.playTimer);
  updateStepButtons();
}
function togglePlay() {
  if (!state.traceResp?.trace?.steps.length) return;
  if (state.playing) { stopPlay(); return; }
  if (state.stepIndex >= state.traceResp.trace.steps.length - 1) state.stepIndex = 0;
  state.playing = true;
  updateStepButtons();
  state.playTimer = setInterval(() => {
    if (state.stepIndex >= state.traceResp.trace.steps.length - 1) { stopPlay(); return; }
    state.stepIndex += 1;
    renderStepper();
  }, 900);
}
$('stepFirst').addEventListener('click', () => { stopPlay(); gotoStep(0); });
$('stepPrev').addEventListener('click', () => { stopPlay(); gotoStep(state.stepIndex - 1); });
$('stepNext').addEventListener('click', () => { stopPlay(); gotoStep(state.stepIndex + 1); });
$('stepLast').addEventListener('click', () => { stopPlay(); gotoStep(state.traceResp.trace.steps.length - 1); });
$('stepPlay').addEventListener('click', togglePlay);
$('stepRange').addEventListener('input', (e) => { stopPlay(); gotoStep(Number(e.target.value)); });

// ---------------------------------------------------------------------------
// Examples, editor events, stale proof
// ---------------------------------------------------------------------------

async function loadExample(id) {
  const e = state.examples.find((x) => x.id === id);
  if (!e) return;
  state.currentExampleId = id;
  $('exampleSelect').value = id;
  $('dslInput').value = e.dsl;
  updateGutter();
  await runCheck();
}

$('exampleSelect').addEventListener('change', (e) => loadExample(e.target.value));
$('checkBtn').addEventListener('click', runCheck);
$('formatBtn').addEventListener('click', () => {
  $('dslInput').value = formatDSL($('dslInput').value);
  updateGutter();
  if (state.report) markDirty();
});
$('resetExampleBtn').addEventListener('click', () => loadExample(state.currentExampleId));
$('dslInput').addEventListener('input', () => { updateGutter(); if (state.report) markDirty(); });
$('dslInput').addEventListener('scroll', updateGutter);
$('dslInput').addEventListener('keydown', (e) => {
  if (e.key === 'Tab') {
    e.preventDefault();
    const ta = $('dslInput');
    const { selectionStart: a, selectionEnd: b, value } = ta;
    ta.value = value.slice(0, a) + '  ' + value.slice(b);
    ta.selectionStart = ta.selectionEnd = a + 2;
    updateGutter();
    if (state.report) markDirty();
  }
});

$('verifyStaleBtn').addEventListener('click', async () => {
  const out = $('staleVerdict');
  const parsed = parseDSL($('dslInput').value);
  if (!parsed.ok) {
    out.className = 'stale-verdict rejected';
    out.textContent = '当前 DSL 有语法错误，无法构造新程序；请先修正后再验证。';
    return;
  }
  const d = state.report?.diagnostics[0];
  if (!d) { out.textContent = ''; return; }
  try {
    const v = await api('/api/replay', {
      method: 'POST',
      body: JSON.stringify({
        program: { flags: parsed.flags, program: parsed.program },
        loc: d.loc,
        witness: d.witness,
      }),
    });
    if (v.stale) {
      out.className = 'stale-verdict rejected';
      out.textContent = `✓ 服务端拒绝旧见证：${v.note}`;
    } else {
      out.className = 'stale-verdict accepted';
      out.textContent = '未返回 stale（请确认编辑确实改变了程序）。';
    }
  } catch (err) {
    out.className = 'stale-verdict rejected';
    out.textContent = `请求失败：${err.message}`;
  }
});

// Boot.
(async function init() {
  updateGutter();
  renderGraph({ bindings: [], resources: [] }, new Set());
  try {
    const exs = await api('examples.json');
    state.examples = exs;
    $('exampleSelect').innerHTML = exs.map((e) =>
      `<option value="${escapeHtml(e.id)}">${escapeHtml(e.title)} · ${escapeHtml(e.tag)}</option>`).join('');
    await loadExample(exs[0].id);
  } catch (err) {
    // examples.json is static; api() expects JSON error shape but it is JSON.
    toast(`示例加载失败：${err.message}`, 'error');
  }
})();
