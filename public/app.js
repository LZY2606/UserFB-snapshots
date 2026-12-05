// 原生浏览器树形检查器。
//
// 职责边界：
//  * 本文件不接触对象本身，只通过 /api 与 Node 宿主通信；
//  * 每个展开/求值响应都带 pauseId。响应代次与当前树不匹配时一律丢弃，
//    即使句柄号恰好相同；
//  * “展开”只渲染宿主返回的描述符；“求值”才发 evaluate；
//  * 求值回复先进入右侧面板，用户点“应用”或“手动释放”后才处理。
//
// 所有内容都用 textContent 写入，绝不拼接 HTML。

const API = '/api';

async function api(method, params = {}) {
  const response = await fetch(API, {
    method: 'POST',
    headers: {'content-type': 'application/json'},
    body: JSON.stringify({method, params}),
  });
  const body = await response.json().catch(() => ({ok: false, error: 'bad-response'}));
  return body;
}

const $ = (id) => document.getElementById(id);
const el = (tag, className, text) => {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
};

/* ────────────────────────── 状态 ────────────────────────── */

const state = {
  pauseId: null,
  generation: 0,
  roots: [],
  expansions: new Map(), // handle -> {node, own, inherited, needsRefresh, stale}
  staleHandles: [],      // 上一次代次展开过的句柄，仅用于提示
  queued: new Map(),     // replyId -> reply（服务器尚未释放）
  applied: new Map(),    // `${handle}\u0000${key}` -> 已应用的回复
  metrics: {total: 0, getters: []},
  baseline: null,
  logLines: [],
  pendingEval: new Set(),
};

let toastTimer = null;
function toast(message, bad = false) {
  let box = document.querySelector('.toast');
  if (!box) {
    box = el('div', 'toast');
    document.body.appendChild(box);
  }
  box.textContent = message;
  box.classList.toggle('bad', bad);
  box.classList.add('show');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => box.classList.remove('show'), 4200);
}

function log(message, bad = false) {
  state.logLines.push({message, bad});
  if (state.logLines.length > 80) state.logLines.shift();
  renderLog();
}

function renderLog() {
  const list = $('log');
  list.textContent = '';
  for (const line of state.logLines) list.appendChild(el('li', line.bad ? 'bad' : '', line.message));
  list.scrollTop = list.scrollHeight;
}

/* ────────────────────────── 暂停 / 恢复 ────────────────────────── */

async function startPause() {
  const data = await api('pause');
  if (!data.ok) { toast('暂停失败', true); return; }
  state.pauseId = data.pauseId;
  state.generation = data.generation;
  state.roots = data.roots;
  state.expansions.clear();
  state.queued.clear();
  state.applied.clear();
  state.staleHandles = [];
  state.metrics = data.metrics || {total: 0, getters: []};
  applyChrome();
  renderRoots();
  renderTree();
  renderReplies();
  renderMetrics();
  log(`暂停 #${data.generation}（${data.pauseId}）：建立 ${data.roots.length} 个根句柄。`);
  toast(`已暂停，代次 ${data.pauseId}。展开只列描述符，不会调用 getter。`);
}

async function resume(reason = '手动恢复运行') {
  const ending = state.pauseId;
  const data = await api('resume');
  if (!data.ok) { toast('恢复失败', true); return; }
  state.staleHandles = [...state.expansions.keys()];
  state.pauseId = null;
  state.roots = [];
  state.expansions.clear();
  state.queued.clear();
  state.applied.clear();
  applyChrome();
  renderRoots();
  renderTree();
  renderReplies();
  log(`${reason}：${ending} 的全部句柄与未完成求值失效（句柄 ${data.invalidated?.handles ?? 0}，回复 ${data.invalidated?.replies ?? 0}）。`, true);
  toast(`已恢复运行；${ending} 的句柄与未完成求值全部作废。再次暂停会建立新代次。`);
  await refreshMetrics();
}

/* ────────────────────────── 根节点 ────────────────────────── */

