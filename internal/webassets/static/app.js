'use strict';

// 原生 JavaScript，无任何外部依赖。所有构表/解析都由本地 Go 服务完成，
// 本文件只负责请求、渲染与基于项目集身份的选择持久化。

const $ = (id) => document.getElementById(id);
const DECISION_KEY = 'lrtool.decisions.v1';

const state = {
  build: null,          // 最近一次 /api/build 结果
  activeTable: 'canon', // 'canon' | 'lalr'
  activeStates: 'canon',
  parse: null,          // 最近一次 /api/parse 响应
  reveal: 0,            // 回放已展示到第几步
  parseBusy: false,
};

const examples = {
  counterexample: {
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
  ambiguous: {
    grammar: {
      terminals: ['+', 'id'],
      nonterminals: ['E'],
      start: 'E',
      rules: [
        { id: 'e1', lhs: 'E', rhs: ['E', '+', 'E'] },
        { id: 'e2', lhs: 'E', rhs: ['id'] },
      ],
    },
    tokens: 'id + id',
  },
  epsilon: {
    grammar: {
      terminals: ['a'],
      nonterminals: ['S', 'A'],
      start: 'S',
      rules: [
        { id: 'r1', lhs: 'S', rhs: ['S', 'a'] }, // 左递归
        { id: 'r2', lhs: 'S', rhs: ['A'] },      // 间接 nullable
        { id: 'r3', lhs: 'A', rhs: [] },          // ε 产生式
      ],
    },
    tokens: '',
  },
};

function esc(s) {
  return String(s).replace(/[&<>"']/g, (ch) => (
    { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]
  ));
}

function loadDecisions() {
  try { return JSON.parse(localStorage.getItem(DECISION_KEY)) || []; }
  catch { return []; }
}
function saveDecisions(list) {
  localStorage.setItem(DECISION_KEY, JSON.stringify(list));
}

function setMsg(el, text, cls = '') {
  el.textContent = text;
  el.className = 'msg ' + cls;
}

async function postJSON(url, body) {
  const resp = await fetch(url, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  return resp.json();
}

// ---------- 构造 ----------

async function doBuild() {
  let grammar;
  try {
    grammar = JSON.parse($('grammarInput').value);
  } catch (e) {
    setMsg($('buildMsg'), '文法 JSON 解析失败：' + e.message, 'error');
    return;
  }
  setMsg($('buildMsg'), '构造中…');
  const res = await postJSON('/api/build', grammar);
  if (!res.ok) {
    setMsg($('buildMsg'), '构造失败：' + (res.error || '未知错误'), 'error');
    return;
  }
  state.build = res;
  setMsg($('buildMsg'),
    `构造完成：规范 LR(1) 状态 ${res.canonicalStates.length} 个，LALR 合并状态 ${res.lalrStates.length} 个`
    + (res.incomplete ? '（已触发 2000 状态上限，结果不完整，不能宣称无冲突或等价）' : ''),
    'ok');
  $('summaryPanel').classList.remove('hidden');
  $('conflictPanel').classList.remove('hidden');
  $('tablePanel').classList.remove('hidden');
  $('statesPanel').classList.remove('hidden');
  $('parsePanel').classList.remove('hidden');
  renderSummary(res);
  renderConflicts(res);
  renderTables();
  renderStates();
  resetParseUI();
}

function renderSummary(res) {
  const t1 = res.canonicalTable;
  const t2 = res.lalrTable;
  $('summary').innerHTML = `
    <ul>
      <li>可空非终结符（含间接 nullable）：<b>${res.nullable.length ? esc(res.nullable.join(', ')) : '无'}</b></li>
      <li>规范 LR(1)：${res.canonicalStates.length} 个项目集；冲突 ${t1.conflicts.length} 个
        （移进/归约 ${t1.shiftReduceCount}，归约/归约 ${t1.reduceReduceCount}）</li>
      <li>LALR(1)：${res.lalrStates.length} 个合并状态；冲突 ${t2.conflicts.length} 个
        （移进/归约 ${t2.shiftReduceCount}，归约/归约 ${t2.reduceReduceCount}），
        其中 <b>${t2.mergeOnlyCount}</b> 个仅由状态合并引入</li>
      <li>结论：${
        t1.conflicts.length === 0 && t2.conflicts.length > 0
          ? '文法本身在规范 LR(1) 下无冲突，冲突完全来自 LR(0) 核合并 —— 这正是要观察的区别。'
          : t1.conflicts.length > 0
            ? '文法本身存在歧义/固有冲突，规范 LR(1) 表已出现冲突，合并不是冲突的唯一来源。'
            : '两张表均无冲突。'
      }</li>
    </ul>`;
}

function conflictText(c) {
  return `${c.actionA.text} ⟷ ${c.actionB.text}`;
}

function renderConflicts(res) {
  const fill = (ul, list, cls, which, emptyText) => {
    ul.innerHTML = '';
    if (!list.length) {
      const li = document.createElement('li');
      li.textContent = emptyText;
      li.style.opacity = '.55';
      ul.appendChild(li);
      return;
    }
    for (const c of list) {
      const li = document.createElement('li');
      li.className = cls;
      li.innerHTML = `<div><span class="pill ${cls}">${c.type === 'shift-reduce' ? '移进/归约' : '归约/归约'}</span>
        状态 <b>${c.stateId}</b>，前瞻 <code>${esc(c.symbol)}</code></div>
        <div>${esc(conflictText(c))}</div>
        <div class="meta">${c.inherent ? '两动作曾在同一规范 LR(1) 状态的同一格共存' : '两动作来自不同规范状态，合并后才相遇'}</div>`;
      li.addEventListener('click', () => {
        switchTableTab(which);
        openCellModal(which, c.stateId, c.symbol);
      });
      ul.appendChild(li);
    }
  };
  const canon = res.canonicalTable.conflicts;
  const lalr = res.lalrTable.conflicts;
  fill($('inhSR'), canon.filter((c) => c.type === 'shift-reduce'), 'inh', 'canon', '无固有移进/归约冲突');
  fill($('inhRR'), canon.filter((c) => c.type === 'reduce-reduce'), 'inh', 'canon', '无固有归约/归约冲突');
  fill($('mergeOnly'), lalr.filter((c) => c.mergeIntroduced), 'merge', 'lalr', '无合并新引入的冲突');
}

// ---------- 分析表 ----------

function currentTableDTO() {
  return state.activeTable === 'canon' ? state.build.canonicalTable : state.build.lalrTable;
}

function switchTableTab(which) {
  state.activeTable = which;
  $('tabCanon').classList.toggle('active', which === 'canon');
  $('tabLALR').classList.toggle('active', which === 'lalr');
  renderTables();
}

function renderTables() {
  const res = state.build;
  const dto = currentTableDTO();
  const actionSyms = [...res.terminals, '$'];
  const gotoSyms = res.nonterminals;
  let html = '<table class="grid"><thead><tr><th>状态</th>';
  for (const s of actionSyms) html += `<th colspan="1">${esc(s)}</th>`;
  for (const s of gotoSyms) html += `<th>${esc(s)}</th>`;
  html += '</tr></thead><tbody>';

  for (const row of dto.rows) {
    html += `<tr><td class="state-head">${row.stateId}</td>`;
    for (const sym of actionSyms) {
      const entry = row.entries.find((e) => e.symbol === sym);
      if (!entry) { html += '<td></td>'; continue; }
      const cls = ['cell'];
      if (entry.conflicts.length) cls.push('cell-conflict');
      if (entry.conflicts.some((c) => c.mergeIntroduced)) cls.push('cell-merge');
      html += `<td class="${cls.join(' ')}" data-state="${row.stateId}" data-sym="${esc(sym)}">`;
      for (const a of entry.actions) {
        html += `<span class="cell-act ${a.kind}">${esc(a.text)}</span>`;
      }
      html += '</td>';
    }
    for (const sym of gotoSyms) {
      const g = row.goto.find((x) => x.symbol === sym);
      html += g ? `<td class="goto-cell">${g.target}</td>` : '<td></td>';
    }
    html += '</tr>';
  }
  html += '</tbody></table>';
  $('tableWrap').innerHTML = html;
  $('tableWrap').querySelectorAll('td.cell').forEach((td) => {
    td.addEventListener('click', () => openCellModal(
      state.activeTable, Number(td.dataset.state), td.dataset.sym));
  });
}

function findEntry(which, stateId, sym) {
  const dto = which === 'canon' ? state.build.canonicalTable : state.build.lalrTable;
  const row = dto.rows.find((r) => r.stateId === stateId);
  return row ? row.entries.find((e) => e.symbol === sym) : null;
}

function openCellModal(which, stateId, sym) {
  const entry = findEntry(which, stateId, sym);
  if (!entry) return;
  const tableName = which === 'canon' ? '规范 LR(1)' : 'LALR(1)';
  $('modalTitle').textContent = `${tableName} 表 · 状态 ${stateId} · 前瞻 ${sym}`;
  let html = '';
  if (entry.conflicts.length) {
    html += '<p>本格冲突分类：</p><ul>';
    for (const c of entry.conflicts) {
      html += `<li><span class="pill ${c.mergeIntroduced ? 'merge' : 'inh'}">`
        + (c.mergeIntroduced ? '合并新引入' : '原有（同规范状态共存）')
        + `</span> ${c.type === 'shift-reduce' ? '移进/归约' : '归约/归约'}</li>`;
    }
    html += '</ul>';
  }
  html += '<p>候选动作（保留完整候选集合，不按优先级自动消解）：</p>';
  for (const a of entry.actions) {
    html += `<div class="state-card"><b>[${a.kind}]</b> ${esc(a.text)}
      <div class="fp">身份键：${esc(a.identity)}</div>`;
    if (a.origins && a.origins.length) {
      html += '<table class="origin-table"><thead><tr><th>来自规范 LR(1) 状态</th><th>产生式</th><th>点位置</th><th>该项目前瞻</th></tr></thead><tbody>';
      for (const o of a.origins) {
        html += `<tr><td>${o.stateId}</td><td>${esc(o.ruleId || '—')}</td><td>${o.dot ?? '—'}</td><td>${esc(o.lookahead || '—')}</td></tr>`;
      }
      html += '</tbody></table>';
    } else {
      html += '<div class="meta">该动作由当前合并状态直接产生。</div>';
    }
    html += '</div>';
  }
  $('modalBody').innerHTML = html;
  $('cellModal').classList.remove('hidden');
}

// ---------- 项目集 ----------

function switchStatesTab(which) {
  state.activeStates = which;
  $('tabCanonStates').classList.toggle('active', which === 'canon');
  $('tabLALRStates').classList.toggle('active', which === 'lalr');
  renderStates();
}

function renderStates() {
  const wrap = $('statesWrap');
  if (state.activeStates === 'canon') {
    let html = '<div class="state-grid">';
    for (const s of state.build.canonicalStates) {
      html += `<div class="state-card"><h4>I${s.id} → 合并为 L${s.mergedInto}</h4><ul>`;
      for (const it of s.items) html += `<li>${esc(it.text)}</li>`;
      html += '</ul><div class="trans">转移：'
        + (s.transitions.map((t) => `${esc(t.symbol)}→I${t.target}`).join('，') || '无')
        + `</div><div class="fp">指纹：${esc(s.fingerprint)}</div></div>`;
    }
    wrap.innerHTML = html + '</div>';
  } else {
    let html = '<div class="state-grid">';
    for (const s of state.build.lalrStates) {
      html += `<div class="state-card"><h4>L${s.id}（合并自规范状态 ${s.canonicalStates.map((x) => 'I' + x).join(', ')}）</h4>`;
      for (const it of s.items) {
        html += `<div>${esc(it.text)}　前瞻：`;
        for (const lo of it.lookaheads) {
          const multi = lo.origins.length > 1 ? 'merged' : '';
          html += `<span class="la-chip ${multi}" data-state="${s.id}" data-rule="${esc(it.ruleId)}" data-dot="${it.dot}" data-la="${esc(lo.lookahead)}">${esc(lo.lookahead)}↩${lo.origins.length}</span>`;
        }
        html += '</div>';
      }
      html += `<div class="fp">核指纹：${esc(s.fingerprint)}</div></div>`;
    }
    wrap.innerHTML = html + '</div>';
    wrap.querySelectorAll('.la-chip').forEach((chip) => {
      chip.addEventListener('click', () => openLookaheadModal(
        Number(chip.dataset.state), chip.dataset.rule, Number(chip.dataset.dot), chip.dataset.la));
    });
  }
}

function openLookaheadModal(mergedId, ruleId, dot, la) {
  const s = state.build.lalrStates.find((x) => x.id === mergedId);
  const item = s.items.find((it) => it.ruleId === ruleId && it.dot === dot);
  const lo = item.lookaheads.find((x) => x.lookahead === la);
  $('modalTitle').textContent = `LALR 状态 L${mergedId} · 前瞻 ${la} 的来源`;
  let html = `<p>项目 <code>${esc(item.text)}</code> 的前瞻 <b>${esc(la)}</b> 追溯：</p>
    <table class="origin-table"><thead><tr><th>规范 LR(1) 状态</th><th>产生式</th><th>点位置</th><th>项目前瞻</th></tr></thead><tbody>`;
  for (const o of lo.origins) {
    html += `<tr><td>I${o.stateId}</td><td>${esc(o.ruleId)}</td><td>${o.dot}</td><td>${esc(o.lookahead)}</td></tr>`;
  }
  html += '</tbody></table><p class="meta">即：该前瞻由这些规范状态中的对应 LR(1) 项目贡献，合并后在同一核上取并集。</p>';
  $('modalBody').innerHTML = html;
  $('cellModal').classList.remove('hidden');
}

// ---------- 解析回放 ----------

function tokensFromInput() {
  return $('tokenInput').value.trim().split(/\s+/).filter(Boolean);
}

function resetParseUI() {
  state.parse = null;
  state.reveal = 0;
  $('parseTrace').querySelector('tbody').innerHTML = '';
  $('conflictChoices').classList.add('hidden');
  $('parseStatus').textContent = '';
  renderDecisionList();
}

async function runParse() {
  if (!state.build || state.parseBusy) return;
  state.parseBusy = true;
  try {
    const body = {
      grammar: JSON.parse($('grammarInput').value),
      tokens: tokensFromInput(),
      whichTable: $('parseTable').value,
      decisions: loadDecisions(),
    };
    const res = await postJSON('/api/parse', body);
    if (!res.ok) {
      setMsg($('parseStatus'), '解析请求失败：' + (res.error || '未知错误'), 'error');
      return;
    }
    state.parse = res;
    state.reveal = 0;
    $('parseTrace').querySelector('tbody').innerHTML = '';
    setMsg($('parseStatus'),
      `回放就绪：共 ${res.steps.length} 步，终止状态「${statusText(res.status)}」。用“单步执行”推进。`);
    renderDecisionList();
  } finally {
    state.parseBusy = false;
  }
}

function statusText(s) {
  return { accepted: '接受', conflict: '冲突停机', error: '错误' }[s] || s;
}

function stepParse() {
  if (!state.parse) return;
  if (state.reveal >= state.parse.steps.length) return;
  const step = state.parse.steps[state.reveal];
  state.reveal++;
  appendStepRow(step, state.reveal);
  const tbody = $('parseTrace').querySelector('tbody');
  tbody.querySelectorAll('tr').forEach((tr) => tr.classList.remove('current'));
  tbody.lastElementChild?.classList.add('current');

  if (step.status === 'conflict') {
    showConflictChoices(state.parse.conflictCell);
    setMsg($('parseStatus'),
      `已在状态 ${step.stateId}、前瞻 ${step.lookahead} 的冲突格停机：请显式选择一个候选，不会自动选第一个。`,
      'error');
  } else if (state.reveal >= state.parse.steps.length) {
    setMsg($('parseStatus'), `回放结束：${statusText(state.parse.status)}`,
      state.parse.status === 'accepted' ? 'ok' : 'error');
  }
}

function appendStepRow(step, n) {
  const tr = document.createElement('tr');
  const chosen = step.chosen
    ? esc(step.chosen.text)
    : step.candidates.map((c) => esc(c.text)).join(' ｜ ');
  tr.innerHTML = `<td>${n}</td>
    <td class="stack-mono">${esc(step.stateStack.join(' '))}</td>
    <td class="stack-mono">${esc(step.symbolStack.join(' ') || '∅')}</td>
    <td class="stack-mono">${esc(step.remaining.join(' '))}</td>
    <td><code>${esc(step.lookahead)}</code></td>
    <td>${chosen}${step.message ? `<div class="meta">${esc(step.message)}</div>` : ''}</td>`;
  $('parseTrace').querySelector('tbody').appendChild(tr);
}

function showConflictChoices(cell) {
  const box = $('conflictChoices');
  box.classList.remove('hidden');
  box.innerHTML = `<p>冲突格：状态 ${cell.stateId}（核指纹 <code>${esc(cell.fingerprint.slice(0, 48))}…</code>），
    前瞻 <code>${esc(cell.symbol)}</code>。选择后按项目集身份保存，文法重编辑后仍按身份恢复，不绑定状态编号。</p>`;
  for (const cand of cell.candidates) {
    const btn = document.createElement('button');
    const originInfo = cand.origins && cand.origins.length
      ? `（来源规范状态：${[...new Set(cand.origins.map((o) => o.stateId))].join(', ')}）` : '';
    btn.textContent = `选择：${cand.text} ${originInfo}`;
    btn.addEventListener('click', () => addDecision(cell, cand));
    box.appendChild(btn);
  }
}

async function addDecision(cell, cand) {
  const list = loadDecisions();
  const dec = {
    stateFingerprint: cell.fingerprint,
    symbol: cell.symbol,
    actionIdentity: cand.identity,
    label: `${cell.symbol} @ ${cand.text}`,
  };
  // 同一项目集身份+前瞻只保留最新选择，但绝不按状态编号覆盖。
  const idx = list.findIndex((d) =>
    d.stateFingerprint === dec.stateFingerprint && d.symbol === dec.symbol);
  if (idx >= 0) list[idx] = dec; else list.push(dec);
  saveDecisions(list);
  renderDecisionList();
  await runParse();
  // 自动推进到冲突点之后，方便继续观察。
  while (state.reveal < state.parse.steps.length
         && state.parse.steps[state.reveal].status !== 'conflict') {
    stepParse();
  }
  if (state.parse.status === 'conflict') stepParse();
}

function renderDecisionList() {
  const ul = $('decisionList');
  const list = loadDecisions();
  ul.innerHTML = '';
  if (!list.length) {
    ul.innerHTML = '<li>尚无人工选择。</li>';
    return;
  }
  const used = new Set((state.parse?.usedDecisions || []).map(
    (d) => d.stateFingerprint + '|' + d.symbol + '|' + d.actionIdentity));
  list.forEach((d, i) => {
    const li = document.createElement('li');
    const matched = used.has(`${d.stateFingerprint}|${d.symbol}|${d.actionIdentity}`);
    li.innerHTML = `<code>${esc(d.symbol)}</code> 上选择 <b>${esc(d.label)}</b>
      <span class="meta">（身份 ${esc(d.stateFingerprint.slice(0, 32))}…）</span>
      ${state.parse ? (matched ? '<span class="pill inh">本次回放已应用</span>' : '<span class="pill merge">当前文法未匹配</span>') : ''}`;
    const del = document.createElement('button');
    del.textContent = '删除';
    del.addEventListener('click', () => {
      const cur = loadDecisions();
      cur.splice(i, 1);
      saveDecisions(cur);
      renderDecisionList();
    });
    li.appendChild(del);
    ul.appendChild(li);
  });
}

// ---------- 事件绑定 ----------

function init() {
  $('grammarInput').value = JSON.stringify(examples.counterexample.grammar, null, 2);
  document.querySelectorAll('[data-example]').forEach((btn) => {
    btn.addEventListener('click', () => {
      const ex = examples[btn.dataset.example];
      $('grammarInput').value = JSON.stringify(ex.grammar, null, 2);
      $('tokenInput').value = ex.tokens;
      setMsg($('buildMsg'), '已载入示例，点击“构造两张表”。');
    });
  });
  $('buildBtn').addEventListener('click', doBuild);
  $('tabCanon').addEventListener('click', () => switchTableTab('canon'));
  $('tabLALR').addEventListener('click', () => switchTableTab('lalr'));
  $('tabCanonStates').addEventListener('click', () => switchStatesTab('canon'));
  $('tabLALRStates').addEventListener('click', () => switchStatesTab('lalr'));
  $('parseStart').addEventListener('click', runParse);
  $('parseStep').addEventListener('click', stepParse);
  $('modalClose').addEventListener('click', () => $('cellModal').classList.add('hidden'));
  $('cellModal').addEventListener('click', (e) => {
    if (e.target === $('cellModal')) $('cellModal').classList.add('hidden');
  });
  renderDecisionList();
  doBuild();
}

init();
