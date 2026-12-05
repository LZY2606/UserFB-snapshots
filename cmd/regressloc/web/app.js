'use strict';

// Browser UI for the Go regression localizer. All state lives in Go; this
// script only renders snapshots and posts small commands to /api/*.

const $ = (id) => document.getElementById(id);

const state = {
  snapshot: null,        // {session, analysis, saved}
  selected: null,        // selected graph node
  busy: false,
};

const DEMOS = {
  normal: {
    parents: {r: [], a: ['r'], b: ['a'], z: ['b']},
    good: ['r'], bad: ['z'], skipped: [],
  },
  counterexample: {
    parents: {r: [], a: ['r'], b: ['r'], z: ['a', 'b']},
    good: ['r'], bad: ['a', 'b', 'z'], skipped: [],
  },
  recovery: {
    parents: {r: [], a: ['r'], z: ['a']},
    good: ['z'], bad: ['a'], skipped: [],
  },
};

const DEMO_ORACLE = {
  normal: {a: 'pass', b: 'fail'},
};

function demoOracle(which) {
  return DEMO_ORACLE[which] || {};
}

function splitIds(text) {
  return String(text || '').split(/[,，\s]+/).map((s) => s.trim()).filter(Boolean);
}

async function api(path, body) {
  const res = await fetch(path, {
    method: body === undefined ? 'GET' : 'POST',
    headers: body === undefined ? {} : {'Content-Type': 'application/json'},
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  const data = await res.json().catch(() => ({error: '响应不是有效 JSON'}));
  if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
  return data;
}

function setError(id, msg) {
  const el = $(id);
  if (!msg) { el.hidden = true; el.textContent = ''; return; }
  el.hidden = false;
  el.textContent = msg;
}

function nowText(iso) {
  if (!iso) return '';
  const d = new Date(iso);
  return Number.isNaN(d.getTime()) ? iso : d.toLocaleString();
}

function chip(text, cls) {
  const span = document.createElement('span');
  span.className = 'node-chip ' + (cls || '');
  span.textContent = text;
  return span;
}

function fillNodes(container, nodes, cls) {
  container.replaceChildren();
  if (!nodes || !nodes.length) {
    const empty = document.createElement('span');
    empty.className = 'node-chip unknown';
    empty.textContent = '（空）';
    container.appendChild(empty);
    return;
  }
  for (const n of nodes) container.appendChild(chip(n, cls));
}

function nodeClass(session, analysis, node) {
  const v = session.facts.verdicts[node];
  const cls = [];
  if (session.facts.skipped[node]) cls.push('skip');
  else if (v === 'pass') cls.push('pass');
  else if (v === 'fail') cls.push('fail');
  else cls.push('unknown');
  if (analysis && analysis.candidates.includes(node)) cls.push('cand');
  if (analysis && analysis.confirmed.includes(node)) cls.push('confirmed');
  return cls.join(' ');
}

async function refresh() {
  const data = await api('/api/state');
  state.snapshot = data;
  render();
}

function render() {
  const snap = state.snapshot;
  if (!snap || !snap.session) {
    $('connState').textContent = '未载入';
    $('connState').className = 'pill';
    $('answerPanel').hidden = true;
    $('graphPanel').hidden = true;
    $('historyPanel').hidden = true;
    renderSaved(snap ? snap.saved : []);
    return;
  }
  const {session, analysis} = snap;
  $('connState').textContent = analysis.consistent ? '调查进行中' : '假设被反驳';
  $('connState').className = 'pill ' + (analysis.consistent ? 'ok' : 'warn');
  $('answerPanel').hidden = false;
  $('graphPanel').hidden = false;
  $('historyPanel').hidden = false;
  $('graphVersion').textContent = `图版本 v${session.graphVersion}`;

  $('graphText').value = JSON.stringify(session.graph, null, 2);
  $('goodText').value = Object.keys(session.facts.verdicts).filter((k) => session.facts.verdicts[k] === 'pass').join(', ');
  $('badText').value = Object.keys(session.facts.verdicts).filter((k) => session.facts.verdicts[k] === 'fail').join(', ');
  $('skippedText').value = Object.keys(session.facts.skipped).join(', ');
  $('oracleText').value = session.oracle && Object.keys(session.oracle).length
    ? JSON.stringify(session.oracle)
    : '';

  renderAnswer(analysis, snap.releasable || []);
  renderGraph(session, analysis);
  renderHistory(session);
  renderSaved(snap.saved);
}

function renderReleasable(items) {
  const box = $('releasableBox');
  const list = $('releasableList');
  list.replaceChildren();
  if (!items || !items.length) { box.hidden = true; return; }
  box.hidden = false;
  for (const item of items) {
    const row = document.createElement('div');
    row.className = 'releasable-item';
    row.appendChild(chip(item.node, item.verdict === 'pass' ? 'pass' : 'fail'));
    const label = document.createElement('span');
    label.className = 'releasable-result';
    label.textContent = item.verdict === 'pass' ? '（结果：通过）' : '（结果：失败）';
    row.appendChild(label);
    const btn = document.createElement('button');
    btn.className = 'ghost';
    btn.textContent = '释放';
    btn.addEventListener('click', () => act('/api/release', {kind: 'release', node: item.node}));
    row.appendChild(btn);
    list.appendChild(row);
  }
}

function renderAnswer(a, releasable) {
  renderReleasable(releasable);
  $('analysisMessage').textContent = a.message || '';
  const badge = $('consistentBadge');
  badge.textContent = a.consistent ? '单调假设相容' : '单调假设冲突';
  badge.className = 'badge ' + (a.consistent ? 'good' : 'bad');

  $('conflictBox').hidden = !!a.consistent;
  if (!a.consistent) {
    $('conflictNote').textContent = a.conflict ? a.conflict.note : '';
    renderConflictPath(a.conflict ? a.conflict.path : []);
    $('normalBox').hidden = true;
    return;
  }
  $('normalBox').hidden = false;

  $('candidateCount').textContent = a.candidates.length;
  fillNodes($('candidateList'), a.candidates, 'cand');
  $('confirmedCount').textContent = a.confirmed.length;
  fillNodes($('confirmedList'), a.confirmed, 'cand');
  $('scopeCount').textContent = a.scope.length;
  fillNodes($('scopeList'), a.scope, '');

  const rec = a.recommendation;
  $('recommendBox').hidden = !rec;
  $('noRecBox').hidden = !!rec;
  if (rec) {
    $('recNode').textContent = rec.node;
    $('recWhy').textContent = rec.explanation;
    fillNodes($('passNodes'), rec.pass.feasible ? rec.pass.candidates : [], 'cand');
    fillNodes($('failNodes'), rec.fail.feasible ? rec.fail.candidates : [], 'cand');
    $('passCount').textContent = rec.pass.feasible ? `→ 候选 ${rec.pass.count} 个` : '→ 不可行';
    $('failCount').textContent = rec.fail.feasible ? `→ 候选 ${rec.fail.count} 个` : '→ 不可行';
    $('passNote').textContent = rec.pass.note || '';
    $('failNote').textContent = rec.fail.note || '';
  } else {
    $('noRecText').textContent = a.message;
    fillNodes($('survivorNodes'), a.candidates, 'cand');
  }

  renderOptions(a);
}

function renderConflictPath(path) {
  const wrap = $('conflictPath');
  wrap.replaceChildren();
  if (!path || !path.length) return;
  path.forEach((n, i) => {
    if (i > 0) {
      const arrow = document.createElement('span');
      arrow.className = 'arrow';
      arrow.textContent = '→';
      wrap.appendChild(arrow);
    }
    // First node is marked failed; the last gets its observed verdict marked.
    const cls = i === 0 ? 'bad' : (i === path.length - 1 ? 'good' : '');
    const el = document.createElement('span');
    el.className = 'path-node ' + cls;
    let suffix = '';
    const verdict = state.snapshot && state.snapshot.session.facts.verdicts[n];
    if (verdict) suffix = verdict === 'pass' ? ' ✓通过' : ' ✗失败';
    el.textContent = n + suffix;
    wrap.appendChild(el);
  });
}

function renderOptions(a) {
  const box = $('optionsBox');
  const tbody = $('optionsBody');
  tbody.replaceChildren();
  if (!a.options || !a.options.length) { box.hidden = true; return; }
  box.hidden = false;
  const bestNode = a.recommendation ? a.recommendation.node : null;
  for (const opt of a.options) {
    const tr = document.createElement('tr');
    if (opt.node === bestNode) tr.className = 'best';
    const td = (text) => { const c = document.createElement('td'); c.textContent = text; tr.appendChild(c); };
    td(opt.node);
    td(opt.pass.feasible ? `{${opt.pass.candidates.join(', ')}} (${opt.pass.count})` : '不可行 (0)');
    td(opt.fail.feasible ? `{${opt.fail.candidates.join(', ')}} (${opt.fail.count})` : '不可行 (0)');
    td(String(opt.worstSize));
    td(String(opt.sumSize));
    td(opt.distinguish ? '是' : '否');
    tbody.appendChild(tr);
  }
}

// --- Graph rendering: layered SVG, parents left of children -----------------

function layoutGraph(parents) {
  const ids = Object.keys(parents).sort();
  const children = {};
  for (const id of ids) children[id] = [];
  for (const id of ids) for (const p of parents[id]) children[p].push(id);

  const depth = {};
  const calc = (id) => {
    if (depth[id] !== undefined) return depth[id];
    const ps = parents[id];
    depth[id] = ps.length ? Math.max(...ps.map((p) => calc(p))) + 1 : 0;
    return depth[id];
  };
  for (const id of ids) calc(id);

  const byDepth = {};
  for (const id of ids) (byDepth[depth[id]] = byDepth[depth[id]] || []).push(id);
  const layers = Object.keys(byDepth).map(Number).sort((a, b) => a - b);
  const maxRows = Math.max(1, ...layers.map((d) => byDepth[d].length));

  const colW = 130, rowH = 60, padX = 30, padY = 30;
  const width = padX * 2 + Math.max(0, layers.length - 1) * colW + 90;
  const height = Math.max(padY * 2 + rowH, padY * 2 + maxRows * rowH);
  const pos = {};
  for (const d of layers) {
    const list = byDepth[d];
    list.forEach((id, i) => {
      pos[id] = {
        x: padX + d * colW,
        y: padY + (height - padY * 2 - (list.length - 1) * rowH) / 2 + i * rowH,
      };
    });
  }
  return {ids, pos, width, height};
}

function renderGraph(session, analysis) {
  const parents = session.graph;
  const {ids, pos, width, height} = layoutGraph(parents);
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('class', 'graph-svg');
  svg.setAttribute('width', width);
  svg.setAttribute('height', height);

  const defs = document.createElementNS('http://www.w3.org/2000/svg', 'defs');
  defs.innerHTML = `
    <marker id="arrow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto">
      <path d="M0,0 L10,5 L0,10" fill="#2a2f3a"/>
    </marker>
    <marker id="arrow-conf" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto">
      <path d="M0,0 L10,5 L0,10" fill="#a371f7"/>
    </marker>`;
  svg.appendChild(defs);

  const conflictPairs = new Set();
  if (!analysis.consistent && analysis.conflict && analysis.conflict.path) {
    const p = analysis.conflict.path;
    for (let i = 0; i + 1 < p.length; i += 1) conflictPairs.add(p[i] + '\u0000' + p[i + 1]);
  }

  const nodeW = 54, nodeH = 30;
  for (const id of ids) {
    for (const p of parents[id]) {
      const from = pos[p], to = pos[id];
      const line = document.createElementNS('http://www.w3.org/2000/svg', 'line');
      line.setAttribute('x1', from.x + nodeW);
      line.setAttribute('y1', from.y + nodeH / 2);
      line.setAttribute('x2', to.x);
      line.setAttribute('y2', to.y + nodeH / 2);
      line.setAttribute('class', 'graph-edge' + (conflictPairs.has(p + '\u0000' + id) ? ' on-path' : ''));
      svg.appendChild(line);
    }
  }

  for (const id of ids) {
    const g = document.createElementNS('http://www.w3.org/2000/svg', 'g');
    g.setAttribute('class', 'graph-node ' + nodeClass(session, analysis, id));
    g.setAttribute('transform', `translate(${pos[id].x},${pos[id].y})`);
    g.dataset.node = id;
    g.addEventListener('click', () => selectNode(id));

    const rect = document.createElementNS('http://www.w3.org/2000/svg', 'rect');
    rect.setAttribute('width', nodeW);
    rect.setAttribute('height', nodeH);
    rect.setAttribute('rx', '7');
    g.appendChild(rect);

    const text = document.createElementNS('http://www.w3.org/2000/svg', 'text');
    text.setAttribute('x', nodeW / 2);
    text.setAttribute('y', nodeH / 2 + 4.5);
    text.setAttribute('text-anchor', 'middle');
    text.textContent = id;
    g.appendChild(text);

    g.appendChild(verdictGlyph(session, id, nodeW, nodeH));
    svg.appendChild(g);
  }

  $('graphWrap').replaceChildren(svg);
  if (state.selected && ids.includes(state.selected)) {
    $('nodeActions').hidden = false;
    $('selNode').textContent = state.selected;
  } else {
    state.selected = null;
    $('nodeActions').hidden = true;
  }
}

// A tiny tick in the node corner: ✓ pass, ✗ fail, ⤼ skipped, blank unknown.
function verdictGlyph(session, id, nodeW, nodeH) {
  const mark = document.createElementNS('http://www.w3.org/2000/svg', 'text');
  const v = session.facts.verdicts[id];
  let glyph = '';
  if (session.facts.skipped[id]) glyph = '⤼';
  else if (v === 'pass') glyph = '✓';
  else if (v === 'fail') glyph = '✗';
  mark.setAttribute('x', nodeW - 6);
  mark.setAttribute('y', 12);
  mark.setAttribute('text-anchor', 'end');
  mark.setAttribute('font-size', '11');
  mark.textContent = glyph;
  return mark;
}

function selectNode(id) {
  state.selected = id;
  $('nodeActions').hidden = false;
  $('selNode').textContent = id;
}

function renderHistory(session) {
  const wrap = $('historyList');
  wrap.replaceChildren();
  const events = session.history || [];
  if (!events.length) {
    const p = document.createElement('p');
    p.className = 'empty';
    p.textContent = '尚无记录。载入后开始测试，每一步都会留痕。';
    wrap.appendChild(p);
    return;
  }
  for (const ev of events.slice().reverse()) {
    const item = document.createElement('div');
    item.className = 'history-item ' + (ev.kind === 'graph-edit' ? 'graph-edit' : '') + (ev.kind === 'cancel' ? ' cancel' : '');
    const head = document.createElement('div');
    head.className = 'history-head';
    head.textContent = describeEvent(ev);
    const meta = document.createElement('div');
    meta.className = 'history-meta';
    meta.textContent = nowText(ev.at);
    item.appendChild(head);
    item.appendChild(meta);

    const body = document.createElement('div');
    body.className = 'history-body';
    if (ev.decision) {
      const d = ev.decision;
      body.textContent = `若通过 → {${d.pass.candidates.join(', ')}} (${d.pass.count})；若失败 → {${d.fail.candidates.join(', ')}} (${d.fail.count})；最坏 ${d.worstSize}，之和 ${d.sumSize}。`;
    } else if (ev.kind === 'graph-edit') {
      body.textContent = ev.note || '图版本切换';
      if (ev.facts) {
        const parts = Object.entries(ev.facts.verdicts || {}).map(([k, v]) => `${k}=${v}`);
        body.textContent += parts.length ? `；当时的已知结果：${parts.join('，')}。` : '；当时没有已知结果。';
      }
      if (ev.graph) body.textContent += '；保存了此版本的图快照。';
    } else if ((ev.kind === 'test' || ev.kind === 'release') && ev.beforeCandidates) {
      body.textContent = `测试前候选 {${ev.beforeCandidates.join(', ')}} → 测试后候选 {${(ev.afterCandidates || []).join(', ')}}。`;
    } else if ((ev.kind === 'skip' || ev.kind === 'unskip' || ev.kind === 'cancel') && ev.beforeCandidates) {
      const same = JSON.stringify(ev.beforeCandidates) === JSON.stringify(ev.afterCandidates);
      const set = `{${(ev.afterCandidates || []).join(', ')}}`;
      body.textContent = same
        ? `候选集合保持 ${set}；此操作不改变候选，只改变可测集合。`
        : `候选 {${ev.beforeCandidates.join(', ')}} → ${set}。`;
    }
    item.appendChild(body);
    wrap.appendChild(item);
  }
}

function describeEvent(ev) {
  switch (ev.kind) {
    case 'test': {
      const base = `测试 ${ev.node}：${ev.verdict === 'pass' ? '通过' : '失败'}`;
      return ev.previousVerdict ? `${base}（改自${ev.previousVerdict === 'pass' ? '通过' : '失败'}）` : base;
    }
    case 'release': return `释放 ${ev.node} 的可释放结果：${ev.verdict === 'pass' ? '通过' : '失败'}`;
    case 'skip': return `跳过 ${ev.node}（保持未知）`;
    case 'unskip': return `取消跳过 ${ev.node}`;
    case 'cancel': return `取消测试 ${ev.node}（不算跳过）`;
    case 'graph-edit': return `图变更 · v${ev.graphVersion ?? '?'}`;
    case 'save': return `保存调查（${ev.note || ''}）`;
    default: return ev.kind;
  }
}

function renderSaved(items) {
  const wrap = $('savedList');
  wrap.replaceChildren();
  if (!items || !items.length) {
    const p = document.createElement('p');
    p.className = 'empty';
    p.textContent = '暂无保存';
    wrap.appendChild(p);
    return;
  }
  for (const item of items) {
    const row = document.createElement('div');
    row.className = 'saved-item';
    const left = document.createElement('div');
    const name = document.createElement('div');
    name.className = 'name';
    name.textContent = item.name;
    const when = document.createElement('div');
    when.className = 'when';
    when.textContent = nowText(item.modified);
    left.appendChild(name); left.appendChild(when);
    const open = document.createElement('button');
    open.className = 'ghost';
    open.textContent = '打开';
    open.addEventListener('click', () => openSaved(item.name));
    row.appendChild(left); row.appendChild(open);
    wrap.appendChild(row);
  }
}

async function openSaved(name) {
  setError('inputError', '');
  try {
    await api('/api/open', {note: name});
    state.selected = null;
    await refresh();
  } catch (err) {
    setError('inputError', err.message);
  }
}

async function act(path, body) {
  if (state.busy) return;
  state.busy = true;
  setError('inputError', '');
  try {
    await api(path, body);
    await refresh();
  } catch (err) {
    setError('inputError', err.message);
  } finally {
    state.busy = false;
  }
}

function currentRecNode() {
  const snap = state.snapshot;
  return snap && snap.analysis && snap.analysis.recommendation ? snap.analysis.recommendation.node : null;
}

function actIfNode(path, body, node) {
  if (!node) {
    setError('inputError', '当前没有可操作的节点（先载入调查或选中一个节点）');
    return;
  }
  act(path, {...body, node});
}

function loadDemo(which) {
  const demo = DEMOS[which];
  $('graphText').value = JSON.stringify(demo.parents, null, 2);
  $('goodText').value = demo.good.join(', ');
  $('badText').value = demo.bad.join(', ');
  $('skippedText').value = demo.skipped.join(', ');
  const oracle = demoOracle(which);
  $('oracleText').value = Object.keys(oracle).length ? JSON.stringify(oracle) : '';
  loadInvestigation();
}

async function loadInvestigation() {
  setError('inputError', '');
  let parents;
  try {
    parents = JSON.parse($('graphText').value);
  } catch (err) {
    setError('inputError', '提交图 JSON 解析失败：' + err.message);
    return;
  }
  let oracle;
  const oracleRaw = $('oracleText').value.trim();
  if (oracleRaw) {
    try {
      oracle = JSON.parse(oracleRaw);
    } catch (err) {
      setError('inputError', '可释放结果 JSON 解析失败：' + err.message);
      return;
    }
    if (!oracle || typeof oracle !== 'object' || Array.isArray(oracle)) {
      setError('inputError', '可释放结果必须是 JSON 对象：节点 → pass/fail');
      return;
    }
  }
  await act('/api/load', {
    parents,
    good: splitIds($('goodText').value),
    bad: splitIds($('badText').value),
    skipped: splitIds($('skippedText').value),
    oracle: oracle || {},
  });
}

async function applyGraph() {
  setError('inputError', '');
  let parents;
  try {
    parents = JSON.parse($('graphText').value);
  } catch (err) {
    setError('inputError', '提交图 JSON 解析失败：' + err.message);
    return;
  }
  if (!state.snapshot || !state.snapshot.session) {
    setError('inputError', '先载入一个调查，再替换图');
    return;
  }
  await act('/api/graph', {parents, note: '用户在页面上替换提交图'});
}

async function saveCurrent() {
  if (!state.snapshot || !state.snapshot.session) {
    setError('inputError', '还没有可保存的调查');
    return;
  }
  await act('/api/save', {note: $('saveName').value});
}

function bind() {
  $('btnLoad').addEventListener('click', loadInvestigation);
  $('btnApplyGraph').addEventListener('click', applyGraph);
  $('btnSave').addEventListener('click', saveCurrent);
  $('btnDemoNormal').addEventListener('click', () => loadDemo('normal'));
  $('btnDemoCounter').addEventListener('click', () => loadDemo('counterexample'));
  $('btnDemoRecovery').addEventListener('click', () => loadDemo('recovery'));
  $('btnReset').addEventListener('click', () => {
    state.snapshot = null;
    state.selected = null;
    $('graphText').value = '';
    $('goodText').value = '';
    $('badText').value = '';
    $('skippedText').value = '';
    $('oracleText').value = '';
    setError('inputError', '');
    render();
  });

  $('btnPass').addEventListener('click', () => actIfNode('/api/action', {kind: 'test', verdict: 'pass'}, currentRecNode()));
  $('btnFail').addEventListener('click', () => actIfNode('/api/action', {kind: 'test', verdict: 'fail'}, currentRecNode()));
  $('btnSkip').addEventListener('click', () => actIfNode('/api/skip', {kind: 'skip'}, currentRecNode()));
  $('btnCancel').addEventListener('click', () => actIfNode('/api/cancel', {kind: 'cancel'}, currentRecNode()));

  $('btnNodePass').addEventListener('click', () => actIfNode('/api/action', {kind: 'test', verdict: 'pass'}, state.selected));
  $('btnNodeFail').addEventListener('click', () => actIfNode('/api/action', {kind: 'test', verdict: 'fail'}, state.selected));
  $('btnNodeSkip').addEventListener('click', () => actIfNode('/api/skip', {kind: 'skip'}, state.selected));
  $('btnNodeUnskip').addEventListener('click', () => actIfNode('/api/unskip', {kind: 'unskip'}, state.selected));
}

async function main() {
  bind();
  try {
    await refresh();
  } catch (err) {
    setError('inputError', err.message);
  }
  // ?demo=... makes browser demonstrations reproducible.
  const params = new URLSearchParams(location.search);
  const demo = params.get('demo');
  if (demo && DEMOS[demo] && (!state.snapshot || !state.snapshot.session)) {
    loadDemo(demo);
  }
}

main();