function renderRoots() {
  const box = $('roots');
  box.textContent = '';
  for (const root of state.roots) {
    const chip = el('button', 'root-chip');
    chip.type = 'button';
    chip.title = root.hint || '';
    chip.appendChild(el('strong', '', `#${root.handle} `));
    chip.appendChild(document.createTextNode(`${root.label} · ${root.summary}`));
    chip.addEventListener('click', () => toggle(root.handle));
    box.appendChild(chip);
  }
}

/* ────────────────────────── 展开与树渲染 ────────────────────────── */

async function toggle(handle, {includeInherited = null} = {}) {
  if (!state.pauseId) { toast('先暂停再展开', true); return; }
  if (state.expansions.has(handle)) {
    state.expansions.delete(handle);
    renderTree();
    return;
  }
  const wantInherited = includeInherited === null ? $('opt-inherited').checked : includeInherited;
  const response = await api('expand', {handle, includeInherited: wantInherited, pauseId: state.pauseId});
  if (!response.ok) {
    if (response.stale) { staleResponse(response, handle); return; }
    toast(`展开失败：${response.error}`, true);
    return;
  }
  if (response.pauseId !== state.pauseId) {
    log(`丢弃展开响应：响应属于 ${response.pauseId}，当前是 ${state.pauseId}。`, true);
    toast('树已换代次，旧的展开结果被丢弃。', true);
    return;
  }
  state.expansions.set(response.handle, {
    node: response.node,
    own: response.own,
    inherited: response.inherited,
    needsRefresh: false,
  });
  renderTree();
  renderMetricsSample(response.counterSample);
}

function staleResponse(response, handle) {
  const reason = response.reason === 'no-active-pause' ? '当前没有暂停' : response.reason || '句柄已失效';
  log(`句柄 #${handle} 已失效（${reason}）。`, true);
  toast(`句柄 #${handle} 属于旧暂停代次，已失效；请重新暂停。`, true);
}

function renderTree() {
  const tree = $('tree');
  tree.textContent = '';
  if (!state.pauseId) {
    const stale = state.staleHandles.length;
    tree.appendChild(el('p', 'empty', stale
      ? `恢复运行后旧树全部作废（上一代次共有 ${stale} 个已展开节点失效）。点击“暂停并检查”建立新代次。`
      : '点击“暂停并检查”开始。树中的节点属于当前暂停代次；恢复运行后全部失效。'));
    if (stale) {
      const ghosts = el('div', 'children');
      for (const handle of state.staleHandles.slice(0, 10)) ghosts.appendChild(el('div', 'row stale-row', `（失效句柄 #${handle} · 旧代次）`));
      if (stale > 10) ghosts.appendChild(el('div', 'desc', `…另有 ${stale - 10} 个失效句柄`));
      tree.appendChild(ghosts);
    }
    return;
  }
  for (const root of state.roots) {
    const expansion = state.expansions.get(root.handle);
    const box = el('div', 'node');
    const head = el('div', 'row root-row');
    const twisty = el('button', 'twisty', expansion ? '▾' : '▸');
    twisty.type = 'button';
    twisty.setAttribute('aria-label', `展开根 ${root.label}`);
    twisty.addEventListener('click', () => toggle(root.handle));
    head.appendChild(twisty);
    head.appendChild(el('strong', 'key', `#${root.handle} · ${root.label}`));
    head.appendChild(el('span', 'value', root.summary));
    if (root.hint) head.appendChild(el('span', 'desc', root.hint));
    if (expansion && expansion.needsRefresh) head.appendChild(el('span', 'flag truncated', '需要刷新'));
    box.appendChild(head);
    if (expansion) box.appendChild(renderExpansion(expansion, root.handle, 0));
    tree.appendChild(box);
  }
}

function renderExpansion(expansion, handle, depth) {
  const container = el('div', 'children');
  if (depth > 32) {
    container.appendChild(el('div', 'desc', '（层级过深，停止渲染）'));
    return container;
  }
  for (const item of expansion.own) container.appendChild(renderProperty(item, handle, depth));
  if (expansion.inherited && expansion.inherited.loaded) renderInherited(container, expansion.inherited, handle, depth);
  if (!expansion.own.length && !(expansion.inherited && expansion.inherited.groups.length)) {
    container.appendChild(el('div', 'desc', '（没有自身属性）'));
  }
  return container;
}

