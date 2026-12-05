/* LR 状态合并实验室 —— 原生 JS，无框架、无构建。
 * 所有状态/格的跨编辑恢复都使用服务端给出的身份键（stateKey / cellKey /
 * action.key），绝不使用数字状态号作为存储或绑定依据。 */
(function () {
  'use strict';

  const CHOICE_STORE = 'lrlab.choices.v1';
  const $ = (sel, root) => (root || document).querySelector(sel);
  const $$ = (sel, root) => Array.from((root || document).querySelectorAll(sel));

  const esc = (s) => String(s == null ? '' : s)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');

  function loadChoices() {
    try { return JSON.parse(localStorage.getItem(CHOICE_STORE) || '{}') || {}; }
    catch (e) { return {}; }
  }
  function saveChoices() {
    try { localStorage.setItem(CHOICE_STORE, JSON.stringify(state.choices)); } catch (e) { /* 隐私模式等 */ }
    renderChoiceMemory();
  }

  const state = {
    examples: [],
    analysis: null,
    grammar: null,      // 发给服务端的文法对象
    tokens: [],
    tab: 'conflicts',
    sel: {
      lr1: { stateKey: null, terminal: null },
      lalr: { stateKey: null, terminal: null },
    },
    choices: loadChoices(),
    parse: null,
    autoOn: false,
    autoTimer: null,
    conflictChoice: null, // 当前冲突面板选中的 action.key
  };

  /* ---------------- API ---------------- */
  async function apiJSON(method, path, body) {
    const opts = { method, headers: { 'Content-Type': 'application/json' } };
    if (body !== undefined) opts.body = JSON.stringify(body);
    const res = await fetch(path, opts);
    let data = null;
    try { data = await res.json(); } catch (e) { throw new Error('服务端返回了无法解析的响应（HTTP ' + res.status + '）'); }
    if (!res.ok || data.ok === false) throw new Error(data.error || ('请求失败 HTTP ' + res.status));
    return data;
  }

  /* ---------------- 初始化 / 示例 ---------------- */
  async function init() {
    bindStaticEvents();
    try {
      const data = await apiJSON('GET', '/api/examples');
      state.examples = data.examples || [];
      const sel = $('#exampleSelect');
      sel.innerHTML = state.examples.map(e =>
        `<option value="${esc(e.id)}">${esc(e.name)}</option>`).join('');
      sel.addEventListener('change', () => loadExample(sel.value, true));
      const first = state.examples.find(e => e.id === 'merge-trap') || state.examples[0];
      if (first) {
        sel.value = first.id;
        await loadExample(first.id, false); // 首次载入即构建
      }
      $('#serverPill').textContent = 'API 已连接';
    } catch (e) {
      $('#serverPill').textContent = 'API 未连接';
      showFormError('无法连接 Go 服务（/api/examples）：' + e.message +
        '。请在仓库根目录运行 `go run .` 后刷新本页。');
    }
  }

  function findExample(id) { return state.examples.find(e => e.id === id); }

  function loadExample(id, doBuild) {
    const ex = findExample(id);
    if (!ex) return;
    $('#exampleDesc').textContent = ex.description + ' 预期：' + ex.expected;
    $('#grammarInput').value = JSON.stringify(ex.grammar, null, 2);
    $('#tokensInput').value = JSON.stringify(ex.tokens || []);
    hideError();
    if (doBuild) return build();
    return build();
  }

  function bindStaticEvents() {
    $('#buildBtn').addEventListener('click', build);
    $('#formatBtn').addEventListener('click', () => {
      try { $('#grammarInput').value = JSON.stringify(JSON.parse($('#grammarInput').value), null, 2); hideError(); }
      catch (e) { showFormError('JSON 无法格式化：' + e.message); }
    });
    $$('#tabs .tab').forEach(btn => btn.addEventListener('click', () => switchTab(btn.dataset.tab)));

    $('#parseStartBtn').addEventListener('click', startParse);
    $('#parseStepBtn').addEventListener('click', () => stepParse(undefined));
    $('#parseAutoBtn').addEventListener('click', toggleAuto);
    $('#parseResetBtn').addEventListener('click', resetParse);
    $('#clearChoicesBtn').addEventListener('click', () => {
      state.choices = {}; saveChoices(); state.conflictChoice = null;
      if (state.parse && state.parse.status === 'await_choice') renderConflictPanel();
    });
  }

  function switchTab(name) {
    state.tab = name;
    $$('#tabs .tab').forEach(b => b.classList.toggle('active', b.dataset.tab === name));
    ['conflicts', 'lr1', 'lalr', 'parse'].forEach(t =>
      $('#tab-' + t).classList.toggle('hidden', t !== name));
    if (name === 'parse' && state.parse) renderParse();
  }

  function showFormError(msg) { const el = $('#formError'); el.textContent = msg; el.classList.remove('hidden'); }
  function hideError() { $('#formError').classList.add('hidden'); $('#formError').textContent = ''; }

  /* ---------------- 构建 ---------------- */
  async function build() {
    stopAuto();
    hideError();
    $('#tokenWarn').classList.add('hidden');
    let grammar;
    try { grammar = JSON.parse($('#grammarInput').value); }
    catch (e) { showFormError('文法 JSON 解析失败：' + e.message); return; }
    let tokens;
    const tv = $('#tokensInput').value.trim();
    if (!tv) tokens = [];
    else {
      try {
        tokens = JSON.parse(tv);
        if (!Array.isArray(tokens)) throw new Error('token 必须是 JSON 数组');
      } catch (e) {
        tokens = tv.split(/[\s,]+/).filter(Boolean); // 容错：逗号/空白分隔
      }
      tokens = tokens.map(String);
    }
    $('#buildStatus').textContent = '构建中…';
    $('#buildBtn').disabled = true;
    try {
      const data = await apiJSON('POST', '/api/analyze', { grammar, tokens });
      state.analysis = data.analysis;
      state.grammar = grammar;
      state.tokens = tokens;
      state.parse = null;
      state.conflictChoice = null;
      restoreSelectionAfterEdit();
      renderAll();
      const a = state.analysis;
      $('#buildStatus').textContent = a.truncated
        ? `⚠ incomplete：LR(1) 已构造 ${a.lr1.stateCount} 态（上限 ${a.maxStates}）`
        : `构建完成：LR(1) ${a.lr1.stateCount} 态 / LALR ${a.lalr.stateCount} 态；LR(1) 冲突 ${a.lr1.conflicts.length} 对，合并新增 ${a.mergeOnlyConflicts.length} 对`;
    } catch (e) {
      showFormError('构表失败：' + e.message);
      $('#buildStatus').textContent = '';
    } finally {
      $('#buildBtn').disabled = false;
    }
  }

  /* 编辑文法后按项目集身份恢复选择；旧数字编号绝不参与。 */
  function restoreSelectionAfterEdit() {
    const a = state.analysis;
    const pickDefault = (scope) => {
      const t = a[scope];
      const mergeNew = scope === 'lalr' ? (a.mergeOnlyConflicts[0]) : null;
      if (mergeNew) return { stateKey: mergeNew.stateKey, terminal: mergeNew.terminal };
      const cf = t.conflicts[0];
      if (cf) return { stateKey: cf.stateKey, terminal: cf.terminal };
      return { stateKey: t.states[0] ? t.states[0].key : null, terminal: null };
    };
    ['lr1', 'lalr'].forEach(scope => {
      const cur = state.sel[scope];
      const table = a[scope];
      const exists = cur.stateKey && table.states.some(s => s.key === cur.stateKey);
      if (!exists) state.sel[scope] = pickDefault(scope);
      else if (cur.terminal && !table.action[stateIdByKey(table, cur.stateKey)]?.[cur.terminal]) {
        // 格还在但该终端格消失了：保留状态，清空终端选择
        state.sel[scope].terminal = null;
      }
    });
  }

  function stateIdByKey(table, key) {
    const st = table.states.find(s => s.key === key);
    return st ? String(st.id) : null;
  }

  /* ---------------- 总渲染 ---------------- */
  function renderAll() {
    renderSummary();
    renderIncomplete();
    renderConflictLists();
    renderStateBrowser('lr1');
    renderStateBrowser('lalr');
    renderTables('lr1');
    renderTables('lalr');
    renderCellInspector('lr1');
    renderCellInspector('lalr');
    renderMergeMap();
    renderParseEmpty();
    renderChoiceMemory();
    if (state.analysis.tokenError) {
      const w = $('#tokenWarn');
      w.textContent = 'token 校验问题：' + state.analysis.tokenError + '（构表仍展示；解析前请修正 token）';
      w.classList.remove('hidden');
    }
  }

  function renderSummary() {
    const a = state.analysis;
    const lr1SR = a.lr1.shiftReduceConflicts.length;
    const lr1RR = a.lr1.reduceReduceConflicts.length;
    const newN = a.mergeOnlyConflicts.length;
    const lalrPairs = a.lalr.conflicts.length;
    const bar = $('#summaryBar');
    bar.classList.remove('hidden');
    bar.innerHTML = `
      <div class="stat"><span class="stat-label">规范 LR(1) 状态</span><span class="stat-value">${a.lr1.stateCount}</span></div>
      <div class="stat"><span class="stat-label">LALR 合并后状态</span><span class="stat-value">${a.lalr.stateCount}</span></div>
      <div class="stat ${lr1SR ? 'warn' : 'ok'}"><span class="stat-label">LR(1) 原有 移进/归约 对</span><span class="stat-value">${lr1SR}</span></div>
      <div class="stat ${lr1RR ? 'bad' : 'ok'}"><span class="stat-label">LR(1) 原有 归约/归约 对</span><span class="stat-value">${lr1RR}</span></div>
      <div class="stat ${newN ? 'new' : 'ok'}"><span class="stat-label">合并新增冲突对</span><span class="stat-value">${newN}</span></div>
      <div class="stat ${lalrPairs ? 'warn' : 'ok'}"><span class="stat-label">LALR 全部冲突对</span><span class="stat-value">${lalrPairs}</span></div>`;
  }

  function renderIncomplete() {
    const b = $('#incompleteBanner');
    if (state.analysis.truncated) {
      b.textContent = '⚠ ' + state.analysis.notice;
      b.classList.remove('hidden');
    } else b.classList.add('hidden');
  }

  /* ---------------- 冲突清单 ---------------- */
  function targetLabel(scope, a) {
    const table = state.analysis[scope];
    const st = table.states.find(s => s.id === a.state);
    return st ? st.label : ('#' + a.state);
  }
  function actionText(scope, a) {
    if (a.kind === 'shift') return `移进 → ${esc(targetLabel(scope, a))}`;
    if (a.kind === 'reduce') return `归约 ${esc(a.prodDisplay || a.prodId)}`;
    return '接受 $';
  }

  function conflictCard(cf, scope) {
    const kindBadge = cf.kind === 'shift-reduce'
      ? '<span class="badge badge-sr">移进/归约</span>'
      : '<span class="badge badge-rr">归约/归约</span>';
    const classBadge = cf.scope === 'lalr'
      ? (cf.mergeNew ? '<span class="badge badge-new">合并新增</span>'
                     : '<span class="badge badge-original">原有（合并后仍在）</span>')
      : '<span class="badge badge-original">规范表原有</span>';
    let src = '';
    if (cf.sources && cf.sources.length) {
      src = `<div class="cc-src">贡献原格：${cf.sources.map(s =>
        `${esc(s.label)}×${esc(cf.terminal)}=[${s.actions.map(x => actionText('lr1', x)).join('；') || '空'}]${s.hasPair ? '（含该对）' : ''}`
      ).join(' ｜ ')}</div>`;
    }
    const saved = state.choices[cf.cellKey];
    const savedTag = saved ? `<span class="badge badge-kernel">已记忆选择 ${esc(saved)}</span>` : '';
    return `<button class="conflict-card" data-scope="${cf.scope}" data-key="${esc(cf.stateKey)}" data-term="${esc(cf.terminal)}" data-cell="${esc(cf.cellKey)}">
      <div class="cc-top">
        <span class="cc-cell">${esc(cf.stateLabel)} · 终端 ${esc(cf.terminal === '$' ? '$ (EOF)' : cf.terminal)}</span>
        ${kindBadge}${classBadge}${savedTag}
      </div>
      <div class="cc-pair">
        <span class="chip ${cf.actionA.kind === 'shift' ? 'act-shift' : cf.actionA.kind === 'reduce' ? 'act-reduce' : 'act-accept'}">${actionText(cf.scope, cf.actionA)}</span>
        <span class="cc-vs">⚈</span>
        <span class="chip ${cf.actionB.kind === 'shift' ? 'act-shift' : cf.actionB.kind === 'reduce' ? 'act-reduce' : 'act-accept'}">${actionText(cf.scope, cf.actionB)}</span>
      </div>
      ${src}
    </button>`;
  }

  function renderConflictLists() {
    const a = state.analysis;
    $('#cnt-lr1-sr').textContent = a.lr1.shiftReduceConflicts.length;
    $('#cnt-lr1-rr').textContent = a.lr1.reduceReduceConflicts.length;
    $('#cnt-merge-new').textContent = a.mergeOnlyConflicts.length;
    fillConflictList('#list-lr1-sr', a.lr1.shiftReduceConflicts, 'lr1', '无 LR(1) 移进/归约冲突：规范表在这些格上候选唯一。');
    fillConflictList('#list-lr1-rr', a.lr1.reduceReduceConflicts, 'lr1', '无 LR(1) 归约/归约冲突。');
    fillConflictList('#list-merge-new', a.mergeOnlyConflicts, 'lalr',
      '没有「仅合并后出现」的冲突：LALR 核合并且未引入新的动作对。');
    $$('.conflict-card').forEach(btn => btn.addEventListener('click', () => {
      const scope = btn.dataset.scope === 'lr1' ? 'lr1' : 'lalr';
      state.sel[scope] = { stateKey: btn.dataset.key, terminal: btn.dataset.term };
      switchTab(scope);
      renderStateBrowser(scope);
      renderTables(scope);
      renderCellInspector(scope);
      const inspector = $('#' + scope + 'CellInspector');
      inspector.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
    }));
  }
  function fillConflictList(sel, confs, scope, emptyMsg) {
    const el = $(sel);
    if (!confs.length) { el.innerHTML = `<div class="empty-list">${esc(emptyMsg)}</div>`; return; }
    el.innerHTML = confs.map(cf => conflictCard(cf, scope)).join('');
  }

  /* ---------------- 状态浏览器 ---------------- */
  function renderStateBrowser(scope) {
    const table = state.analysis[scope];
    const sel = state.sel[scope];
    const list = $('#' + scope + 'StateList');
    list.innerHTML = table.states.map(st => {
      const active = st.key === sel.stateKey ? ' active' : '';
      const merge = scope === 'lalr' && st.sourceLr1States && st.sourceLr1States.length > 1
        ? `<span class="sb-merge">合并 ${st.sourceLr1States.map(i => 'I' + i).join('+')}</span>` : '';
      const meta = scope === 'lr1'
        ? `${st.items.length} 项目 · 核 ${st.kernel.length}`
        : `${st.items.length} 项目 · 源 ${(st.sourceLr1States || []).map(i => 'I' + i).join(',')}`;
      return `<button class="state-btn${active}" data-key="${esc(st.key)}">
        <span class="sb-label">${esc(st.label)}</span>
        <span class="sb-meta">${esc(meta)}</span>${merge}
      </button>`;
    }).join('');
    $$('.state-btn', list).forEach(b => b.addEventListener('click', () => {
      state.sel[scope].stateKey = b.dataset.key;
      state.sel[scope].terminal = null;
      renderStateBrowser(scope);
      renderStateDetail(scope);
      renderTables(scope);
      renderCellInspector(scope);
    }));
    renderStateDetail(scope);
  }

  function itemDisplayHTML(it) {
    // 服务端 Display 已含 · 与 →；这里把点标记染红：基于 dot 重新拼装更稳。
    const rhs = it.epsilon ? ['ε'] : it.rhs;
    let body;
    if (it.epsilon) {
      body = `${esc(it.lhs)} → <span class="dot-mark">·</span> ε`;
    } else if (it.dot === 0) {
      body = `${esc(it.lhs)} → <span class="dot-mark">·</span> ${esc(rhs.join(' '))}`;
    } else if (it.dot >= rhs.length) {
      body = `${esc(it.lhs)} → ${esc(rhs.join(' '))} <span class="dot-mark">·</span>`;
    } else {
      body = `${esc(it.lhs)} → ${esc(rhs.slice(0, it.dot).join(' '))} <span class="dot-mark">·</span> ${esc(rhs.slice(it.dot).join(' '))}`;
    }
    const la = it.lookaheads.map(l => `<span class="la-chip" title="前瞻 ${esc(l === '$' ? 'EOF $' : l)}">${esc(l)}</span>`).join('');
    const kernelTag = it.kernel ? '<span class="badge badge-kernel">核</span>' : '';
    let extra = '';
    if (it.derivedFrom && it.derivedFrom.length) {
      extra = '<div class="deriv-list"><strong>前瞻闭包来源：</strong>' +
        it.derivedFrom.slice(0, 6).map(d =>
          `<div><code>${esc(d.fromProdId)}@${d.fromDot}</code> 前瞻 ${esc(d.fromLookahead)} ` +
          `经 ${esc(d.rule)} → 子项目前瞻 <code>${esc(d.toLookahead)}</code></div>`).join('') +
        (it.derivedFrom.length > 6 ? `<div>…其余 ${it.derivedFrom.length - 6} 条推导</div>` : '') + '</div>';
    }
    if (it.provenance && it.provenance.length) {
      extra = '<div class="prov-list">' + it.provenance.map(p =>
        `<div class="prov-row"><span class="prov-la">${esc(p.la)}</span> ← ` +
        p.sources.map(s => `<button class="prov-src" data-scope="lr1" data-state="${s.lr1State}" title="跳转到 ${s.label} 的产生式 ${esc(s.prodId)} 点 ${s.dot}">${esc(s.label)} · ${esc(s.prodId)}@${s.dot}</button>`).join(' ') +
        '</div>').join('') + '</div>';
    }
    return `<div class="item-row${it.kernel ? ' kernel-item' : ''}">
      <div class="item-line">
        <span class="item-display">${body}</span>
        <span class="la-chips">${la}</span>
        <span class="item-tags">${kernelTag}</span>
      </div>${extra}</div>`;
  }

  function renderStateDetail(scope) {
    const table = state.analysis[scope];
    const key = state.sel[scope].stateKey;
    const st = table.states.find(s => s.key === key) || table.states[0];
    if (!st) { $('#' + scope + 'StateDetail').innerHTML = '<span class="muted">无状态</span>'; return; }
    state.sel[scope].stateKey = st.key;
    const trans = st.transitions.map(tv => {
      const target = table.states.find(s => s.id === tv.to);
      const label = tv.capped ? '（上限截断）' : (target ? target.label : ('I' + tv.to));
      const isNT = state.analysis.grammar.nonterminals.includes(tv.symbol);
      return `<span class="chip ${isNT ? 'act-reduce' : 'act-shift'}" style="cursor:pointer" data-goto-scope="${scope}" data-goto-key="${esc(tv.toKey || '')}" data-goto-id="${tv.to}">` +
        `${esc(tv.symbol)} → ${esc(label)}</span>`;
    }).join(' ');
    const sourceBlock = scope === 'lalr' && st.sourceLr1States && st.sourceLr1States.length
      ? `<div class="sd-core">合并来源 LR(1) 状态：${st.sourceLr1States.map(i =>
          `<button class="prov-src" data-jump-lr1="${i}">I${i}</button>`).join(' ')}</div>`
      : '';
    $('#' + scope + 'StateDetail').innerHTML = `
      <div class="sd-head"><h3>${esc(st.label)}</h3>
        <span class="muted">${scope === 'lr1' ? '规范 LR(1) 项目集（身份含前瞻）' : 'LALR 合并状态（身份为 LR(0) 核）'}</span></div>
      <div class="sd-key">${esc(st.key)}</div>
      <div class="sd-core">核身份：${esc(st.coreKey)}</div>
      ${sourceBlock}
      <div style="margin:10px 0 6px" class="muted"><strong>项目（${st.items.length}）</strong>，蓝左边条为 LR(0) 核项目：</div>
      ${st.items.map(itemDisplayHTML).join('')}
      <div style="margin:12px 0 6px" class="muted"><strong>出边：</strong></div>
      <div class="la-chips" style="gap:6px">${trans || '<span class="muted">无</span>'}</div>`;
    $$('[data-goto-key]', $('#' + scope + 'StateDetail')).forEach(el => el.addEventListener('click', () => {
      const k = el.dataset.gotoKey;
      if (k && table.states.some(s => s.key === k)) {
        state.sel[scope].stateKey = k;
        renderStateBrowser(scope); renderStateDetail(scope); renderTables(scope);
      }
    }));
    $$('[data-jump-lr1]', $('#' + scope + 'StateDetail')).forEach(btn => btn.addEventListener('click', () => {
      const id = Number(btn.dataset.jumpLr1);
      const ls = state.analysis.lr1.states.find(s => s.id === id);
      if (ls) { state.sel.lr1 = { stateKey: ls.key, terminal: null }; switchTab('lr1'); renderStateBrowser('lr1'); renderTables('lr1'); renderCellInspector('lr1'); }
    }));
    $$('.prov-src[data-state]', $('#' + scope + 'StateDetail')).forEach(btn => btn.addEventListener('click', () => {
      const id = Number(btn.dataset.state);
      const ls = state.analysis.lr1.states.find(s => s.id === id);
      if (ls) { state.sel.lr1 = { stateKey: ls.key, terminal: null }; switchTab('lr1'); renderStateBrowser('lr1'); renderTables('lr1'); renderCellInspector('lr1'); }
    }));
  }

  /* ---------------- 表 ---------------- */
  function actionChip(scope, a) {
    const cls = a.kind === 'shift' ? 'act-shift' : a.kind === 'reduce' ? 'act-reduce' : 'act-accept';
    let text;
    if (a.kind === 'shift') text = `移进 ${esc(targetLabel(scope, a))}`;
    else if (a.kind === 'reduce') text = `归约 ${esc(a.prodId)}`;
    else text = '接受';
    return `<span class="chip ${cls}" title="${esc(a.label || '')}">${text}</span>`;
  }

  function cellConflictClasses(scope, stateKey, term) {
    const table = state.analysis[scope];
    const cellKey = stateKey + '@' + term;
    const pairs = table.conflicts.filter(c => c.cellKey === cellKey);
    const cls = [];
    if (pairs.some(c => c.kind === 'shift-reduce')) cls.push('cell-sr');
    if (pairs.some(c => c.kind === 'reduce-reduce')) cls.push('cell-rr');
    if (scope === 'lalr' && pairs.some(c => c.mergeNew)) cls.push('cell-new');
    return { cls: cls.join(' '), pairs };
  }

  function renderTables(scope) {
    renderActionTable(scope);
    renderGotoTable(scope);
  }

  function renderActionTable(scope) {
    const table = state.analysis[scope];
    const cols = table.columns;
    const sel = state.sel[scope];
    let html = `<table class="lr-table"><thead><tr><th class="corner">状态 ＼ 前瞻</th>` +
      cols.map(c => `<th>${esc(c === '$' ? '$ EOF' : c)}</th>`).join('') + `</tr></thead><tbody>`;
    for (const st of table.states) {
      html += `<tr><th class="row-head" data-row-state="${esc(st.key)}" title="查看 ${esc(st.label)} 项目集">${esc(st.label)}</th>`;
      for (const c of cols) {
        const acts = (table.action[String(st.id)] && table.action[String(st.id)][c]) || [];
        const { cls } = cellConflictClasses(scope, st.key, c);
        const selected = sel.stateKey === st.key && sel.terminal === c ? ' selected' : '';
        const body = acts.length
          ? `<div class="cell-actions">${acts.map(a => actionChip(scope, a)).join('')}</div>`
          : `<span class="cell-empty">·</span>`;
        html += `<td class="cell ${cls}${selected}" data-state-key="${esc(st.key)}" data-state-id="${st.id}" data-term="${esc(c)}">${body}</td>`;
      }
      html += '</tr>';
    }
    html += '</tbody></table>';
    $('#' + scope + 'ActionTable').innerHTML = html;
    $$('#' + scope + 'ActionTable td.cell').forEach(td => td.addEventListener('click', () => {
      state.sel[scope] = { stateKey: td.dataset.stateKey, terminal: td.dataset.term };
      renderActionTable(scope);
      renderCellInspector(scope);
    }));
    $$('#' + scope + 'ActionTable th.row-head').forEach(th => th.addEventListener('click', () => {
      state.sel[scope].stateKey = th.dataset.rowState;
      state.sel[scope].terminal = null;
      renderStateBrowser(scope); renderStateDetail(scope); renderActionTable(scope); renderCellInspector(scope);
    }));
  }

  function renderGotoTable(scope) {
    const table = state.analysis[scope];
    const nts = state.analysis.grammar.nonterminals;
    let html = `<table class="lr-table"><thead><tr><th class="corner">状态 ＼ 非终结符</th>` +
      nts.map(n => `<th>${esc(n)}</th>`).join('') + `</tr></thead><tbody>`;
    for (const st of table.states) {
      html += `<tr><th class="row-head" data-row-state="${esc(st.key)}">${esc(st.label)}</th>`;
      for (const nt of nts) {
        const tid = table.goto[String(st.id)] && table.goto[String(st.id)][nt];
        if (tid == null || tid < 0) html += `<td class="cell"><span class="goto-dash">—</span></td>`;
        else {
          const target = table.states.find(s => s.id === tid);
          html += `<td class="cell"><span class="goto-val" data-goto-key="${esc(target ? target.key : '')}" data-goto-id="${tid}">${esc(target ? target.label : 'I' + tid)}</span></td>`;
        }
      }
      html += '</tr>';
    }
    html += '</tbody></table>';
    $('#' + scope + 'GotoTable').innerHTML = html;
    $$('#' + scope + 'GotoTable .goto-val').forEach(el => el.addEventListener('click', () => {
      const k = el.dataset.gotoKey;
      if (k && table.states.some(s => s.key === k)) {
        state.sel[scope].stateKey = k; state.sel[scope].terminal = null;
        renderStateBrowser(scope); renderStateDetail(scope); renderActionTable(scope); renderCellInspector(scope);
      }
    }));
    $$('#' + scope + 'GotoTable th.row-head').forEach(th => th.addEventListener('click', () => {
      state.sel[scope].stateKey = th.dataset.rowState;
      renderStateBrowser(scope); renderStateDetail(scope);
    }));
  }

  /* ---------------- 格检查器（候选 + 动作对溯源） ---------------- */
  function renderCellInspector(scope) {
    const box = $('#' + scope + 'CellInspector');
    const sel = state.sel[scope];
    if (!sel.stateKey || !sel.terminal) { box.innerHTML = ''; return; }
    const table = state.analysis[scope];
    const st = table.states.find(s => s.key === sel.stateKey);
    const term = sel.terminal;
    const acts = (table.action[String(st.id)] && table.action[String(st.id)][term]) || [];
    const pairs = table.conflicts.filter(c => c.cellKey === st.key + '@' + term);
    let html = `<div class="inspector">
      <h4>选中格：${esc(st.label)} × ${esc(term === '$' ? '$ (EOF)' : term)} ${pairs.length ? '<span class="badge badge-sr">冲突格</span>' : '<span class="badge badge-kernel">唯一动作</span>'}</h4>
      <div class="cell-key-line">cellKey = ${esc(st.key)} @ ${esc(term)}</div>`;
    if (!acts.length) {
      html += '<p class="muted">该格为空（解析到此会报错）。</p>';
    } else {
      html += '<div class="candidate-list">' + acts.map(a => `
        <div class="candidate-card">
          <span class="cc-kind">${actionChip(scope, a)}</span>
          <div class="cc-body">
            <div class="cc-label">${esc(a.label || '')}</div>
            <div class="cc-key">action.key = ${esc(a.key)}</div>
          </div>
        </div>`).join('') + '</div>';
    }
    if (pairs.length) {
      html += '<div><strong>候选动作对标记：</strong></div>';
      html += pairs.map(cf => `
        <div class="pair-line">
          <div>
            ${cf.kind === 'shift-reduce' ? '<span class="badge badge-sr">移进/归约</span>' : '<span class="badge badge-rr">归约/归约</span>'}
            ${cf.scope === 'lalr'
              ? (cf.mergeNew ? '<span class="badge badge-new">仅合并后新增</span>' : '<span class="badge badge-original">原有对</span>')
              : '<span class="badge badge-original">规范 LR(1) 原有</span>'}
            <code style="margin-left:6px">${esc(cf.pairKey)}</code>
          </div>
          <div class="cc-pair">${actionText(cf.scope, cf.actionA)} ⚔ ${actionText(cf.scope, cf.actionB)}</div>
          ${cf.sources && cf.sources.length ? `<div class="source-breakdown"><table>
            <thead><tr><th>贡献原 LR(1) 状态</th><th>该格动作（映射到合并身份后比较）</th><th>该对是否共存</th></tr></thead>
            <tbody>${cf.sources.map(src => `<tr>
              <td><button class="prov-src" data-inspect-lr1="${src.lr1StateId}">${esc(src.label)}</button></td>
              <td>${src.actions.map(a => actionChip('lr1', a)).join(' ') || '<span class="muted">空</span>'}<br><span class="cc-src">映射键：${esc(src.mappedKeys.join(' , '))}</span></td>
              <td>${src.hasPair ? '<span class="badge badge-original">是 → 原有</span>' : '<span class="badge badge-new">否</span>'}</td>
            </tr>`).join('')}</tbody></table></div>` : ''}
        </div>`).join('');
    }
    html += `<div class="inspector-actions">
      <button class="btn btn-primary btn-small" id="inspectParseBtn" data-mode="${scope}">用 ${scope === 'lr1' ? 'LR(1)' : 'LALR'} 表解析当前 token 序列</button>
    </div></div>`;
    box.innerHTML = html;
    const pb = $('#inspectParseBtn', box);
    if (pb) pb.addEventListener('click', () => {
      $('#parseMode').value = scope;
      switchTab('parse');
      startParse();
    });
    $$('[data-inspect-lr1]', box).forEach(b => b.addEventListener('click', () => {
      const id = Number(b.dataset.inspectLr1);
      const ls = state.analysis.lr1.states.find(s => s.id === id);
      if (ls) { state.sel.lr1 = { stateKey: ls.key, terminal: term }; switchTab('lr1'); renderStateBrowser('lr1'); renderTables('lr1'); renderCellInspector('lr1'); }
    }));
  }

  /* ---------------- 合并映射图 ---------------- */
  function renderMergeMap() {
    const groups = state.analysis.lalr.mergeGroups || [];
    $('#mergeMap').innerHTML = groups.map(g => {
      const merged = g.lr1StateIds.length > 1;
      return `<div class="merge-chip${merged ? ' merged' : ''}">
        <span class="mc-id">${esc(g.label)}</span>
        <span class="mc-src">LR1: ${g.lr1StateIds.map(i => 'I' + i).join(' + ')}</span>
        ${merged ? '<span class="badge badge-new">核相同 → 合并</span>' : '<span class="badge badge-kernel">独立核</span>'}
      </div>`;
    }).join('');
  }

  /* ---------------- 解析回放 ---------------- */
  function renderParseEmpty() {
    $('#stackView').innerHTML = '<span class="muted">选择表并点击「开始解析」。</span>';
    $('#remainingView').innerHTML = '';
    $('#lookaheadView').textContent = '—';
    $('#lastActionView').innerHTML = '<span class="muted">—</span>';
    $('#stepLogTable tbody').innerHTML = '';
    $('#conflictPanel').classList.add('hidden');
    $('#parseStatus').textContent = '';
    $('#parseStepBtn').disabled = true;
    $('#parseAutoBtn').disabled = true;
    $('#parseResetBtn').disabled = true;
    state.conflictChoice = null;
  }

  async function startParse() {
    if (!state.analysis || !state.grammar) { showFormError('请先成功构建文法。'); return; }
    stopAuto();
    const mode = $('#parseMode').value;
    $('#parseStartBtn').disabled = true;
    try {
      const data = await apiJSON('POST', '/api/parse/start', {
        grammar: state.grammar, tokens: state.tokens, mode,
      });
      state.parse = data.session;
      state.conflictChoice = null;
      renderParse();
    } catch (e) {
      $('#parseStatus').textContent = '启动失败：' + e.message;
      $('#parseStatus').className = 'parse-status error';
    } finally {
      $('#parseStartBtn').disabled = false;
    }
  }

  async function stepParse(choiceKey) {
    if (!state.parse) return;
    const key = choiceKey !== undefined ? choiceKey : state.conflictChoice;
    try {
      const data = await apiJSON('POST', '/api/parse/step', {
        sessionId: state.parse.sessionId, choiceKey: key || '',
      });
      state.parse = data.session;
      if (state.parse.status === 'await_choice') {
        state.conflictChoice = state.choices[state.parse.conflict.cellKey] || null;
        renderConflictPanel();
      } else {
        state.conflictChoice = null;
        $('#conflictPanel').classList.add('hidden');
      }
      renderParse();
      if (state.autoOn && state.parse.status === 'running') {
        state.autoTimer = setTimeout(() => stepParse(undefined), Number($('#speedInput').value) || 650);
      } else if (state.autoOn && state.parse.status !== 'running') {
        stopAuto();
      }
    } catch (e) {
      $('#parseStatus').textContent = '步进失败：' + e.message;
      $('#parseStatus').className = 'parse-status error';
      stopAuto();
    }
  }

  function toggleAuto() {
    if (state.autoOn) { stopAuto(); return; }
    if (!state.parse) return;
    state.autoOn = true;
    $('#parseAutoBtn').textContent = '暂停自动';
    if (state.parse.status === 'running') stepParse(undefined);
    else if (state.parse.status === 'await_choice') renderConflictPanel();
  }
  function stopAuto() {
    state.autoOn = false;
    if (state.autoTimer) { clearTimeout(state.autoTimer); state.autoTimer = null; }
    const b = $('#parseAutoBtn');
    if (b) b.textContent = '自动步进';
  }
  function resetParse() {
    stopAuto();
    state.parse = null;
    state.conflictChoice = null;
    renderParseEmpty();
  }

  function renderParse() {
    const s = state.parse;
    if (!s) { renderParseEmpty(); return; }
    $('#parseStepBtn').disabled = (s.status === 'accepted' || s.status === 'error');
    $('#parseAutoBtn').disabled = (s.status === 'accepted' || s.status === 'error');
    $('#parseResetBtn').disabled = false;
    $('#parseStartBtn').disabled = false;

    const statusMap = { running: '进行中', await_choice: '停在冲突格 · 等待候选选择', accepted: '已接受 ✓', error: '解析错误 ✗' };
    const ps = $('#parseStatus');
    ps.textContent = statusMap[s.status] || s.status;
    ps.className = 'parse-status ' + s.status;

    // stack bottom -> top
    $('#stackView').innerHTML = s.stack.map((e, i) => {
      const top = i === s.stack.length - 1;
      const sym = e.symbol === '' ? '⊥ 栈底' : e.symbol;
      return `<div class="stack-chip${i === 0 ? ' bottom' : ''}${top ? ' top' : ''}">
        <span class="st-state">${esc(state.analysis[s.mode].states.find(x => x.key === e.key)?.label || ('#' + e.state))}</span>
        <span class="muted">state ${e.state}</span>
        <span class="st-sym">${esc(sym)}</span>
      </div>`;
    }).join('');

    // tokens: consumed = before pos
    $('#remainingView').innerHTML = s.tokens.map((t, i) => {
      const cls = i < s.pos ? 'tok-chip consumed' : (i === s.pos ? 'tok-chip next' : 'tok-chip');
      return `<span class="${cls}">${esc(t)}</span>`;
    }).join('') || '<span class="muted">（空序列）</span>';
    $('#lookaheadView').textContent = s.lookahead === '$' ? '$ (EOF)' : s.lookahead;

    const last = s.lastStep;
    if (last) {
      $('#lastActionView').innerHTML =
        `<div><span class="step-kind sk-${last.kind}">${stepKindName(last.kind)}</span> ${esc(last.message)}</div>` +
        (last.chosenKey ? `<div class="muted" style="margin-top:4px">人工选择：<code>${esc(last.chosenKey)}</code>（按格身份恢复的候选已确认）</div>` : '');
    } else {
      $('#lastActionView').innerHTML = '<span class="muted">会话已建立，点击「下一步」执行第一个动作。</span>';
    }

    // log
    const tb = $('#stepLogTable tbody');
    tb.innerHTML = s.steps.map(st => `<tr>
      <td>${st.seq}</td>
      <td><span class="step-kind sk-${st.kind}">${stepKindName(st.kind)}</span></td>
      <td>${esc(st.message)}</td>
      <td>${st.stack.length ? esc(state.analysis[s.mode].states.find(x => x.key === st.stack[st.stack.length - 1].key)?.label || '') : ''}</td>
      <td>[${(st.remaining || []).map(esc).join(', ')}]</td>
    </tr>`).join('');
    const logWrap = $('.log-wrap');
    if (logWrap) logWrap.scrollTop = logWrap.scrollHeight;

    if (s.status === 'await_choice' && s.conflict) renderConflictPanel();
    else $('#conflictPanel').classList.add('hidden');
  }

  function stepKindName(k) {
    return { start: '开始', shift: '移进', reduce: '归约', accept: '接受', conflict: '冲突暂停', error: '错误' }[k] || k;
  }

  function renderConflictPanel() {
    const s = state.parse;
    const panel = $('#conflictPanel');
    if (!s || s.status !== 'await_choice' || !s.conflict) { panel.classList.add('hidden'); return; }
    const cf = s.conflict;
    panel.classList.remove('hidden');
    const savedKey = state.choices[cf.cellKey];
    const savedStillExists = savedKey && cf.candidates.some(a => a.key === savedKey);
    if (!state.conflictChoice) state.conflictChoice = savedStillExists ? savedKey : null;
    let warn = '';
    if (!state.conflictChoice) warn = '<span class="choice-warn">请显式选择一个候选；系统不会自动选择第一个。</span>';
    const pairBadges = (cf.pairs || []).map(p =>
      `${p.kind === 'shift-reduce' ? '移进/归约' : '归约/归约'}：` +
      (p.mergeNew ? '合并新增对' : '原有对')).join('；');
    panel.innerHTML = `
      <h3>⛔ 停在冲突格：${esc(cf.stateLabel)} × ${esc(cf.terminal === '$' ? '$ (EOF)' : cf.terminal)}</h3>
      <div class="cell-key-line" style="font-family:var(--mono);font-size:11.5px;color:var(--ink-soft);word-break:break-all">cellKey = ${esc(cf.cellKey)}</div>
      <p class="hint" style="margin:6px 0">候选动作对标记：${esc(pairBadges || '（无配对记录）')}。下表列出该格全部 ${cf.candidates.length} 个候选：</p>
      <div class="choice-cards">
        ${cf.candidates.map((a, i) => {
          const checked = state.conflictChoice === a.key ? 'checked' : '';
          const restored = savedStillExists && savedKey === a.key ? '<span class="restored-tag">按项目集身份恢复的选择</span>' : '';
          return `<label class="choice-card">
            <input type="radio" name="conflictChoice" value="${esc(a.key)}" ${checked}>
            <span>${actionChip(s.mode, a)}</span>
            <span class="cc-body">
              <div class="cc-label">${esc(a.label)} ${restored}</div>
              <div class="cc-key">${esc(a.key)}</div>
            </span>
          </label>`;
        }).join('')}
      </div>
      <div class="conflict-actions">
        <button class="btn btn-primary" id="applyChoiceBtn">应用所选候选并执行</button>
        <button class="btn" id="viewCellBtn" type="button">在${s.mode === 'lr1' ? 'LR(1)' : 'LALR'}表中查看此格与溯源</button>
        ${warn}
      </div>`;
    $$('input[name="conflictChoice"]', panel).forEach(radio => radio.addEventListener('change', () => {
      state.conflictChoice = radio.value;
      state.choices[cf.cellKey] = radio.value; // 按格身份键记忆，编辑文法后可对应恢复
      saveChoices();
      renderConflictPanel();
    }));
    $('#applyChoiceBtn', panel).addEventListener('click', () => {
      if (!state.conflictChoice) {
        const w = $('.choice-warn', panel);
        if (w) w.textContent = '请先选择一个候选（不会自动选择第一个）。';
        return;
      }
      stopAuto();
      stepParse(state.conflictChoice);
    });
    $('#viewCellBtn', panel).addEventListener('click', () => {
      state.sel[s.mode] = { stateKey: cf.stateKey, terminal: cf.terminal };
      switchTab(s.mode);
      renderStateBrowser(s.mode); renderTables(s.mode); renderCellInspector(s.mode);
    });
  }

  function renderChoiceMemory() {
    const n = Object.keys(state.choices).length;
    const el = $('#choiceMemoryText');
    if (el) el.textContent = `已记忆 ${n} 个冲突格的候选选择（按项目集身份键保存在浏览器 localStorage；文法编辑后仅当身份键与候选仍存在时恢复）。`;
  }

  document.addEventListener('DOMContentLoaded', init);
})();
