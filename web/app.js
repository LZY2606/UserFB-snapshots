'use strict';

/* 组件树编辑器前端：原生 JS，无框架、无绘图库，预览只使用普通 HTML 控件。 */

const $ = (sel) => document.querySelector(sel);

let view = null;
let selectedComponentId = null;   // 左树当前组件（master 或 detached）
let selectedNodeId = null;        // 左树当前节点 id（身份，不变）
let selectedInstanceId = null;    // 当前实例
let selectedPreviewNodeId = null; // 预览里选中的节点 id

// ------------------------------------------------------------ API 调用

async function api(action, body = {}) {
  const res = await fetch('/api/' + action, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const data = await res.json();
  if (!res.ok) throw new Error(data.error || ('HTTP ' + res.status));
  if (data && Array.isArray(data.components)) view = data; // 多数操作直接返回最新视图
  else if (data && data.view) view = data.view;           // 创建类操作把视图嵌在 view 字段
  return data;
}

function toast(msg, isError = false) {
  const el = $('#toast');
  el.textContent = msg;
  el.style.background = isError ? '#991b1b' : '#111827';
  el.hidden = false;
  clearTimeout(toast._t);
  toast._t = setTimeout(() => { el.hidden = true; }, 2200);
}

// ------------------------------------------------------------ 树查询

function component(id) {
  return view.components.find((c) => c.id === id) || null;
}
function instance(id) {
  return view.instances.find((i) => i.id === id) || null;
}
function findNode(node, id) {
  if (!node) return null;
  if (node.id === id) return node;
  for (const kid of node.children || []) {
    const hit = findNode(kid, id);
    if (hit) return hit;
  }
  return null;
}
function findParent(node, id) {
  for (const kid of node.children || []) {
    if (kid.id === id) return node;
    const hit = findParent(kid, id);
    if (hit) return hit;
  }
  return null;
}
const displayName = (node) => (node.props && node.props.name) || node.id;
const isDetached = (comp) => comp && comp.kind === 'detached';

// ------------------------------------------------------------ 主渲染

async function refresh() {
  view = await api('view');
  render();
}

function render() {
  normalizeSelection();
  renderSelectors();
  renderMasterTree();
  renderTrash();
  renderEditor();
  renderPreview();
  renderOrphans();
}

function normalizeSelection() {
  if (!component(selectedComponentId) && view.components.length) {
    selectedComponentId = view.components[0].id;
  }
  const comp = component(selectedComponentId);
  if (comp && !findNode(comp.tree, selectedNodeId)) {
    selectedNodeId = comp.tree.id;
  }
  if (selectedInstanceId && !instance(selectedInstanceId)) {
    selectedInstanceId = null;
    selectedPreviewNodeId = null;
  }
  // 选中实例时，左树自动切到它的主版
  const inst = instance(selectedInstanceId);
  if (inst && component(inst.masterId)) {
    selectedComponentId = inst.masterId;
  }
}

function renderSelectors() {
  const compSel = $('#componentSelect');
  compSel.innerHTML = '';
  for (const c of view.components) {
    const opt = document.createElement('option');
    opt.value = c.id;
    opt.textContent = (isDetached(c) ? '普通组件·' : '主组件·') + displayName(c.tree) + ' (' + c.id + ')';
    compSel.appendChild(opt);
  }
  compSel.value = selectedComponentId || '';

  const instSel = $('#instanceSelect');
  instSel.innerHTML = '';
  const none = document.createElement('option');
  none.value = '';
  none.textContent = '（不选实例）';
  instSel.appendChild(none);
  for (const i of view.instances) {
    const opt = document.createElement('option');
    opt.value = i.id;
    opt.textContent = i.name + ' (' + i.id + ')' + (i.orphanCount ? ` · 孤立覆写×${i.orphanCount}` : '');
    instSel.appendChild(opt);
  }
  instSel.value = selectedInstanceId || '';
}

// ------------------------------------------------------------ 左：主版树

function renderMasterTree() {
  const comp = component(selectedComponentId);
  const root = $('#masterTree');
  root.innerHTML = '';
  if (!comp) {
    root.innerHTML = '<p class="empty">暂无组件</p>';
    return;
  }
  const ul = document.createElement('ul');
  ul.appendChild(treeNode(comp.tree, comp));
  root.appendChild(ul);
}

function treeNode(node, comp) {
  const li = document.createElement('li');
  const row = document.createElement('div');
  row.className = 'node-row' + (node.id === selectedNodeId ? ' selected' : '');

  const name = document.createElement('span');
  name.className = 'node-name';
  name.textContent = displayName(node);
  row.appendChild(name);

  const type = document.createElement('span');
  type.className = 'node-type';
  type.textContent = node.type;
  row.appendChild(type);

  const id = document.createElement('span');
  id.className = 'node-id';
  id.textContent = '#' + node.id;
  row.appendChild(id);

  const actions = document.createElement('span');
  actions.className = 'node-actions';
  actions.appendChild(miniBtn('改名', () => renameNode(comp, node)));
  actions.appendChild(miniBtn('+子节点', () => addChild(comp, node)));
  const parent = findParent(comp.tree, node.id);
  if (parent) {
    const idx = parent.children.findIndex((c) => c.id === node.id);
    const up = miniBtn('↑', () => moveSibling(comp, parent, idx, idx - 1));
    const down = miniBtn('↓', () => moveSibling(comp, parent, idx, idx + 1));
    up.disabled = idx === 0;
    down.disabled = idx === parent.children.length - 1;
    actions.appendChild(up);
    actions.appendChild(down);
    actions.appendChild(miniBtn('删除', () => deleteNode(comp, node), 'danger'));
  }
  row.appendChild(actions);

  row.addEventListener('click', (e) => {
    if (e.target.tagName === 'BUTTON') return;
    selectedNodeId = node.id;
    selectedPreviewNodeId = node.id;
    render();
  });
  li.appendChild(row);

  if (node.children.length) {
    const ul = document.createElement('ul');
    for (const kid of node.children) ul.appendChild(treeNode(kid, comp));
    li.appendChild(ul);
  }
  return li;
}

function miniBtn(text, onClick, extraClass = '') {
  const b = document.createElement('button');
  b.type = 'button';
  b.textContent = text;
  if (extraClass) b.classList.add(extraClass);
  b.addEventListener('click', (e) => { e.stopPropagation(); onClick(); });
  return b;
}

async function renameNode(comp, node) {
  const name = window.prompt('修改显示名称（节点 id #' + node.id + ' 保持不变）', displayName(node));
  if (name === null) return;
  await guard(() => api('node/rename', { componentId: comp.id, nodeId: node.id, name }));
}

async function addChild(comp, parent) {
  const type = window.prompt('新子节点类型（如 button / label / frame）', 'button');
  if (!type) return;
  await guard(() => api('node/create', { componentId: comp.id, parentId: parent.id, type }));
}

async function deleteNode(comp, node) {
  if (!window.confirm('删除主节点 #' + node.id + '？实例上的覆写会保留为孤立覆写，可在回收站撤销。')) return;
  await guard(() => api('node/delete', { componentId: comp.id, nodeId: node.id }));
}

async function moveSibling(comp, parent, from, to) {
  if (to < 0 || to >= parent.children.length) return;
  const ids = parent.children.map((c) => c.id);
  const [moved] = ids.splice(from, 1);
  ids.splice(to, 0, moved);
  await guard(() => api('node/reorder', { componentId: comp.id, parentId: parent.id, orderedIds: ids }));
}

// ------------------------------------------------------------ 回收站

function renderTrash() {
  const box = $('#trashList');
  box.innerHTML = '';
  const entries = view.trash.filter((t) => t.masterId === selectedComponentId);
  if (!entries.length) {
    box.innerHTML = '<p class="empty">空</p>';
    return;
  }
  for (const t of entries) {
    const row = document.createElement('div');
    row.className = 'trash-row';
    row.innerHTML = `<span class="node-id">#${escapeHtml(t.nodeId)}</span> 子树已移走，覆写保留中 `;
    const btn = document.createElement('button');
    btn.textContent = '撤销删除';
    btn.addEventListener('click', () =>
      guard(() => api('node/undo-delete', { componentId: t.masterId, nodeId: t.nodeId })));
    row.appendChild(btn);
    box.appendChild(row);
  }
}

// ------------------------------------------------------------ 中：属性编辑

function renderEditor() {
  const box = $('#editor');
  box.innerHTML = '';
  const comp = component(selectedComponentId);
  if (!comp) return;
  const node = findNode(comp.tree, selectedNodeId);
  if (!node) return;

  const note = document.createElement('div');
  note.className = 'id-note';
  note.innerHTML = `节点身份 <b>#${escapeHtml(node.id)}</b> 永不改变；显示名称只是 name 属性。<br>` +
    `当前组件：${isDetached(comp) ? '普通组件（已脱离，主版更新不再影响它）' : '主组件'}`;
  box.appendChild(note);

  const inst = instance(selectedInstanceId);
  if (inst && !isDetached(comp)) {
    renderInstanceEditor(box, inst, node);
  } else {
    renderMasterEditor(box, comp, node);
  }
}

function renderMasterEditor(box, comp, node) {
  const table = propTable();
  for (const [key, value] of Object.entries(node.props)) {
    const tr = document.createElement('tr');
    tr.appendChild(td(key));
    const input = propInput(key, value);
    input.addEventListener('change', () =>
      guard(() => api('node/set-prop', {
        componentId: comp.id, nodeId: node.id, prop: key, value: input.value,
      })));
    const tdVal = document.createElement('td');
    tdVal.appendChild(input);
    tr.appendChild(tdVal);
    const tdOp = document.createElement('td');
    const del = document.createElement('button');
    del.textContent = '删属性';
    del.className = 'danger';
    del.addEventListener('click', () =>
      guard(() => api('node/remove-prop', {
        componentId: comp.id, nodeId: node.id, prop: key,
      })));
    tdOp.appendChild(del);
    tr.appendChild(tdOp);
    table.tBodies[0].appendChild(tr);
  }
  box.appendChild(table);

  const form = document.createElement('div');
  form.className = 'add-form';
  const keyInput = document.createElement('input');
  keyInput.placeholder = '新属性名';
  const valInput = document.createElement('input');
  valInput.placeholder = '初始值';
  const add = document.createElement('button');
  add.textContent = '增加属性';
  add.addEventListener('click', () => {
    if (!keyInput.value) return;
    guard(() => api('node/set-prop', {
      componentId: comp.id, nodeId: node.id, prop: keyInput.value, value: valInput.value,
    }));
  });
  form.append(keyInput, valInput, add);
  box.appendChild(form);
}

function renderInstanceEditor(box, inst, masterNode) {
  const resolution = inst.resolution;
  const rendered = findNode(resolution.tree, masterNode.id);
  const overridePrefix = masterNode.id + '.';
  const overrideKeys = new Set(
    Object.keys(inst.overrides).filter((k) => k.startsWith(overridePrefix)));

  const hint = document.createElement('p');
  hint.className = 'empty';
  hint.textContent = '只保存被覆写的属性；其余值继承自主组件。覆写按节点 id 绑定。';
  box.appendChild(hint);

  const table = propTable('来源');
  const rows = rendered ? rendered.props : [];
  for (const p of rows) {
    const tr = document.createElement('tr');
    tr.appendChild(td(p.key));
    const input = propInput(p.key, p.value);
    const tdVal = document.createElement('td');
    tdVal.appendChild(input);
    tr.appendChild(tdVal);

    const tdSrc = document.createElement('td');
    tdSrc.appendChild(badge(p.source));
    tr.appendChild(tdSrc);

    const tdOp = document.createElement('td');
    const write = document.createElement('button');
    write.textContent = '覆写';
    write.addEventListener('click', () =>
      guard(() => api('instance/set-override', {
        instanceId: inst.id, nodeId: masterNode.id, prop: p.key, value: input.value,
      })));
    tdOp.appendChild(write);
    if (p.source === 'override') {
      const reset = document.createElement('button');
      reset.textContent = '重置为继承';
      reset.addEventListener('click', () =>
        guard(() => api('instance/reset-override', {
          instanceId: inst.id, nodeId: masterNode.id, prop: p.key,
        })));
      tdOp.appendChild(reset);
    }
    tr.appendChild(tdOp);
    table.tBodies[0].appendChild(tr);
  }

  // 节点在回收站时，渲染树里没有它：直接展示孤立覆写
  for (const key of overrideKeys) {
    const prop = key.slice(overridePrefix.length);
    if (rows.some((p) => p.key === prop)) continue;
    const tr = document.createElement('tr');
    tr.appendChild(td(prop));
    tr.appendChild(td(String(inst.overrides[key])));
    const tdSrc = document.createElement('td');
    tdSrc.appendChild(badge('orphan'));
    tr.appendChild(tdSrc);
    const tdOp = document.createElement('td');
    const reset = document.createElement('button');
    reset.textContent = '丢弃该孤立覆写';
    reset.addEventListener('click', () =>
      guard(() => api('instance/reset-override', { instanceId: inst.id, nodeId: masterNode.id, prop })));
    tdOp.appendChild(reset);
    tr.appendChild(tdOp);
    table.tBodies[0].appendChild(tr);
  }
  box.appendChild(table);

  const form = document.createElement('div');
  form.className = 'add-form';
  const keyInput = document.createElement('input');
  keyInput.placeholder = '覆写属性名（可为主版尚没有的属性）';
  const valInput = document.createElement('input');
  valInput.placeholder = '覆写值';
  const add = document.createElement('button');
  add.textContent = '新增覆写';
  add.addEventListener('click', () => {
    if (!keyInput.value) return;
    guard(() => api('instance/set-override', {
      instanceId: inst.id, nodeId: masterNode.id, prop: keyInput.value, value: valInput.value,
    }));
  });
  form.append(keyInput, valInput, add);
  box.appendChild(form);
}

// ------------------------------------------------------------ 右：实例预览

function renderPreview() {
  const box = $('#preview');
  box.innerHTML = '';
  const inst = instance(selectedInstanceId);
  const comp = component(selectedComponentId);

  if (isDetached(comp)) {
    const note = document.createElement('div');
    note.className = 'detached-note';
    note.textContent = '这是脱离后的普通组件：内容已物化，主组件之后的任何修改都不会再影响它。';
    box.appendChild(note);
    box.appendChild(renderPlainTree(comp.tree));
    return;
  }
  if (!inst) {
    box.innerHTML = '<p class="empty">选择一个实例查看解析结果；未选择实例时可在中间直接编辑主组件。</p>';
    return;
  }
  box.appendChild(renderResolvedTree(inst, inst.resolution.tree));
}

function renderResolvedTree(inst, node) {
  const wrap = document.createElement('div');
  wrap.className = 'preview-node' + (node.id === selectedPreviewNodeId ? ' selected' : '');
  const hasOverride = node.props.some((p) => p.source === 'override');
  if (hasOverride) wrap.classList.add('has-override');

  const head = document.createElement('div');
  head.className = 'node-head';
  head.innerHTML = `<span class="node-id">#${escapeHtml(node.id)}</span> · ${escapeHtml(node.type)}`;
  wrap.appendChild(head);

  wrap.appendChild(renderControl(node));

  const chips = document.createElement('div');
  chips.className = 'chips';
  for (const p of node.props) {
    const chip = document.createElement('span');
    chip.className = 'chip ' + p.source;
    chip.textContent = `${p.key}=${displayValue(p.value)} [${p.source === 'override' ? '覆写' : '继承'}]`;
    chips.appendChild(chip);
  }
  wrap.appendChild(chips);

  wrap.addEventListener('click', (e) => {
    e.stopPropagation();
    selectedPreviewNodeId = node.id;
    selectedNodeId = node.id;
    render();
  });

  for (const kid of node.children) {
    wrap.appendChild(renderResolvedTree(inst, kid));
  }
  return wrap;
}

function renderPlainTree(node) {
  const wrap = document.createElement('div');
  wrap.className = 'preview-node';
  const head = document.createElement('div');
  head.className = 'node-head';
  head.innerHTML = `<span class="node-id">#${escapeHtml(node.id)}</span> · ${escapeHtml(node.type)}（物化值）`;
  wrap.appendChild(head);
  wrap.appendChild(renderControl({ id: node.id, type: node.type, props: Object.entries(node.props).map(([key, value]) => ({ key, value })) }));
  for (const kid of node.children) wrap.appendChild(renderPlainTree(kid));
  return wrap;
}

/** 用普通 HTML 控件呈现节点：button→按钮，input→输入框，其余→带颜色的容器。 */
function renderControl(node) {
  const props = {};
  for (const p of node.props || []) props[p.key] = p.value;
  const text = displayValue(props.text);
  const color = displayValue(props.color);
  let el;
  if (node.type === 'button') {
    el = document.createElement('button');
    el.type = 'button';
    el.className = 'rendered';
    el.textContent = text || 'button';
    if (color) { el.style.background = color; el.style.color = '#ffffff'; el.style.borderColor = color; }
  } else if (node.type === 'input') {
    el = document.createElement('input');
    el.className = 'rendered';
    el.value = text;
  } else {
    el = document.createElement('span');
    el.className = 'rendered';
    el.textContent = text;
    if (color) el.style.color = color;
  }
  el.addEventListener('click', (e) => e.stopPropagation());
  return el;
}

function renderOrphans() {
  const box = $('#orphanList');
  box.innerHTML = '';
  const inst = instance(selectedInstanceId);
  if (!inst) {
    box.innerHTML = '<p class="empty">无实例</p>';
    return;
  }
  const orphans = inst.resolution.orphans || [];
  if (!orphans.length) {
    box.innerHTML = '<p class="empty">没有孤立覆写</p>';
    return;
  }
  for (const o of orphans) {
    const row = document.createElement('div');
    row.className = 'orphan-row';
    const title = document.createElement('div');
    title.innerHTML = `<span class="node-id">#${escapeHtml(o.nodeId)}</span> 的主节点在回收站，覆写暂时挂空：`;
    row.appendChild(title);
    for (const [k, v] of Object.entries(o.props)) {
      const chip = document.createElement('span');
      chip.className = 'badge orphan';
      chip.style.marginRight = '6px';
      chip.textContent = `${k}=${displayValue(v)}`;
      row.appendChild(chip);
      const drop = document.createElement('button');
      drop.textContent = '丢弃该孤立覆写';
      drop.className = 'danger';
      drop.addEventListener('click', () =>
        guard(() => api('instance/reset-override', {
          instanceId: inst.id, nodeId: o.nodeId, prop: k,
        })));
      row.appendChild(drop);
    }
    box.appendChild(row);
  }
}

// ------------------------------------------------------------ 小工具

function propTable(...extraHead) {
  const table = document.createElement('table');
  table.className = 'props';
  const thead = document.createElement('thead');
  const trh = document.createElement('tr');
  for (const h of ['属性', '值', ...extraHead, '操作']) {
    const th = document.createElement('th');
    th.textContent = h;
    trh.appendChild(th);
  }
  thead.appendChild(trh);
  table.appendChild(thead);
  table.appendChild(document.createElement('tbody'));
  return table;
}

function td(text) {
  const td = document.createElement('td');
  td.textContent = text;
  return td;
}

function badge(source) {
  const span = document.createElement('span');
  const label = { inherited: '继承值', override: '覆写值', orphan: '孤立覆写' }[source] || source;
  span.className = 'badge ' + source;
  span.textContent = label;
  return span;
}

function propInput(key, value) {
  const input = document.createElement('input');
  if (key === 'color' && /^#[0-9a-fA-F]{6}$/.test(String(value))) {
    input.type = 'color';
  }
  input.value = displayValue(value);
  return input;
}

function displayValue(v) {
  return v === null || v === undefined ? '' : String(v);
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, (c) =>
    ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

async function guard(promiseFactory) {
  try {
    const result = await promiseFactory();
    render();
    return result;
  } catch (err) {
    toast(err.message, true);
    return null;
  }
}

// ------------------------------------------------------------ 顶部控件

$('#componentSelect').addEventListener('change', (e) => {
  selectedComponentId = e.target.value || null;
  selectedInstanceId = null;
  selectedPreviewNodeId = null;
  render();
});
$('#instanceSelect').addEventListener('change', (e) => {
  selectedInstanceId = e.target.value || null;
  selectedPreviewNodeId = null;
  render();
});
$('#btnNewMaster').addEventListener('click', async () => {
  const name = window.prompt('新主组件名称', 'NewComponent');
  if (!name) return;
  const created = await guard(() => api('master/create', { name }));
  if (created && created.id) {
    selectedComponentId = created.id;
    selectedNodeId = created.rootId;
    render();
  }
});
$('#btnNewInstance').addEventListener('click', async () => {
  const comp = component(selectedComponentId);
  if (!comp || isDetached(comp)) {
    toast('请先在左侧选择一个主组件', true);
    return;
  }
  const name = window.prompt('新实例名称', '实例-' + (view.instances.length + 1));
  if (!name) return;
  const created = await guard(() => api('instance/create', { masterId: comp.id, name }));
  if (created && created.id) {
    selectedInstanceId = created.id;
    render();
  }
});
$('#btnDetach').addEventListener('click', async () => {
  const inst = instance(selectedInstanceId);
  if (!inst) {
    toast('请先选择要脱离的实例', true);
    return;
  }
  if (!window.confirm('脱离会把当前完整结果物化为普通组件，且删除该实例。继续？')) return;
  const created = await guard(() =>
    api('instance/detach', { instanceId: inst.id, name: inst.name + '-脱离' }));
  if (created && created.id) {
    selectedInstanceId = null;
    selectedComponentId = created.id;
    selectedNodeId = null;
    toast('已物化并脱离，主版更新不再影响它');
    render();
  }
});
$('#btnDeleteInstance').addEventListener('click', async () => {
  const inst = instance(selectedInstanceId);
  if (!inst) return;
  if (!window.confirm('删除实例 ' + inst.name + '？')) return;
  selectedInstanceId = null;
  await guard(() => api('instance/delete', { instanceId: inst.id }));
});
$('#btnSave').addEventListener('click', async () => {
  await guard(() => api('state/save'));
  toast('已保存到服务端数据文件，重开可恢复');
});
$('#btnReload').addEventListener('click', () => guard(refresh));

refresh().catch((err) => toast(err.message, true));