function renderInherited(container, inherited, handle, depth) {
  if (!inherited.groups.length) {
    container.appendChild(el('div', 'desc', '（原型链上没有可展示的继承属性）'));
    return;
  }
  for (const group of inherited.groups) {
    container.appendChild(el('div', 'group-label', `继承分组 · 第 ${group.level} 层 · ${group.fromSummary} · 来源句柄 #${group.fromHandle}`));
    container.appendChild(el('div', 'group-note', '继承属性单独分组；与自身同名时不会被合并，而是标记为“被遮蔽”。'));
    const box = el('div', 'children');
    for (const item of group.items) box.appendChild(renderProperty(item, handle, depth + 1));
    container.appendChild(box);
  }
  if (inherited.shadowed && inherited.shadowed.length) {
    container.appendChild(el('div', 'group-note',
      `更远的原型层还有 ${inherited.shadowed.map((x) => `${x.key}@第${x.level}层`).join('、')}（被更近的同名属性遮蔽，未重复展示）`));
  }
}

function renderProperty(item, ownerHandle, depth) {
  const row = el('div', 'row');
  row.dataset.key = item.key;
  const desc = item.descriptor || {};
  const isAccessor = desc.kind === 'accessor';
  const laterApplied = state.applied.get(`${ownerHandle}\u0000${item.key}`);

  // 循环边只显示回链，绝不再渲染子树（否则会无限递归）。
  const hasChildren = item.childHandle !== null && item.childHandle !== undefined && !item.truncated && !item.circular;
  if (hasChildren) {
    const childExpanded = state.expansions.has(item.childHandle);
    const twisty = el('button', 'twisty', childExpanded ? '▾' : '▸');
    twisty.type = 'button';
    twisty.setAttribute('aria-label', `展开 ${item.key}`);
    twisty.addEventListener('click', () => toggle(item.childHandle));
    row.appendChild(twisty);
  } else {
    const dot = el('button', 'twisty', '·');
    dot.type = 'button';
    dot.disabled = true;
    row.appendChild(dot);
  }

  row.appendChild(el('span', item.symbol ? 'key symbol' : 'key', item.key));
  const kindClass = item.kind === 'inherited'
    ? `kind inherited${item.shadowedByOwn ? ' shadowed' : ''}`
    : `kind ${isAccessor ? 'accessor' : ''}`;
  row.appendChild(el('span', kindClass,
    item.kind === 'inherited'
      ? (item.shadowedByOwn ? '继承·被遮蔽' : '继承')
      : isAccessor ? '访问器' : '数据'));

  if (isAccessor) {
    if (laterApplied && laterApplied.state === 'value') {
      const v = laterApplied.value || {};
      row.appendChild(el('span', `value ${v.type === 'string' ? 'string' : v.object ? 'object' : ''}`, v.summary ?? ''));
      row.appendChild(el('span', 'flag reused', `本次结果 · 回复 #${laterApplied.replyId}`));
    } else if (laterApplied && laterApplied.state === 'error') {
      row.appendChild(el('span', 'flag error', `错误 ${laterApplied.error.name}：${laterApplied.error.message}`));
    } else {
      row.appendChild(el('span', 'value unevaluated', '尚未求值'));
    }
    const evalBtn = el('button', 'action eval', '求值');
    evalBtn.type = 'button';
    evalBtn.dataset.evalKey = item.key;
    evalBtn.dataset.evalHandle = String(ownerHandle);
    if (desc.getter) {
      if (state.pendingEval.has(`${ownerHandle}\u0000${item.key}`)) evalBtn.disabled = true;
      evalBtn.addEventListener('click', () => requestEvaluation(item, ownerHandle));
    } else {
      evalBtn.disabled = true;
      evalBtn.textContent = '无 getter';
    }
    row.appendChild(evalBtn);
    if (desc.getterName) row.appendChild(el('span', 'desc', `getter: ${desc.getterName}`));
    if (typeof desc.getterCalls === 'number') row.appendChild(el('span', 'desc', `累计调用 ${desc.getterCalls}`));
  } else if (desc.kind === 'data') {
    const value = desc.value || {};
    row.appendChild(el('span', `value ${value.type === 'string' ? 'string' : value.object ? 'object' : ''}`, value.summary ?? ''));
  } else {
    row.appendChild(el('span', 'value', '（描述符缺失）'));
  }

  const flags = el('span', 'flags');
  if (desc.enumerable === false) flags.appendChild(el('span', 'flag', '不可枚举'));
  if (isAccessor && desc.setter) flags.appendChild(el('span', 'flag', '有 setter'));
  if (item.circular) {
    const back = el('button', 'flag backref', `↩ 回链 #${item.backRef.handle} · ${item.backRef.path}`);
    back.type = 'button';
    back.addEventListener('click', () => toast(`回链指向同一暂停 ${item.backRef.pauseId} 的句柄 #${item.backRef.handle}（${item.backRef.path}），不再继续展开。`));
    flags.appendChild(back);
  } else if (item.reused) {
    const reuse = el('button', 'flag reused', `复用句柄 #${item.childHandle} · ${item.backRef?.path ?? ''}`);
    reuse.type = 'button';
    reuse.addEventListener('click', () => toast(`同一暂停内按身份复用：该对象已登记为句柄 #${item.childHandle}。`));
    flags.appendChild(reuse);
  }
  if (item.truncated) flags.appendChild(el('span', 'flag truncated', '已达深度上限'));
  if (flags.childElementCount) row.appendChild(flags);

  const box = el('div', 'node');
  box.appendChild(row);
  if (hasChildren && state.expansions.has(item.childHandle)) {
    box.appendChild(renderExpansion(state.expansions.get(item.childHandle), item.childHandle, depth + 1));
  }
  return box;
}

