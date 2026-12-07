'use strict';
// Native JavaScript front end. No frameworks, no network calls beyond the
// local Go service. All state identities used for resolution keys are
// content hashes returned by the engine, never state numbers.

const $ = (id) => document.getElementById(id);
const esc = (s) => String(s).replace(/[&<>"']/g, (c) =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

const SAMPLES = {
  normal: {
    grammar: {
      terminals: ['a', 'b', 'c', 'd', 'e'],
      nonterminals: ['S', 'A', 'B'],
      start: 'S',
      rules: [
        { id: 's1', lhs: 'S', rhs: ['a', 'A', 'd'] },
        { id: 's2', lhs: 'S', rhs: ['b', 'A', 'e'] },
        { id: 's3', lhs: 'S', rhs: ['a', 'B', 'e'] },
        { id: 's4', lhs: 'S', rhs: ['b', 'B', 'd'] },
        { id: 'a1', lhs: 'A', rhs: ['c'] },
        { id: 'b1', lhs: 'B', rhs: ['c'] },
      ],
    },
    tokens: 'a c d',
  },
  counterexample: {
    grammar: {
      terminals: ['+', 'id'],
      nonterminals: ['E'],
      start: 'E',
      rules: [
        { id: 'e1', lhs: 'E', rhs: ['E', '+', 'E'] },
        { id: 'e2', lhs: 'E', rhs: ['id'] },
      ],
    },
    tokens: 'id + id + id',
  },
  recovery: {
    grammar: {
      terminals: ['a'],
      nonterminals: ['S', 'A'],
      start: 'S',
      rules: [
        { id: 'r1', lhs: 'S', rhs: ['A'] },
        { id: 'r2', lhs: 'A', rhs: ['a', 'A'] },
        { id: 'r3', lhs: 'A', rhs: [] },
      ],
    },
    tokens: '',
  },
};

const state = {
  analysis: null,
  trace: null,
  viewTable: 'lr1',     // table shown in states/table tabs
  selectedState: 0,
  stepIndex: 0,
  // resolutions keyed by `${table}:${stateIdentity}\u0000${lookahead}`
  resolutions: new Map(),
};

// ---------- small helpers ----------

function toast(msg, bad = false) {
  const t = $('toast');
  t.textContent = msg;
  t.style.borderColor = bad ? 'var(--bad)' : 'var(--line)';
  t.style.color = bad ? 'var(--bad)' : 'var(--text)';
  t.style.display = 'block';
  clearTimeout(toast._timer);
  toast._timer = setTimeout(() => { t.style.display = 'none'; }, 4200);
}

function actionText(a) {
  if (a.kind === 'shift') return `s${a.state}`;
  if (a.kind === 'reduce') return `r(${a.ruleId})`;
  return 'acc';
}

function refText(r) {
  if (r.kind === 'shift') return `移进 s${r.state}`;
  if (r.kind === 'reduce') return `归约 ${r.ruleId}`;
  return '接受';
}

function identityOf(tableKind, stateId) {
  const t = tableKind === 'lr1' ? state.analysis.canonical : state.analysis.lalr;
  const s = t.states.find((x) => x.id === stateId);
  return tableKind === 'lr1' ? s.sig : s.coreId;
}

function findAction(table, stateId, lookahead, ref) {
  const cell = table.states[stateId].actions[lookahead] || [];
  return cell.find((a) => {
    if (a.kind !== ref.kind) return false;
    if (a.kind === 'reduce') return a.ruleId === ref.ruleId;
    if (a.kind === 'shift') return a.state === ref.state;
    return true;
  });
}

function rhsText(rhs) {
  return rhs.length === 0 ? 'ε' : rhs.join(' ');
}

function itemText(rule, dot) {
  const parts = rhsText(rule.rhs).split(' ');
  if (rule.rhs.length === 0) return `${esc(rule.lhs)} → ·ε`;
  parts.splice(dot, 0, '·');
  return `${esc(rule.lhs)} → ${parts.map(esc).join(' ')}`;
}

function ruleByID(id) {
  return state.analysis.rules.find((r) => r.id === id);
}

// ---------- API ----------

async function api(path, body) {
  const resp = await fetch(path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const data = await resp.json();
  if (!resp.ok) throw new Error(data.error || `HTTP ${resp.status}`);
  return data;
}

function currentTokens() {
  return $('tokensInput').value.trim().split(/\s+/).filter(Boolean);
}

function activeResolutions(tableKind) {
  const out = [];
  for (const [key, res] of state.resolutions) {
    if (key.startsWith(tableKind + ':')) out.push(res);
  }
  return out;
}

// Drop resolutions whose item-set identity no longer exists, or whose named
// candidate disappeared. Numbering changes never matter: matching is by
// content identity only.
function reconcileResolutions() {
  let dropped = 0;
  for (const [key, res] of state.resolutions) {
    const kind = key.startsWith('lr1:') ? 'lr1' : 'lalr';
    const table = kind === 'lr1' ? state.analysis.canonical : state.analysis.lalr;
    const st = table.states.find((s) =>
      (kind === 'lr1' ? s.sig : s.coreId) === res.stateIdentity);
    if (!st) { dropped++; state.resolutions.delete(key); continue; }
    const cell = st.actions[res.lookahead] || [];
    const stillThere = cell.some((a) => {
      if (a.kind !== res.kind) return false;
      if (a.kind === 'reduce') return a.ruleId === res.ruleId;
      if (a.kind === 'shift') return identityOf(kind, a.state) === res.targetIdentity;
      return true;
    });
    if (!stillThere) { dropped++; state.resolutions.delete(key); }
  }
  return dropped;
}

async function buildGrammar() {
  let grammar;
  try {
    grammar = JSON.parse($('grammarInput').value);
  } catch (e) {
    toast('文法 JSON 解析失败：' + e.message, true);
    return;
  }
  try {
    state.analysis = await api('/api/analyze', grammar);
  } catch (e) {
    state.analysis = null;
    $('parseBtn').disabled = true;
    $('inputMsg').innerHTML = `<span class="err">${esc(e.message)}</span>`;
    return;
  }
  state.selectedState = 0;
  const dropped = reconcileResolutions();
  $('parseBtn').disabled = false;
  renderAll();
  if (state.analysis.incomplete) {
    toast(state.analysis.warning, true);
  } else if (dropped > 0) {
    toast(`${dropped} 条旧选择在新文法中找不到同身份项目集或候选，已自动忽略`, true);
  } else {
    toast('构表完成');
  }
}

async function runParse() {
  if (!state.analysis) return;
  let grammar;
  try {
    grammar = JSON.parse($('grammarInput').value);
  } catch (e) { toast('文法 JSON 解析失败：' + e.message, true); return; }
  const table = $('tableSelect').value;
  try {
    const resp = await api('/api/parse', {
      grammar,
      tokens: currentTokens(),
      table,
      resolutions: activeResolutions(table),
    });
    state.analysis = resp.analysis || state.analysis;
    state.trace = resp.trace;
    state.stepIndex = 0;
    renderAll();
    switchTab('trace');
    if (state.trace.status === 'conflict') toast('解析停在冲突格，请显式选择候选动作', true);
    else if (state.trace.status === 'error') toast('解析出错：' + lastNote(), true);
    else toast('解析接受');
  } catch (e) {
    toast(e.message, true);
  }
}

function lastNote() {
  const steps = state.trace?.steps || [];
  return steps.length ? steps[steps.length - 1].note : '未知错误';
}

// ---------- rendering: summary ----------

function renderSummary() {
  const an = state.analysis;
  const c = an.canonical, l = an.lalr;
  const status = (t, label) => {
    const n = t.conflicts.length;
    if (an.incomplete) return `<span class="pill warn">${label}：不完整</span>`;
    return n === 0
      ? `<span class="pill ok">${label}：无冲突</span>`
      : `<span class="pill canonical">${label}：${n} 个冲突对</span>`;
  };
  const nullable = an.symbols.nullable.length
    ? an.symbols.nullable.map(esc).join(', ')
    : '无';
  $('summary').innerHTML = `
    <div>${status(c, '规范 LR(1)')}${status(l, 'LALR(1)')}
      <span class="pill ${l.counts.mergeShiftReduce + l.counts.mergeReduceReduce > 0 ? 'merge' : 'ok'}"
        style="background:#35224a;color:var(--merge)">
        合并新引入 SR ${l.counts.mergeShiftReduce} / RR ${l.counts.mergeReduceReduce}
      </span>
      <span class="muted">LR(1) 状态 ${c.states.length} → LALR 状态 ${l.states.length}（上限 ${an.limit}）</span>
    </div>
    <div class="muted" style="margin-top:6px">
      nullable：${esc(nullable)}　增强规则：${esc(an.rules[an.augRule].id)}
      (${esc(an.rules[an.augRule].lhs)} → ${esc(an.rules[an.augRule].rhs.join(' '))})
    </div>
    ${an.incomplete ? `<div class="err" style="margin-top:6px">${esc(an.warning)}</div>` : ''}`;
}

// ---------- rendering: states ----------

function renderStates() {
  const kind = state.viewTable;
  const table = kind === 'lr1' ? state.analysis.canonical : state.analysis.lalr;
  const list = table.states.map((s) => {
    const hasCanonical = s.conflicts.some((cf) => cf.scope === 'canonical');
    const hasMerge = s.conflicts.some((cf) => cf.scope === 'merge');
    const cls = s.id === state.selectedState ? 'selected'
      : hasMerge ? 'merge' : hasCanonical ? 'conflict' : '';
    const tags = [];
    if (hasCanonical) tags.push('<span class="pill canonical">原有冲突</span>');
    if (hasMerge) tags.push('<span class="pill merge">合并新引入</span>');
    if (kind === 'lalr' && s.canonicalIds.length > 1)
      tags.push(`<span class="muted small">合并 LR(1) 状态 ${s.canonicalIds.join(',')}</span>`);
    return `<div class="state-item ${cls}" data-state="${s.id}">
      <strong>状态 ${s.id}</strong> ${tags.join(' ')}
      <div class="muted small">项目 ${s.items.length} 个 · 转移 ${Object.keys(s.transitions).length} 条</div>
    </div>`;
  }).join('');

  const s = table.states[state.selectedState] || table.states[0];
  const itemsHtml = s.items.map((it) => {
    const rule = ruleByID(it.ruleId);
    if (kind === 'lr1') {
      return `<div class="item">${itemText(rule, it.dot)}
        <span class="la">, ${esc(it.lookahead)}</span></div>`;
    }
    const origins = it.origins.map((o) =>
      `<span class="origin">前瞻 <span class="la">${esc(o.terminal)}</span> ← LR(1) 状态 ${o.states.join(', ')}</span>`
    ).join('<br>');
    return `<div class="item">${itemText(rule, it.dot)}<br>${origins}</div>`;
  }).join('');

  const trans = Object.entries(s.transitions).sort().map(([sym, target]) =>
    `<span class="act ${state.analysis.symbols.nonterminals.includes(sym) ? 'accept' : 'shift'}">
      ${esc(sym)} → ${target}</span>`).join(' ');

  const actionRows = Object.keys(s.actions).sort().map((la) => {
    const acts = s.actions[la];
    const conflictHere = s.conflicts.filter((cf) => cf.lookahead === la);
    const chips = acts.map((a) =>
      `<span class="act ${a.kind}" title="贡献的 LR(1) 状态: ${a.contributors.join(', ')}">
        ${actionText(a)} <span class="origin">[${a.contributors.join(',')}]</span></span>`).join(' ');
    const badges = conflictHere.map((cf) =>
      `<span class="pill ${cf.scope === 'canonical' ? 'canonical' : 'merge'}">
        ${cf.scope === 'canonical' ? '原有' : '合并新引入'} · ${cf.type}</span>`).join(' ');
    return `<tr class="${conflictHere.length ? 'cell-conflict' : ''}">
      <td class="item">${esc(la)}</td><td>${chips}</td><td>${badges}</td></tr>`;
  }).join('');

  $('tab-states').innerHTML = `
    <div class="grid2">
      <div>
        <div class="row" style="margin-bottom:8px">
          <button class="ghost ${kind === 'lr1' ? 'active' : ''}" data-view="lr1">规范 LR(1) 状态</button>
          <button class="ghost ${kind === 'lalr' ? 'active' : ''}" data-view="lalr">LALR 合并状态</button>
        </div>
        <div class="state-list">${list}</div>
      </div>
      <div>
        <h3 style="margin:0 0 8px">状态 ${s.id}
          <span class="muted small">身份 ${esc((kind === 'lr1' ? s.sig : s.coreId).slice(0, 18))}…</span>
        </h3>
        ${kind === 'lalr' ? `<div class="muted small">由 LR(1) 状态 ${s.canonicalIds.join(', ')} 按 LR(0) 核合并；
          每个前瞻都标注了来源状态与产生式。</div>` : ''}
        <div style="margin:8px 0">${itemsHtml}</div>
        <div class="muted small">转移：</div><div>${trans || '<span class="muted">无</span>'}</div>
        <div class="muted small" style="margin-top:10px">ACTION 格（保留全部候选，不做优先级消解）：</div>
        <table><thead><tr><th>前瞻</th><th>候选动作</th><th>冲突标记</th></tr></thead>
        <tbody>${actionRows || '<tr><td colspan="3" class="muted">空</td></tr>'}</tbody></table>
      </div>
    </div>`;

  document.querySelectorAll('[data-view]').forEach((b) =>
    b.addEventListener('click', () => {
      state.viewTable = b.dataset.view;
      state.selectedState = 0;
      renderStates();
    }));
  document.querySelectorAll('.state-item').forEach((el) =>
    el.addEventListener('click', () => {
      state.selectedState = Number(el.dataset.state);
      renderStates();
    }));
}

// ---------- rendering: full table ----------

function renderTableGrid() {
  const kind = state.viewTable;
  const table = kind === 'lr1' ? state.analysis.canonical : state.analysis.lalr;
  const terms = state.analysis.symbols.terminals; // includes EOF last
  const nts = state.analysis.symbols.nonterminals;
  const head = ['状态', ...terms, ...nts].map((h) => `<th>${esc(h)}</th>`).join('');
  const rows = table.states.map((s) => {
    const cells = [];
    for (const term of terms) {
      const acts = s.actions[term] || [];
      const cf = s.conflicts.filter((c) => c.lookahead === term);
      cells.push(`<td class="${cf.length ? 'cell-conflict' : ''}">${
        acts.map((a) =>
          `<span class="act ${a.kind}" title="贡献状态: ${a.contributors.join(', ')}">${actionText(a)}</span>`
        ).join(' ') || ''}</td>`);
    }
    for (const nt of nts) {
      const g = s.gotos[nt];
      cells.push(`<td>${g === undefined ? '' : `<span class="act accept">${g}</span>`}</td>`);
    }
    const marker = s.conflicts.some((c) => c.scope === 'merge')
      ? ' <span class="pill merge">合并冲突</span>'
      : s.conflicts.length ? ' <span class="pill canonical">原有冲突</span>' : '';
    return `<tr><td><strong>${s.id}</strong>${marker}</td>${cells.join('')}</tr>`;
  }).join('');
  $('tab-table').innerHTML = `
    <div class="row" style="margin-bottom:8px">
      <button class="ghost ${kind === 'lr1' ? 'active' : ''}" data-view="lr1">规范 LR(1) 表</button>
      <button class="ghost ${kind === 'lalr' ? 'active' : ''}" data-view="lalr">LALR 表</button>
      <span class="muted small">红框 = 该格存在冲突对；悬停候选可看贡献的 LR(1) 状态</span>
    </div>
    <div style="overflow:auto"><table><thead><tr>${head}</tr></thead><tbody>${rows}</tbody></table></div>`;
  document.querySelectorAll('[data-view]').forEach((b) =>
    b.addEventListener('click', () => { state.viewTable = b.dataset.view; renderTableGrid(); }));
}

// ---------- rendering: conflicts ----------

function conflictCard(table, cf) {
  const la = findAction(table, cf.state, cf.lookahead, cf.left);
  const ra = findAction(table, cf.state, cf.lookahead, cf.right);
  const contrib = (a) => a ? `[LR(1) 状态 ${a.contributors.join(', ')}]` : '';
  const badge = cf.scope === 'canonical'
    ? '<span class="pill canonical">原有冲突（同一 LR(1) 状态内共存）</span>'
    : '<span class="pill merge">仅合并后出现（贡献状态互不相交）</span>';
  return `<div class="conflict-card ${cf.scope === 'merge' ? 'merge' : ''}">
    <div>${badge} <span class="muted">${cf.type} · 状态 ${cf.state} · 前瞻 ${esc(cf.lookahead)}</span></div>
    <div class="item" style="margin-top:6px">
      <span class="act ${cf.left.kind}">${refText(cf.left)}</span> ${contrib(la)}
      ⟷
      <span class="act ${cf.right.kind}">${refText(cf.right)}</span> ${contrib(ra)}
    </div>
    ${cf.sharedStates.length
      ? `<div class="origin">共存的原状态：${cf.sharedStates.join(', ')}</div>`
      : '<div class="origin">两个动作没有共同的 LR(1) 贡献状态，因此不是文法本身的歧义，而是状态合并造成。</div>'}
    <div class="sources"><a data-jump="${cf.state}" data-table="${table.kind}">在状态视图中打开该格</a></div>
  </div>`;
}

function renderConflicts() {
  const c = state.analysis.canonical, l = state.analysis.lalr;
  const section = (table, title, filter, empty) => {
    const list = table.conflicts.filter(filter);
    return `<h3 style="margin:14px 0 6px">${title}（${list.length}）</h3>
      ${list.length ? list.map((cf) => conflictCard(table, cf)).join('') : `<div class="muted">${empty}</div>`}`;
  };
  $('tab-conflicts').innerHTML = `
    ${section(c, '规范 LR(1)：原有移进/归约冲突', (cf) => cf.type === 'shift-reduce', '无')}
    ${section(c, '规范 LR(1)：原有归约/归约冲突', (cf) => cf.type === 'reduce-reduce', '无')}
    ${section(l, 'LALR：仅合并后新引入的冲突（移进/归约）',
      (cf) => cf.scope === 'merge' && cf.type === 'shift-reduce', '无')}
    ${section(l, 'LALR：仅合并后新引入的冲突（归约/归约）',
      (cf) => cf.scope === 'merge' && cf.type === 'reduce-reduce', '无')}
    ${section(l, 'LALR：保留的原有冲突（合并后仍在）', (cf) => cf.scope === 'canonical', '无')}
    <div class="muted small" style="margin-top:12px">
      判定规则：两个候选若曾在同一个贡献 LR(1) 状态的同一格共存即为“原有”；
      否则它们只在 LR(0) 核合并后相遇，标为“合并新引入”。系统不使用任何默认优先级消解。
    </div>`;
  document.querySelectorAll('[data-jump]').forEach((a) =>
    a.addEventListener('click', () => {
      // Each card carries the table that owns its state, so equal state
      // numbers across the two tables can never cross-bind.
      state.viewTable = a.dataset.table;
      state.selectedState = Number(a.dataset.jump);
      switchTab('states');
      renderStates();
    }));
}

// ---------- rendering: trace ----------

function renderTrace() {
  if (!state.trace) {
    $('tab-trace').innerHTML = '<div class="muted">设置 token 后点击“解析（逐步）”。</div>';
    return;
  }
  const tr = state.trace;
  const step = tr.steps[state.stepIndex] || tr.steps[0];
  const statusBadge = tr.status === 'accepted'
    ? '<span class="pill ok">已接受</span>'
    : tr.status === 'conflict'
      ? '<span class="pill canonical">停在冲突格</span>'
      : '<span class="pill canonical">出错</span>';

  const stackRows = step.stackBefore.map((f, i) =>
    `<tr><td>${i}</td><td>${f.state}</td><td>${esc(f.symbol || '∅')}</td></tr>`).join('');
  const cellHtml = step.cell.length ? step.cell.map((a) =>
    `<span class="act ${a.kind}">${actionText(a)}</span>`).join(' ') : '<span class="muted">空</span>';

  const stepNav = tr.steps.map((s, i) =>
    `<button class="ghost small ${i === state.stepIndex ? 'active' : ''}" data-step="${i}"
      style="padding:3px 8px;margin:2px">${i}:${s.kind}</button>`).join(' ');

  let conflictPanel = '';
  if (tr.status === 'conflict' && state.stepIndex === tr.steps.length - 1) {
    const stop = tr.conflict;
    conflictPanel = `<div class="conflict-card choose">
      <h3 style="margin:0 0 6px">冲突格 ACTION[${stop.state}, ${esc(stop.lookahead)}]
        <span class="muted small">状态身份 ${esc(stop.stateIdentity.slice(0, 24))}…</span></h3>
      <div class="muted small">解析不会自行挑选第一个候选。请显式选择（选择按项目集身份保存，文法改动后自动重新匹配）：</div>
      <div style="margin-top:8px">${stop.candidates.map((a, i) =>
        `<button data-choice="${i}">${actionText(a)} — ${refText(a)}</button>`).join('')}</div>
    </div>`;
  }

  $('tab-trace').innerHTML = `
    <div class="row">${statusBadge}
      <span class="muted">表：${tr.table === 'lr1' ? '规范 LR(1)' : 'LALR(1)'} · 步数 ${tr.steps.length}</span>
      <button class="ghost" id="stepFirst">⏮</button>
      <button class="ghost" id="stepPrev">◀ 上一步</button>
      <button class="ghost" id="stepNext">下一步 ▶</button>
      <button class="ghost" id="stepLast">⏭</button>
    </div>
    <div style="margin:8px 0">${stepNav}</div>
    ${conflictPanel}
    <div class="grid2" style="margin-top:10px">
      <div>
        <h3 style="margin:0 0 6px">第 ${step.index} 步：${esc(step.kind)}${step.resolutionApplied ? '（应用显式选择）' : ''}</h3>
        <div class="muted small">当前前瞻：<span class="kbd">${esc(step.lookahead)}</span></div>
        <div style="margin:6px 0">格候选：${cellHtml}</div>
        <div>${step.chosen ? `<strong>实际动作：</strong><span class="act ${step.chosen.kind}">${actionText(step.chosen)}</span>` : ''}</div>
        <div class="small" style="margin-top:6px">${esc(step.note || '')}</div>
        ${step.ruleId ? `<div class="small">归约产生式：<span class="item">${esc(step.ruleLhs)} → ${esc(rhsText(step.ruleRhs))}</span></div>` : ''}
      </div>
      <div>
        <h3 style="margin:0 0 6px">栈（动作前）</h3>
        <table class="stack-table"><thead><tr><th>#</th><th>状态</th><th>符号</th></tr></thead>
        <tbody>${stackRows}</tbody></table>
        <h3 style="margin:10px 0 6px">剩余 token（动作前）</h3>
        <div class="item">${step.remainingBefore.map(esc).join(' ')}</div>
        <h3 style="margin:10px 0 6px">动作后</h3>
        <div class="small">栈顶状态 ${step.stackAfter.length ? step.stackAfter[step.stackAfter.length - 1].state : '∅'} ·
          剩余 <span class="item">${step.remainingAfter.map(esc).join(' ')}</span></div>
      </div>
    </div>`;

  $('stepFirst').onclick = () => { state.stepIndex = 0; renderTrace(); };
  $('stepPrev').onclick = () => { state.stepIndex = Math.max(0, state.stepIndex - 1); renderTrace(); };
  $('stepNext').onclick = () => { state.stepIndex = Math.min(tr.steps.length - 1, state.stepIndex + 1); renderTrace(); };
  $('stepLast').onclick = () => { state.stepIndex = tr.steps.length - 1; renderTrace(); };
  document.querySelectorAll('[data-step]').forEach((b) =>
    b.addEventListener('click', () => { state.stepIndex = Number(b.dataset.step); renderTrace(); }));
  document.querySelectorAll('[data-choice]').forEach((b) =>
    b.addEventListener('click', () => chooseCandidate(Number(b.dataset.choice))));
}

async function chooseCandidate(i) {
  const stop = state.trace.conflict;
  const a = stop.candidates[i];
  const tableKind = state.trace.table;
  const res = {
    stateIdentity: stop.stateIdentity,
    lookahead: stop.lookahead,
    kind: a.kind,
    ruleId: a.ruleId || undefined,
    targetIdentity: a.kind === 'shift' ? identityOf(tableKind, a.state) : undefined,
  };
  state.resolutions.set(`${tableKind}:${res.stateIdentity}\u0000${res.lookahead}`, res);
  await runParse();
}

// ---------- tabs / wiring ----------

function switchTab(name) {
  for (const t of ['states', 'table', 'conflicts', 'trace']) {
    $('tab-' + t).hidden = t !== name;
  }
  document.querySelectorAll('[data-tab]').forEach((b) =>
    b.classList.toggle('active', b.dataset.tab === name));
  // Re-render on entry so a table-kind switch made in another tab is reflected.
  if (state.analysis) {
    if (name === 'states') renderStates();
    else if (name === 'table') renderTableGrid();
    else if (name === 'conflicts') renderConflicts();
    else renderTrace();
  }
}

function renderAll() {
  if (!state.analysis) return;
  $('inputMsg').innerHTML = '';
  renderSummary();
  renderStates();
  renderTableGrid();
  renderConflicts();
  renderTrace();
}

function init() {
  $('grammarInput').value = JSON.stringify(SAMPLES.normal.grammar, null, 2);
  $('tokensInput').value = SAMPLES.normal.tokens;
  document.querySelectorAll('[data-sample]').forEach((b) =>
    b.addEventListener('click', () => {
      const s = SAMPLES[b.dataset.sample];
      $('grammarInput').value = JSON.stringify(s.grammar, null, 2);
      $('tokensInput').value = s.tokens;
      state.resolutions.clear();
      buildGrammar();
    }));
  document.querySelectorAll('[data-tab]').forEach((b) =>
    b.addEventListener('click', () => switchTab(b.dataset.tab)));
  $('buildBtn').addEventListener('click', buildGrammar);
  $('parseBtn').addEventListener('click', runParse);
  $('resetBtn').addEventListener('click', () => {
    state.resolutions.clear();
    toast('已清空全部显式选择');
    if (state.trace) runParse();
  });
  $('tableSelect').addEventListener('change', () => { state.trace = null; renderTrace(); });
  buildGrammar();
}

init();