/* ────────────────────────── 求值 ────────────────────────── */

async function requestEvaluation(item, ownerHandle) {
  const evalKey = `${ownerHandle}\u0000${item.key}`;
  if (state.pendingEval.has(evalKey)) return;
  state.pendingEval.add(evalKey);
  try {
    const response = await api('evaluate', {
      handle: ownerHandle,
      key: item.key,
      scope: item.kind === 'inherited' ? 'inherited' : 'auto',
      fromHandle: item.kind === 'inherited' ? item.fromHandle : undefined,
      pauseId: state.pauseId,
      requestId: `${state.pauseId}:${ownerHandle}:${item.key}:${Date.now()}`,
    });
    if (!response.ok) {
      if (response.stale) staleResponse(response, ownerHandle);
      else toast(`求值失败：${response.error}`, true);
      return;
    }
    if (response.pauseId !== state.pauseId) {
      log(`丢弃求值回复：属于 ${response.pauseId}，当前是 ${state.pauseId}。`, true);
      toast('树已换代次，旧求值回复被丢弃。', true);
      return;
    }
    state.queued.set(response.replyId, response);
    renderReplies();
    log(`求值 #${response.replyId}：${item.key} → ${response.state === 'error' ? `抛错 ${response.error.name}` : response.value?.summary}（getter +${response.getterCallsDelta}）。`, response.state === 'error');
    await refreshMetrics();
    toast(`回复 #${response.replyId} 已进入“求值回复”面板；应用前不会改动树。`);
  } finally {
    state.pendingEval.delete(evalKey);
    renderTree();
  }
}

/* ────────────────────────── 回复面板 ────────────────────────── */

function renderReplies() {
  const list = $('replies');
  list.textContent = '';
  if (!state.queued.size) {
    list.appendChild(el('li', 'reply-empty', '没有待处理的求值回复。求值结果先进入这里，可以应用或手动释放。'));
    return;
  }
  for (const reply of state.queued.values()) {
    const li = el('li', 'reply');
    const head = el('div', 'reply-head');
    head.appendChild(el('span', 'reply-key', `#${reply.replyId} · ${reply.key}`));
    head.appendChild(el('span', '', `句柄 #${reply.handle} · ${reply.pauseId}`));
    li.appendChild(head);

    if (reply.state === 'error') {
      li.appendChild(el('div', 'reply-result error', `错误 ${reply.error.name}：${reply.error.message}`));
    } else {
      li.appendChild(el('div', 'reply-result', `本次结果：${reply.value?.summary ?? '（无值）'}`));
    }
    li.appendChild(el('div', 'reply-meta', `getter 本次调用 +${reply.getterCallsDelta}；累计 ${reply.totalGetterCallsAfter} 次`));
    if (reply.refresh && reply.refresh.length) {
      li.appendChild(el('div', 'reply-meta', '需要刷新：'));
      const listEl = el('ul', 'reply-refresh');
      for (const r of reply.refresh) {
        const changed = r.changes.map((c) => `${c.key}${c.change === 'added' ? '（新增）' : c.change === 'removed' ? '（删除）' : ` ${c.before ?? '∅'} → ${c.after ?? '∅'}`}`).join('、');
        listEl.appendChild(el('li', '', `#${r.handle} ${r.path}：${changed}`));
      }
      li.appendChild(listEl);
    } else {
      li.appendChild(el('div', 'reply-meta', '没有发现被改动的节点。'));
    }

    const actions = el('div', 'reply-actions');
    const applyBtn = el('button', 'primary', '应用并标记刷新');
    applyBtn.type = 'button';
    applyBtn.addEventListener('click', () => applyReply(reply.replyId));
    const releaseBtn = el('button', '', '手动释放（丢弃）');
    releaseBtn.type = 'button';
    releaseBtn.addEventListener('click', () => releaseReply(reply.replyId));
    actions.appendChild(applyBtn);
    actions.appendChild(releaseBtn);
    li.appendChild(actions);
    list.appendChild(li);
  }
}

async function applyReply(replyId) {
  const reply = state.queued.get(replyId);
  if (!reply) return;
  const response = await api('apply', {replyId, pauseId: reply.pauseId});
  if (!response.ok) {
    state.queued.delete(replyId);
    renderReplies();
    log(`回复 #${replyId} 被拒绝：${response.reason}${response.note ? ' — ' + response.note : ''}`, true);
    toast(response.note || `回复 #${replyId} 无法应用（${response.reason}）。`, true);
    return;
  }
  state.queued.delete(replyId);
  renderReplies();
  if (!state.pauseId || reply.pauseId !== state.pauseId) {
    toast('回复属于旧代次，已丢弃。', true);
    return;
  }
  state.applied.set(`${response.handle}\u0000${response.key}`, {...response, replyId});
  for (const r of response.refresh || []) {
    const expansion = state.expansions.get(r.handle);
    if (expansion) expansion.needsRefresh = true;
    for (const change of r.changes) {
      log(`  待刷新 #${r.handle} ${r.path} · ${change.key}: ${change.before ?? '∅'} → ${change.after ?? '∅'}`);
    }
  }
  renderTree();
  log(`应用回复 #${replyId}：${response.key} → ${response.state === 'error' ? `错误 ${response.error.name}` : response.value?.summary}；标记 ${response.refresh.length} 个节点需要刷新。`, response.state === 'error');
  toast(`已应用回复 #${replyId}；${response.refresh.length} 个节点标记为“需要刷新”。`);
}

async function releaseReply(replyId) {
  const reply = state.queued.get(replyId);
  if (!reply) return;
  const response = await api('release', {replyId, pauseId: reply.pauseId});
  state.queued.delete(replyId);
  renderReplies();
  if (response.ok) {
    log(`手动释放回复 #${replyId}（${reply.key}）：已丢弃，树未改变。`);
    toast(`已释放回复 #${replyId}，对象树未改动。`);
  } else {
    log(`释放回复 #${replyId} 失败：${response.reason}`, true);
    toast(`释放失败：${response.reason}`, true);
  }
}

/* ────────────────────────── 计数面板 ────────────────────────── */

async function refreshMetrics() {
  const data = await api('metrics');
  if (!data.ok) return;
  state.metrics = {total: data.total, getters: data.getters};
  renderMetrics();
}

function renderMetricsSample(sample) {
  if (!sample) return;
  state.metrics = {total: sample.total, getters: sample.getters};
  renderMetrics();
}

function renderMetrics() {
  $('metric-total').textContent = String(state.metrics.total ?? 0);
  const list = $('metrics');
  list.textContent = '';
  if (!state.metrics.getters || !state.metrics.getters.length) {
    list.appendChild(el('li', '', '还没有 getter 被调用。'));
  } else {
    for (const getter of state.metrics.getters) {
      const li = el('li');
      li.appendChild(el('span', '', getter.name));
      li.appendChild(el('span', '', `${getter.calls} 次`));
      list.appendChild(li);
    }
  }
  renderBaseline();
}

function renderBaseline() {
  const box = $('metric-baseline');
  box.textContent = '';
  if (!state.baseline) {
    box.appendChild(el('span', '', '点“记录基线”后，展开操作应保持新增调用为 0。'));
    return;
  }
  const getters = [];
  for (const item of state.metrics.getters || []) {
    const before = state.baseline.byName[item.name] || 0;
    if (item.calls !== before) getters.push({name: item.name, delta: item.calls - before});
  }
  const totalDelta = (state.metrics.total || 0) - state.baseline.total;
  box.appendChild(el('span', '', `基线 ${state.baseline.total} 次；之后新增 `));
  box.appendChild(el('span', totalDelta === 0 ? 'delta-ok' : 'delta-warn', `${totalDelta} 次`));
  for (const g of getters) box.appendChild(el('span', 'delta-warn', `（${g.name} +${g.delta}）`));
}

/* ────────────────────────── 界面状态 ────────────────────────── */

function applyChrome() {
  const badge = $('pause-badge');
  $('btn-pause').disabled = Boolean(state.pauseId);
  $('btn-resume').disabled = !state.pauseId;
  $('btn-new-generation').disabled = !state.pauseId;
  badge.className = 'badge';
  if (state.pauseId) {
    badge.classList.add('live');
    badge.textContent = `暂停中 · ${state.pauseId}`;
    $('generation').textContent = `代次 ${state.generation} · ${state.pauseId}`;
  } else {
    badge.textContent = '未暂停';
    $('generation').textContent = '代次 —';
  }
}

/* ────────────────────────── 绑定 ────────────────────────── */

$('btn-pause').addEventListener('click', () => startPause().catch((err) => toast(String(err?.message || err), true)));
$('btn-resume').addEventListener('click', () => resume().catch((err) => toast(String(err?.message || err), true)));
$('btn-new-generation').addEventListener('click', async () => {
  await resume('为建立新代次而恢复');
  await startPause();
});
$('btn-refresh-replies').addEventListener('click', async () => {
  const data = await api('pending', {pauseId: state.pauseId});
  if (!data.ok) return;
  state.queued.clear();
  for (const reply of data.replies) state.queued.set(reply.replyId, reply);
  renderReplies();
});
$('btn-baseline').addEventListener('click', async () => {
  await refreshMetrics();
  state.baseline = {
    total: state.metrics.total || 0,
    byName: Object.fromEntries((state.metrics.getters || []).map((x) => [x.name, x.calls])),
  };
  renderMetrics();
  toast('已记录基线；接下来展开节点应保持新增调用为 0。');
});
$('btn-clear-log').addEventListener('click', () => { state.logLines = []; renderLog(); });
$('opt-inherited').addEventListener('change', () => {
  state.expansions.clear();
  renderTree();
  if (state.pauseId) toast('继承显示开关已改变；已清空展开结果，重新展开时生效。');
});

applyChrome();
renderTree();
renderMetrics();
renderReplies();
renderLog();
