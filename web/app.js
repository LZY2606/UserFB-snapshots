'use strict';
/*
 * 组件树编辑台前端（原生 JS，无构建、无第三方库）。
 *
 * 关键语义与 Java 端 App.resolveInstance 保持一致：
 *  - 节点身份 id 稳定，显示名称 name 可改；
 *  - 实例 overrides 以 nodeId -> {propKey: value} 存储，只含改过的属性；
 *  - 渲染时按 id 合并主组件当前树，移动 / 改名 / 新增属性都跟随身份；
 *  - 主组件中消失的 nodeId 的覆写进入 orphans，保留并单独展示；
 *  - 脱离 = 把合并结果物化为普通组件。
 */

// ---------------------------------------------------------------------------
// 基础工具
// ---------------------------------------------------------------------------

function h(tag, props, ...kids) {
  const el = document.createElement(tag);
  if (props) {
    for (const [key, value] of Object.entries(props)) {
      if (value === null || value === undefined || value === false) {
        // false 多用于 hidden/disabled 之外的属性；布尔属性单独处理
        if (key === 'hidden' || key === 'disabled' || key === 'checked' || key === 'readonly') {
          el[key] = !!value;
        }
        continue;
      }
      if (key === 'class' || key === 'className') {
        el.className = value;
      } else if (key === 'style' && typeof value === 'object') {
        Object.assign(el.style, value);
      } else if (key === 'dataset' && typeof value === 'object') {
        Object.assign(el.dataset, value);
      } else if (key === 'on' && typeof value === 'object') {
        for (const [type, fn] of Object.entries(value)) {
          el.addEventListener(type, fn);
        }
      } else if (key === 'text') {
        el.textContent = String(value);
      } else if (key === 'html') {
        el.innerHTML = String(value);
      } else if (key === 'role' || key.startsWith('aria-') || key.startsWith('data-')) {
        el.setAttribute(key, value === true ? '' : String(value));
      } else if (key in el && key !== 'list') {
        try {
          el[key] = value;
        } catch (_) {
          el.setAttribute(key, value);
        }
      } else {
        el.setAttribute(key, value === true ? '' : String(value));
      }
    }
  }
  appendKids(el, kids);
  return el;
}

function appendKids(el, kids) {
  for (const kid of kids.flat(Infinity)) {
    if (kid === null || kid === undefined || kid === false) continue;
    el.appendChild(kid instanceof Node ? kid : document.createTextNode(String(kid)));
  }
}

const $ = (sel) => document.querySelector(sel);

async function api(method, path, body) {
  const opts = { method, headers: {} };
  if (body !== undefined) {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body);
  }
  const res = await fetch(path, opts);
  let data = null;
  try {
    data = await res.json();
  } catch (_) {
    /* 非 JSON 响应 */
  }
  if (!res.ok) {
    throw new Error((data && data.error) || `请求失败（HTTP ${res.status}）`);
  }
  return data;
}

let toastTimer = null;
function toast(message, kind = 'info') {
  const t = $('#toast');
  t.textContent = message;
  t.className = 'toast' + (kind === 'error' ? ' toast-error' : kind === 'ok' ? ' toast-ok' : '');
  t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { t.hidden = true; }, 2800);
}

function formatValue(v) {
  if (v === undefined) return '—';
  if (v === null) return 'null';
  if (typeof v === 'object') return JSON.stringify(v);
  return String(v);
}

function parseScalar(raw) {
  const t = String(raw).trim();
  if (t === 'true') return true;
  if (t === 'false') return false;
  if (t !== '' && !Number.isNaN(Number(t))) return Number(t);
  return raw;
}

function isColorKey(key) {
  return /color|background|bg|fill|stroke|borderColor/i.test(key);
}

const KIND_LABEL = { button: '钮', text: '文', box: '容器', input: '输入', icon: '图标' };
function kindLabel(kind) {
  return KIND_LABEL[kind] || '节';
}

function nowTime() {
  const d = new Date();
  const p = (n) => String(n).padStart(2, '0');
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

// 两步确认按钮：第一次点击进入“确认”态，第二次才执行；3 秒后自动复原。
function armButton(btn, onConfirm, armedText) {
  if (btn.dataset.armed === '1') {
    btn.dataset.armed = '0';
    clearTimeout(btn._armTimer);
    onConfirm();
    return;
  }
  btn.dataset.armed = '1';
  btn._originalText = btn.textContent;
  btn.textContent = armedText || '确认？';
  btn.classList.add('btn-armed');
  clearTimeout(btn._armTimer);
  btn._armTimer = setTimeout(() => {
    btn.dataset.armed = '0';
    btn.textContent = btn._originalText;
    btn.classList.remove('btn-armed');
  }, 3200);
}

async function copyText(text) {
  try {
    await navigator.clipboard.writeText(text);
    toast('节点身份 ID 已复制：' + text, 'ok');
  } catch (_) {
    toast('复制失败，请手动选择 ID 文本', 'error');
  }
}

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------

const state = {
  doc: null,                 // /api/state 返回的 {components, instances, undoDepth}
  current: null,             // {kind:'component'|'instance', id}
  selected: null,            // 当前选中的节点 id（稳定身份）
  collapsed: new Set(),
  createMode: null,          // null | 'component' | 'instance'
  showJson: false,
};

const components = () => (state.doc ? state.doc.components : []);
const instances = () => (state.doc ? state.doc.instances : []);
const getComponent = (id) => components().find((c) => c.id === id) || null;
const getInstance = (id) => instances().find((i) => i.id === id) || null;
const docExists = (kind, id) => (kind === 'component' ? !!getComponent(id) : !!getInstance(id));

// ---------------------------------------------------------------------------
// 实例解析（与 Java App.resolveInstance 同语义，按节点 id 合并）
// ---------------------------------------------------------------------------

function resolveInstance(inst) {
  const master = getComponent(inst.masterId);
  const overrides = inst.overrides || {};
  const nodes = {};

  if (master) {
    for (const [nid, node] of Object.entries(master.nodes || {})) {
      const props = { ...(node.props || {}) };
      const sources = {};
      for (const k of Object.keys(node.props || {})) sources[k] = 'inherited';
      const ovNode = overrides[nid] || {};
      for (const [k, v] of Object.entries(ovNode)) {
        props[k] = v;
        sources[k] = 'override';
      }
      nodes[nid] = { ...node, props, sources };
    }
  }

  const orphans = [];
  for (const [nid, ov] of Object.entries(overrides)) {
    if (!master || !master.nodes || !master.nodes[nid]) {
      orphans.push({ nodeId: nid, overrides: ov });
    }
  }
  return { master, rootId: master ? master.rootId : null, nodes, orphans };
}

function overrideKeySet(inst, nodeId) {
  const ov = (inst.overrides || {})[nodeId];
  return ov ? Object.keys(ov) : [];
}

/** 当前打开文档的统一上下文；instance 的 nodeMap 是合并后的有效树。 */
function currentContext() {
  const cur = state.current;
  if (!cur) return null;
  if (cur.kind === 'component') {
    const comp = getComponent(cur.id);
    if (!comp) return null;
    return { kind: 'component', doc: comp, nodeMap: comp.nodes || {}, rootId: comp.rootId, editable: true };
  }
  const inst = getInstance(cur.id);
  if (!inst) return null;
  const resolved = resolveInstance(inst);
  return { kind: 'instance', doc: inst, inst, resolved, nodeMap: resolved.nodes, rootId: resolved.rootId, editable: false };
}

function ensureSelection(ctx) {
  if (ctx && !ctx.nodeMap[state.selected]) {
    state.selected = ctx.rootId || Object.keys(ctx.nodeMap)[0] || null;
  }
}

// ---------------------------------------------------------------------------
// Hash 路由（方便保存链接 / 浏览器演示定位）
// ---------------------------------------------------------------------------

function docHash(kind, id, nodeId) {
  return `#/${kind}/${encodeURIComponent(id)}${nodeId ? '/' + encodeURIComponent(nodeId) : ''}`;
}

function applyHash() {
  const m = location.hash.match(/^#\/(component|instance)\/([^/]+)(?:\/([^/]+))?/);
  if (!m) return false;
  const kind = m[1];
  const id = decodeURIComponent(m[2]);
  const node = m[3] ? decodeURIComponent(m[3]) : null;
  if (!docExists(kind, id)) return false;
  state.current = { kind, id };
  if (node) state.selected = node;
  return true;
}

function openDoc(kind, id, nodeId) {
  state.selected = nodeId || null;
  const hash = docHash(kind, id, nodeId);
  if (location.hash === hash) {
    applyHash();
    render();
  } else {
    location.hash = hash; // hashchange 中统一 applyHash + render
  }
}

window.addEventListener('hashchange', () => {
  if (applyHash()) render();
});

// ---------------------------------------------------------------------------
// 数据变更辅助
// ---------------------------------------------------------------------------

async function reloadState() {
  const data = await api('GET', '/api/state');
  state.doc = data;
  $('#btn-undo').disabled = data.undoDepth === 0;
  return data;
}

function markSaved(initial) {
  const el = $('#save-status');
  el.classList.add('saved');
  el.textContent = initial ? '已连接本地服务 · 数据自动保存到 data/store.json' : `已保存到 data/store.json · ${nowTime()}`;
}

async function runMutation(action, { success } = {}) {
  try {
    const result = await action();
    await reloadState();
    markSaved();
    render();
    if (success) success(result);
    return result;
  } catch (e) {
    toast(e.message, 'error');
    return null;
  }
}

async function undo() {
  if ($('#btn-undo').disabled) return;
  const result = await runMutation(() => api('POST', '/api/undo'), {
    success: () => toast('已撤销上一步（节点身份与覆写一并恢复）', 'ok'),
  });
  if (result) {
    // /api/undo 直接返回 state
    state.doc = result;
    $('#btn-undo').disabled = result.undoDepth === 0;
    render();
  }
}

// ---------------------------------------------------------------------------
// 总渲染
// ---------------------------------------------------------------------------

function render() {
  if (!state.doc) return;
  const ctx = currentContext();
  ensureSelection(ctx);
  renderSidebar();
  renderTreePanel(ctx);
  renderPreview(ctx);
  renderInspector(ctx);
}

// ---------------------------------------------------------------------------
// 左侧栏：组件 / 实例列表 + 新建表单
// ---------------------------------------------------------------------------

function renderSidebar() {
  const sb = $('#sidebar');
  sb.replaceChildren();

  // 主组件
  const compSection = h('div', { class: 'side-section' },
    h('div', { class: 'side-head' }, h('span', {}, '主组件'), h('span', { class: 'count', 'data-testid': 'component-count' }, String(components().length))),
    ...components().map((c) => {
      const active = state.current && state.current.kind === 'component' && state.current.id === c.id;
      return h('button', {
        type: 'button',
        class: 'doc-item' + (active ? ' active' : ''),
        dataset: { testid: 'doc-component', docId: c.id },
        on: { click: () => openDoc('component', c.id) },
      },
        h('div', { class: 'doc-title' },
          h('span', { class: 'doc-dot' }),
          h('span', { style: { overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' } }, c.name),
          c.detachedFrom ? h('span', { class: 'tag tag-detached', title: '由实例脱离物化而来，与主版无关联' }, '已脱离') : null
        ),
        h('div', { class: 'doc-sub' }, `${Object.keys(c.nodes || {}).length} 个节点 · id ${c.id}`)
      );
    }),
    h('button', {
      type: 'button', class: 'btn btn-block btn-small side-add', dataset: { testid: 'new-component-btn' },
      on: { click: () => { state.createMode = state.createMode === 'component' ? null : 'component'; renderSidebar(); } },
    }, state.createMode === 'component' ? '取消新建' : '＋ 新建组件')
  );
  sb.append(compSection);

  // 新建组件表单
  if (state.createMode === 'component') {
    sb.append(renderCreateComponentForm());
  }

  // 实例
  const instItems = instances().map((i) => {
    const resolved = resolveInstance(i);
    const active = state.current && state.current.kind === 'instance' && state.current.id === i.id;
    const activeOverrideNodes = Object.keys(i.overrides || {}).filter((nid) => resolved.nodes[nid]).length;
    return h('button', {
      type: 'button',
      class: 'doc-item is-instance' + (active ? ' active' : ''),
      dataset: { testid: 'doc-instance', docId: i.id },
      on: { click: () => openDoc('instance', i.id) },
    },
      h('div', { class: 'doc-title' },
        h('span', { class: 'doc-dot' }),
        h('span', { style: { overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' } }, i.name),
        resolved.orphans.length ? h('span', {
          class: 'tag tag-orphan', title: `有 ${resolved.orphans.length} 个节点的覆写在主组件中已不存在（孤立覆写，已保留）`,
          dataset: { testid: 'orphan-count' },
        }, `孤立 ${resolved.orphans.length}`) : null
      ),
      h('div', { class: 'doc-sub' },
        h('span', {}, `← ${resolved.master ? resolved.master.name : '主组件缺失'}`),
        activeOverrideNodes ? h('span', { class: 'tag tag-override' }, `${activeOverrideNodes} 节点覆写`) : null
      )
    );
  });

  const instSection = h('div', { class: 'side-section' },
    h('div', { class: 'side-head' }, h('span', {}, '实例'), h('span', { class: 'count', 'data-testid': 'instance-count' }, String(instances().length))),
    ...instItems,
    h('button', {
      type: 'button', class: 'btn btn-block btn-small side-add', dataset: { testid: 'new-instance-btn' },
      on: { click: () => { state.createMode = state.createMode === 'instance' ? null : 'instance'; renderSidebar(); } },
    }, state.createMode === 'instance' ? '取消新建' : '＋ 新建实例')
  );
  sb.append(instSection);

  if (state.createMode === 'instance') {
    sb.append(renderCreateInstanceForm());
  }

  // 底部说明
  sb.append(h('div', { class: 'side-section', style: { marginTop: '14px' } },
    h('div', { class: 'doc-sub', style: { lineHeight: '1.7' } },
      '语义：覆写按节点身份 id 存储；改名、移动、加属性都跟随 id；删节点保留孤立覆写，撤销删除自动恢复；脱离即物化。')
  ));
}

function renderCreateComponentForm() {
  const nameInput = h('input', { class: 'input', type: 'text', placeholder: '组件名称，例如：导航按钮', dataset: { testid: 'new-component-name' } });
  const form = h('div', { class: 'create-card', dataset: { testid: 'create-component-form' } },
    h('h4', {}, '新建普通组件'),
    h('div', { class: 'field' }, h('label', {}, '组件名称'), nameInput),
    h('div', { class: 'create-actions' },
      h('button', {
        type: 'button', class: 'btn btn-primary btn-small', dataset: { testid: 'create-component-submit' },
        on: {
          click: async () => {
            const name = nameInput.value.trim();
            if (!name) { toast('请输入组件名称', 'error'); return; }
            const r = await runMutation(() => api('POST', '/api/components', { name }), {
              success: (res) => { state.createMode = null; openDoc('component', res.component.id); },
            });
            if (r) state.createMode = null;
          },
        },
      }, '创建'),
      h('button', { type: 'button', class: 'btn btn-small', on: { click: () => { state.createMode = null; renderSidebar(); } } }, '取消')
    )
  );
  setTimeout(() => nameInput.focus(), 0);
  return form;
}

function renderCreateInstanceForm() {
  const masterSelect = h('select', { dataset: { testid: 'new-instance-master' } },
    ...components().map((c) => h('option', { value: c.id }, `${c.name}（${c.id}）`))
  );
  const nameInput = h('input', { class: 'input', type: 'text', placeholder: '实例名称（可留空，用主组件名）', dataset: { testid: 'new-instance-name' } });
  if (!components().length) {
    return h('div', { class: 'create-card' }, h('h4', {}, '还没有主组件，请先新建组件。'));
  }
  const form = h('div', { class: 'create-card', dataset: { testid: 'create-instance-form' } },
    h('h4', {}, '新建实例（引用主组件）'),
    h('div', { class: 'field' }, h('label', {}, '主组件'), masterSelect),
    h('div', { class: 'field' }, h('label', {}, '实例显示名称'), nameInput),
    h('div', { class: 'create-actions' },
      h('button', {
        type: 'button', class: 'btn btn-primary btn-small', dataset: { testid: 'create-instance-submit' },
        on: {
          click: async () => {
            const masterId = masterSelect.value;
            const name = nameInput.value.trim();
            const r = await runMutation(() => api('POST', '/api/instances', { masterId, name: name || undefined }), {
              success: (res) => { state.createMode = null; openDoc('instance', res.instance.id); },
            });
            if (r) state.createMode = null;
          },
        },
      }, '创建实例'),
      h('button', { type: 'button', class: 'btn btn-small', on: { click: () => { state.createMode = null; renderSidebar(); } } }, '取消')
    )
  );
  setTimeout(() => nameInput.focus(), 0);
  return form;
}

// ---------------------------------------------------------------------------
// 结构树面板
// ---------------------------------------------------------------------------

function renderTreePanel(ctx) {
  const hint = $('#tree-context-hint');
  const toolbar = $('#tree-toolbar');
  const createBox = $('#tree-create');
  const tree = $('#tree');
  const banner = $('#orphan-banner');

  toolbar.replaceChildren();
  createBox.replaceChildren();
  tree.replaceChildren();
  banner.hidden = true;
  banner.replaceChildren();

  if (!ctx) {
    hint.textContent = '';
    tree.append(h('div', { class: 'empty-hint' }, '请在左侧选择或新建一个组件 / 实例'));
    return;
  }

  if (ctx.kind === 'component') {
    hint.textContent = `主组件 · ${ctx.doc.name}`;
    hint.dataset.testid = 'tree-context';
    renderComponentToolbar(toolbar, ctx);
    renderNodeCreateForm(createBox, ctx);
  } else {
    hint.textContent = `实例 · ${ctx.doc.name}（继承自 ${ctx.resolved.master ? ctx.resolved.master.name : '未知主组件'}）`;
    hint.dataset.testid = 'tree-context';
    toolbar.append(h('button', {
      type: 'button', class: 'btn btn-small', dataset: { testid: 'open-master-btn' },
      on: { click: () => openDoc('component', ctx.resolved.masterId) },
    }, '在主组件中编辑结构 →'));
    createBox.append(h('div', { class: 'create-hint' },
      '实例的结构与节点显示名称实时跟随主组件；这里只能改属性覆写。改名 / 挪动 / 增删节点请回到主组件。'));
  }

  tree.setAttribute('aria-label', ctx.kind === 'component' ? '主组件结构树' : '实例有效结构树');
  tree.append(renderTree(ctx));

  if (ctx.kind === 'instance' && ctx.resolved.orphans.length) {
    banner.hidden = false;
    banner.append(
      h('span', {}, `⚠ 主组件当前树中已有 ${ctx.resolved.orphans.length} 个节点身份被删除，对应的孤立覆写仍保留在检查器中（不会错贴到邻居）。`),
      h('button', {
        type: 'button', class: 'btn btn-small btn-ghost', dataset: { testid: 'goto-orphans-btn' },
        on: { click: () => $('#orphan-section')?.scrollIntoView({ behavior: 'smooth', block: 'start' }) },
      }, '查看孤立覆写')
    );
  }
}

function renderTree(ctx) {
  const root = ctx.nodeMap[ctx.rootId];
  const ul = h('ul', { class: 'tree-root' });
  if (root) ul.append(renderTreeNode(root, 0, ctx));
  return ul;
}

function renderTreeNode(node, depth, ctx) {
  const id = node.id;
  const kids = (node.children || []).filter((cid) => ctx.nodeMap[cid]);
  const hasKids = kids.length > 0;
  const collapsed = state.collapsed.has(id);
  const selected = state.selected === id;

  const row = h('div', {
    class: 'tree-row' + (selected ? ' selected' : ''),
    style: { paddingLeft: `${6 + depth * 18}px` },
    dataset: { nodeId: id, testid: 'tree-row' },
    role: 'treeitem',
    'aria-selected': selected ? 'true' : 'false',
    on: { click: () => selectNode(id) },
  });

  if (hasKids) {
    row.append(h('button', {
      type: 'button', class: 'twist', title: collapsed ? '展开' : '折叠', 'aria-label': collapsed ? '展开' : '折叠',
      on: { click: (e) => { e.stopPropagation(); state.collapsed.has(id) ? state.collapsed.delete(id) : state.collapsed.add(id); render(); } },
    }, collapsed ? '▸' : '▾'));
  } else {
    row.append(h('span', { class: 'twist twist-empty', 'aria-hidden': 'true' }));
  }

  row.append(h('span', { class: `kind-badge kind-${node.kind || 'unknown'}`, title: `类型：${node.kind}` }, kindLabel(node.kind)));
  row.append(h('span', { class: 'node-name', title: node.name }, node.name));
  row.append(h('span', { class: 'node-id', title: '稳定身份 ID：改名、移动都不变；覆写按它归属' }, id));

  if (ctx.kind === 'instance') {
    const keys = overrideKeySet(ctx.inst, id);
    if (keys.length) {
      row.append(h('span', { class: 'ov-marker', title: `该节点有 ${keys.length} 条覆写：${keys.join(', ')}`, dataset: { testid: 'override-marker' } }, '覆写'));
    }
  }

  if (ctx.editable) {
    row.append(h('span', { class: 'row-actions' },
      h('button', {
        type: 'button', class: 'icon-btn', title: '在此节点下添加子节点', 'aria-label': '添加子节点',
        on: { click: (e) => { e.stopPropagation(); selectNode(id); focusNewNodeName(); } },
      }, '＋')
    ));
  }

  const li = h('li', { class: 'tree-li', dataset: { nodeId: id, testid: 'tree-node' }, role: 'none' });
  li.append(row);

  if (hasKids && !collapsed) {
    const childUl = h('ul', { class: 'tree-children', role: 'group' });
    for (const cid of kids) {
      childUl.append(renderTreeNode(ctx.nodeMap[cid], depth + 1, ctx));
    }
    li.append(childUl);
  }
  return li;
}

function selectNode(id) {
  state.selected = id;
  render();
}

function focusNewNodeName() {
  const input = $('#new-node-name');
  if (input) {
    input.focus();
    const ctx = currentContext();
    if (ctx && ctx.editable && state.selected) {
      // 添加表单默认挂到当前选中节点，提示一下
      input.placeholder = `新节点将添加到「${ctx.nodeMap[state.selected]?.name || state.selected}」下`;
    }
  }
}

function renderComponentToolbar(toolbar, ctx) {
  const nid = state.selected;
  const isRoot = nid === ctx.rootId;
  const loc = nid ? locateNode(ctx.doc, nid) : null;

  const mk = (label, testid, handler, disabled, title) => h('button', {
    type: 'button', class: 'btn btn-small tree-toolbar-btn', dataset: { testid },
    disabled: !!disabled, title: title || '',
    on: { click: handler },
  }, label);

  toolbar.append(
    mk('↑ 上移', 'move-up-btn', () => moveSelected('up'), !loc || loc.index <= 0, '在同级中向上移动'),
    mk('↓ 下移', 'move-down-btn', () => moveSelected('down'), !loc || loc.index < 0 || loc.index >= (ctx.doc.nodes[loc.parentId]?.children || []).length - 1, '在同级中向下移动'),
    mk('⇤ 升级', 'move-promote-btn', () => moveSelected('promote'), !loc || isRoot || !locateParentOfParent(ctx.doc, loc.parentId), '移出到父节点的父级（与原父节点同级）'),
    mk('⇥ 降级', 'move-demote-btn', () => moveSelected('demote'), !loc || !previousSiblingId(ctx.doc, loc), '移入上一个兄弟节点内部'),
    mk('🗑 删除节点', 'delete-node-btn', () => armDeleteNode(), isRoot || !nid, isRoot ? '根节点不能删除' : '删除该节点及其子树；实例上的覆写会保留为孤立覆写（可撤销恢复）')
  );
}

function renderNodeCreateForm(box, ctx) {
  const kindSelect = h('select', { dataset: { testid: 'new-node-kind' }, 'aria-label': '新节点类型' },
    h('option', { value: 'text' }, '文本 text'),
    h('option', { value: 'button' }, '按钮 button'),
    h('option', { value: 'box' }, '容器 box'),
    h('option', { value: 'input' }, '输入框 input'),
    h('option', { value: 'icon' }, '图标 icon')
  );
  const nameInput = h('input', {
    id: 'new-node-name', class: 'input', type: 'text', placeholder: '新节点显示名称（身份自动生成）',
    dataset: { testid: 'new-node-name' },
    on: { keydown: (e) => { if (e.key === 'Enter') addNewNode(kindSelect, nameInput, ctx); } },
  });
  const addBtn = h('button', {
    type: 'button', class: 'btn btn-primary btn-small', dataset: { testid: 'add-node-btn' },
    on: { click: () => addNewNode(kindSelect, nameInput, ctx) },
  }, '＋ 添加到选中节点');

  box.append(kindSelect, nameInput, addBtn,
    h('div', { class: 'create-hint' },
      '新节点成为当前选中节点的子节点（未选中则挂根节点）。显示名称可随时改；节点身份 id 永不变，实例覆写始终按 id 归属。'));
}

async function addNewNode(kindSelect, nameInput, ctx) {
  const name = nameInput.value.trim() || '新节点';
  const parentId = state.selected && ctx.nodeMap[state.selected] ? state.selected : ctx.rootId;
  await runMutation(() => api('POST', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes`, {
    kind: kindSelect.value, name, parentId,
  }), { success: (res) => { state.selected = res.node.id; toast(`已添加节点「${name}」（身份 ${res.node.id}）`, 'ok'); } });
}

// ---- 树位置计算（与后端 move 的“先摘除再按 index 插入”语义对应） ----

function locateNode(comp, nid) {
  if (nid === comp.rootId) return { parentId: null, index: -1 };
  for (const [pid, node] of Object.entries(comp.nodes || {})) {
    const idx = (node.children || []).indexOf(nid);
    if (idx >= 0) return { parentId: pid, index: idx };
  }
  return null;
}

function locateParentOfParent(comp, parentId) {
  if (!parentId || parentId === comp.rootId) return null;
  return locateNode(comp, parentId); // 父节点在其所属父级中的位置
}

function previousSiblingId(comp, loc) {
  if (!loc || loc.index <= 0 || !loc.parentId) return null;
  const parent = comp.nodes[loc.parentId];
  return parent.children[loc.index - 1] || null;
}

async function moveSelected(direction) {
  const ctx = currentContext();
  if (!ctx || !ctx.editable || !state.selected) return;
  const comp = ctx.doc;
  const nid = state.selected;
  const loc = locateNode(comp, nid);
  if (!loc || !loc.parentId) { toast('根节点不能移动', 'error'); return; }

  let targetParent = loc.parentId;
  let index = loc.index;

  if (direction === 'up') {
    if (loc.index <= 0) return;
    index = loc.index - 1; // 摘除后插入位
  } else if (direction === 'down') {
    const len = (comp.nodes[loc.parentId].children || []).length;
    if (loc.index >= len - 1) return;
    index = loc.index + 1;
  } else if (direction === 'promote') {
    const pp = locateParentOfParent(comp, loc.parentId);
    if (!pp) { toast('已经在根层级，无法升级', 'error'); return; }
    targetParent = pp.parentId; // 父节点的父级（根的 children 也在 root 节点上）
    index = pp.index + 1;       // 放到原父节点之后
  } else if (direction === 'demote') {
    const prev = previousSiblingId(comp, loc);
    if (!prev) { toast('前面没有兄弟节点，无法降级', 'error'); return; }
    targetParent = prev;
    index = (comp.nodes[prev].children || []).length;
  }

  await runMutation(() => api('POST', `/api/components/${encodeURIComponent(comp.id)}/nodes/${encodeURIComponent(nid)}/move`, {
    parentId: targetParent, index,
  }), { success: () => toast('节点已移动，身份与覆写归属不变', 'ok') });
}

function armDeleteNode() {
  const btn = document.querySelector('[data-testid="delete-node-btn"]');
  if (!btn) return;
  armButton(btn, async () => {
    const ctx = currentContext();
    if (!ctx || !state.selected) return;
    const nid = state.selected;
    const res = await runMutation(
      () => api('DELETE', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes/${encodeURIComponent(nid)}`),
      { success: (r) => { state.selected = ctx.rootId; toast(`已删除节点及 ${r.deleted.length - 1} 个后代；实例覆写已保留为孤立覆写，可点“撤销”恢复`, 'ok'); } }
    );
    return res;
  }, '确认删除？');
}

// ---------------------------------------------------------------------------
// 预览（普通 HTML 控件递归渲染有效树）
// ---------------------------------------------------------------------------

function renderPreview(ctx) {
  const canvas = $('#preview-canvas');
  canvas.replaceChildren();
  const jsonPre = $('#resolved-json');

  if (!ctx) {
    canvas.append(h('div', { class: 'empty-hint' }, '暂无预览内容'));
    jsonPre.hidden = true;
    return;
  }

  const root = ctx.nodeMap[ctx.rootId];
  const stage = h('div', { class: 'preview-stage', dataset: { testid: 'preview-stage' } });
  if (root) stage.append(renderPreviewNode(root, ctx));
  canvas.append(stage);

  if (state.showJson) {
    jsonPre.hidden = false;
    jsonPre.textContent = JSON.stringify(buildEffectiveTreeJson(ctx), null, 2);
  } else {
    jsonPre.hidden = true;
  }
}

function buildEffectiveTreeJson(ctx) {
  const nodes = {};
  for (const [id, n] of Object.entries(ctx.nodeMap)) {
    nodes[id] = { id: n.id, name: n.name, kind: n.kind, children: n.children || [], props: n.props || {} };
  }
  const out = { context: ctx.kind, rootId: ctx.rootId, nodes };
  if (ctx.kind === 'instance') out.orphans = ctx.resolved.orphans;
  return out;
}

function styleFromProps(props, kind) {
  const style = {};
  const num = (v) => (typeof v === 'number' ? `${v}px` : v);
  if (props.color !== undefined) style.color = props.color;
  if (props.background !== undefined) style.background = props.background;
  else if (props.bg !== undefined) style.background = props.bg;
  if (props.fontSize !== undefined) style.fontSize = num(props.fontSize);
  if (props.fontWeight !== undefined) style.fontWeight = props.fontWeight;
  if (props.radius !== undefined) style.borderRadius = num(props.radius);
  else if (props.borderRadius !== undefined) style.borderRadius = num(props.borderRadius);
  if (props.padding !== undefined) style.padding = props.padding;
  if (props.border !== undefined) style.border = props.border;
  if (props.width !== undefined) style.width = num(props.width);
  if (props.height !== undefined) style.height = num(props.height);
  if (props.margin !== undefined) style.margin = props.margin;
  if (props.gap !== undefined) style.gap = num(props.gap);
  if (props.opacity !== undefined) style.opacity = props.opacity;
  if (props.textAlign !== undefined) style.textAlign = props.textAlign;
  if (kind === 'button') {
    style.display = 'inline-flex';
    style.alignItems = 'center';
    style.justifyContent = 'center';
    if (style.gap === undefined) style.gap = '6px';
    if (style.border === undefined) style.border = 'none';
  } else if (kind === 'box') {
    style.display = 'flex';
    style.flexDirection = props.direction === 'row' ? 'row' : 'column';
    if (style.alignItems === undefined) style.alignItems = props.alignItems || 'stretch';
  }
  return style;
}

function renderPreviewNode(node, ctx) {
  const props = node.props || {};
  const kids = (node.children || []).filter((cid) => ctx.nodeMap[cid]).map((cid) => renderPreviewNode(ctx.nodeMap[cid], ctx));
  const selectedCls = state.selected === node.id ? ' pv-selected' : '';
  const clickSelect = (e) => { e.stopPropagation(); selectNode(node.id); };
  const common = {
    dataset: { nodeId: node.id, testid: 'preview-node' },
    class: `pv-control pv-${node.kind || 'unknown'}${selectedCls}`,
    style: styleFromProps(props, node.kind),
    title: `节点身份 ${node.id}`,
    on: { click: clickSelect },
  };

  if (node.kind === 'button') {
    const btn = h('button', { ...common, type: 'button', dataset: { ...common.dataset, testid: 'preview-button' } });
    if (kids.length) appendKids(btn, kids);
    else btn.textContent = props.text !== undefined ? String(props.text) : node.name;
    return btn;
  }

  if (node.kind === 'input') {
    return h('input', {
      ...common,
      type: inputType(props),
      class: `pv-control pv-input${selectedCls}`,
      placeholder: props.placeholder !== undefined ? String(props.placeholder) : (props.text !== undefined ? String(props.text) : ''),
      value: props.value !== undefined ? String(props.value) : '',
      disabled: !!props.disabled,
      readOnly: true,
      tabIndex: -1,
      'aria-label': node.name,
    });
  }

  if (node.kind === 'icon') {
    const span = h('span', { ...common, dataset: { ...common.dataset, testid: 'preview-icon' }, 'aria-label': node.name });
    span.textContent = props.glyph !== undefined ? String(props.glyph) : (props.text !== undefined ? String(props.text) : '★');
    return span;
  }

  if (node.kind === 'box') {
    const div = h('div', common);
    if (kids.length) appendKids(div, kids);
    else if (props.text !== undefined) div.textContent = String(props.text);
    else div.append(h('span', { class: 'pv-empty-label' }, node.name));
    return div;
  }

  // text 及其它类型
  const span = h('span', common);
  if (kids.length) appendKids(span, kids);
  else span.textContent = props.text !== undefined ? String(props.text) : node.name;
  return span;
}

function inputType(props) {
  if (props.inputType === 'number') return 'number';
  if (props.inputType === 'email') return 'email';
  if (props.inputType === 'password') return 'password';
  if (props.inputType === 'checkbox') return 'checkbox';
  return 'text';
}

// ---------------------------------------------------------------------------
// 右侧检查器
// ---------------------------------------------------------------------------

function renderInspector(ctx) {
  const ins = $('#inspector');
  ins.replaceChildren();
  if (!ctx) {
    ins.append(h('div', { class: 'empty-hint' }, '请选择一个组件或实例'));
    return;
  }

  ins.append(renderDocCard(ctx));

  const node = ctx.nodeMap[state.selected];
  if (node) ins.append(renderNodeCard(ctx, node));

  if (ctx.kind === 'instance' && ctx.resolved.orphans.length) {
    ins.append(renderOrphanSection(ctx));
  }
}

function renderDocCard(ctx) {
  const card = h('section', { class: 'card', dataset: { testid: 'doc-card' } });
  const row = h('div', { class: 'card-title-row' },
    h('h3', {}, ctx.kind === 'component' ? '主组件 / 普通组件' : '组件实例')
  );
  card.append(row);

  if (ctx.kind === 'component') {
    const nameInput = h('input', { type: 'text', value: ctx.doc.name, dataset: { testid: 'component-name-input' } });
    nameInput.addEventListener('change', async () => {
      const name = nameInput.value.trim();
      if (!name || name === ctx.doc.name) { nameInput.value = ctx.doc.name; return; }
      await runMutation(() => api('PATCH', `/api/components/${encodeURIComponent(ctx.doc.id)}`, { name }));
    });
    card.append(
      h('div', { class: 'field' }, h('label', {}, '组件显示名称'), nameInput),
      h('div', { class: 'meta-line' }, h('span', {}, '组件 ID'), h('code', {}, ctx.doc.id)),
      ctx.doc.detachedFrom ? h('div', { class: 'meta-line' }, h('span', {}, '来源'), h('span', { class: 'tag tag-detached' }, `由实例 ${ctx.doc.detachedFrom} 脱离物化`)) : null,
      h('div', { class: 'meta-line' }, h('span', {}, '节点总数'), h('code', {}, String(Object.keys(ctx.doc.nodes || {}).length)))
    );
  } else {
    const inst = ctx.inst;
    const nameInput = h('input', { type: 'text', value: inst.name, dataset: { testid: 'instance-name-input' } });
    nameInput.addEventListener('change', async () => {
      const name = nameInput.value.trim();
      if (!name || name === inst.name) { nameInput.value = inst.name; return; }
      await runMutation(() => api('PATCH', `/api/instances/${encodeURIComponent(inst.id)}`, { name }));
    });
    card.append(
      h('div', { class: 'field' }, h('label', {}, '实例显示名称'), nameInput),
      h('div', { class: 'meta-line' }, h('span', {}, '实例 ID'), h('code', {}, inst.id)),
      h('div', { class: 'meta-line' }, h('span', {}, '主组件'),
        ctx.resolved.master
          ? h('button', { type: 'button', class: 'btn-link', dataset: { testid: 'goto-master-link' }, on: { click: () => openDoc('component', ctx.resolved.masterId) } }, `${ctx.resolved.master.name}（${ctx.resolved.masterId}）`)
          : h('span', { class: 'tag tag-orphan' }, '主组件缺失'))
    );

    const actions = h('div', { class: 'doc-actions', style: { marginTop: '10px' } });
    const resetAllBtn = h('button', {
      type: 'button', class: 'btn', dataset: { testid: 'reset-overrides-btn' },
      on: {
        click: (ev) => armButton(ev.currentTarget, async () => {
          const r = await runMutation(() => api('POST', `/api/instances/${encodeURIComponent(inst.id)}/reset`),
            { success: () => toast('已清空全部覆写，实例完全跟随主组件', 'ok') });
          return r;
        }, '确认清空全部覆写？'),
      },
    }, '↺ 重置全部覆写');
    const detachBtn = h('button', {
      type: 'button', class: 'btn btn-primary', dataset: { testid: 'detach-btn' },
      on: {
        click: (ev) => armButton(ev.currentTarget, async () => {
          const r = await runMutation(
            () => api('POST', `/api/instances/${encodeURIComponent(inst.id)}/detach`),
            { success: (res) => {
              toast(`已脱离：当前完整结果已物化为普通组件「${res.component.name}」，此后主版更新不再影响它`, 'ok');
              openDoc('component', res.component.id);
            } }
          );
          return r;
        }, '确认脱离并物化？'),
      },
    }, '⤓ 脱离为普通组件（物化当前结果）');
    actions.append(resetAllBtn, detachBtn);
    card.append(actions);
  }
  return card;
}

function renderNodeCard(ctx, node) {
  const card = h('section', { class: 'card', dataset: { testid: 'node-card', nodeId: node.id } });
  card.append(
    h('div', { class: 'card-title-row' },
      h('h3', {}, '节点属性'),
      h('span', { class: `kind-badge kind-${node.kind || 'unknown'}`, style: { width: 'auto', padding: '0 8px', borderRadius: '999px', height: '22px' } }, kindLabel(node.kind))
    ),
    h('div', { class: 'identity-row' },
      h('span', { class: 'id-label' }, '身份 ID'),
      h('span', { class: 'id-value', dataset: { testid: 'node-id-value' } }, node.id),
      h('span', { style: { flex: '1' } }),
      h('button', { type: 'button', class: 'icon-btn', title: '复制身份 ID', 'aria-label': '复制身份 ID', dataset: { testid: 'copy-id-btn' }, on: { click: () => copyText(node.id) } }, '⧉')
    ),
    h('p', { class: 'identity-note' }, 'ID 是节点的稳定身份：主组件改名、挪动、增删属性都不改 ID；实例覆写按 ID 跟随，不会按树路径错贴到邻居。')
  );

  if (ctx.kind === 'component') {
    const nameInput = h('input', { type: 'text', value: node.name, dataset: { testid: 'node-name-input' } });
    nameInput.addEventListener('change', async () => {
      const name = nameInput.value.trim();
      if (!name || name === node.name) { nameInput.value = node.name; return; }
      await runMutation(() => api('PATCH', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes/${encodeURIComponent(node.id)}`, { name }),
        { success: () => toast(`显示名称已改为「${name}」，身份 ${node.id} 不变`, 'ok') });
    });
    const kindSelect = h('select', { dataset: { testid: 'node-kind-select' } },
      ...['text', 'button', 'box', 'input', 'icon'].map((k) => h('option', { value: k, ...(node.kind === k ? { selected: true } : {}) }, `${k}（${KIND_LABEL[k]}）`))
    );
    kindSelect.addEventListener('change', async () => {
      await runMutation(() => api('PATCH', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes/${encodeURIComponent(node.id)}`, { kind: kindSelect.value }));
    });
    card.append(
      h('div', { class: 'field' }, h('label', {}, '显示名称（name，可改）'), nameInput),
      h('div', { class: 'field' }, h('label', {}, '节点类型'), kindSelect)
    );
    renderMasterProps(card, ctx, node);
  } else {
    const masterNode = ctx.resolved.master ? ctx.resolved.master.nodes[node.id] : null;
    card.append(
      h('div', { class: 'field' },
        h('label', {}, '显示名称（跟随主组件）'),
        h('div', { class: 'readonly-name', dataset: { testid: 'instance-node-name' } },
          h('span', {}, node.name),
          h('span', { class: 'follow-tag' }, '继承')
        )
      )
    );
    renderInstanceProps(card, ctx, node, masterNode);
  }

  return card;
}

// ---- 主组件属性编辑（直接改主组件） ----

function renderMasterProps(card, ctx, node) {
  const props = node.props || {};
  const list = h('div', { dataset: { testid: 'prop-list' } });
  for (const key of Object.keys(props)) {
    list.append(renderMasterPropRow(ctx, node, key, props[key]));
  }
  card.append(list);

  const keyInput = h('input', { type: 'text', placeholder: '新属性 key，如 radius', dataset: { testid: 'add-prop-key' } });
  const valInput = h('input', { type: 'text', placeholder: '值（true/数字/文本）', dataset: { testid: 'add-prop-value' } });
  const addBtn = h('button', {
    type: 'button', class: 'btn btn-small btn-primary', dataset: { testid: 'add-prop-submit' },
    on: {
      click: async () => {
        const key = keyInput.value.trim();
        if (!key) { toast('属性 key 不能为空', 'error'); return; }
        await runMutation(() => api('PUT', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes/${encodeURIComponent(node.id)}/props`,
          { key, value: parseScalar(valInput.value) }),
          { success: () => toast(`已新增属性 ${key}，所有未覆写该属性的实例会自动跟随`, 'ok') });
      },
    },
  }, '＋');
  card.append(h('div', { class: 'prop-add', dataset: { testid: 'add-prop-row' } }, keyInput, valInput, addBtn));
}

function renderMasterPropRow(ctx, node, key, value) {
  const row = h('div', { class: 'prop-row', dataset: { testid: 'prop-row', propKey: key, source: 'master' } });
  const del = h('button', {
    type: 'button', class: 'icon-btn prop-del', title: '删除该属性', 'aria-label': '删除属性', dataset: { testid: 'delete-prop-btn' },
    on: { click: () => runMutation(() => api('DELETE', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes/${encodeURIComponent(node.id)}/props/${encodeURIComponent(key)}`)) },
  }, '🗑');
  row.append(
    h('div', { class: 'prop-head' },
      h('span', { class: 'prop-key' }, key),
      h('span', { class: 'src-badge src-master' }, '主组件'),
      h('span', { class: 'spacer' }),
      del
    ),
    h('div', { class: 'prop-control' }, valueControl(value, (v) =>
      runMutation(() => api('PUT', `/api/components/${encodeURIComponent(ctx.doc.id)}/nodes/${encodeURIComponent(node.id)}/props`, { key, value: v }))
    ))
  );
  return row;
}

// ---- 实例属性：区分继承 / 覆写 ----

function renderInstanceProps(card, ctx, node, masterNode) {
  const inst = ctx.inst;
  const ovNode = (inst.overrides || {})[node.id] || {};
  const masterProps = masterNode ? masterNode.props || {} : {};
  const keys = [...Object.keys(masterProps)];
  for (const k of Object.keys(ovNode)) if (!keys.includes(k)) keys.push(k);

  const list = h('div', { dataset: { testid: 'prop-list' } });
  if (!keys.length) {
    list.append(h('div', { class: 'empty-hint', style: { padding: '10px' } }, '该节点暂无属性，可在下方添加覆写。'));
  }
  for (const key of keys) {
    list.append(renderInstancePropRow(ctx, node.id, key, node.props[key], ovNode[key], masterProps[key], !!ovNode[key] || Object.prototype.hasOwnProperty.call(ovNode, key)));
  }
  card.append(list);

  // 为“主组件没有的 key”也允许直接加覆写（本地扩展属性）
  const keyInput = h('input', { type: 'text', placeholder: '覆写属性 key', dataset: { testid: 'add-override-key' } });
  const valInput = h('input', { type: 'text', placeholder: '覆写值', dataset: { testid: 'add-override-value' } });
  const addBtn = h('button', {
    type: 'button', class: 'btn btn-small btn-primary', dataset: { testid: 'add-override-submit' },
    on: {
      click: async () => {
        const key = keyInput.value.trim();
        if (!key) { toast('属性 key 不能为空', 'error'); return; }
        await runMutation(() => api('POST', `/api/instances/${encodeURIComponent(inst.id)}/overrides`,
          { nodeId: node.id, key, value: parseScalar(valInput.value) }),
          { success: () => toast(`已在节点 ${node.id} 上记录覆写 ${key}`, 'ok') });
      },
    },
  }, '＋');
  card.append(h('div', { class: 'prop-add' }, keyInput, valInput, addBtn));
}

function renderInstancePropRow(ctx, nodeId, key, effectiveValue, overrideValue, inheritedValue, isOverride) {
  const inst = ctx.inst;
  const row = h('div', {
    class: 'prop-row' + (isOverride ? ' prop-override' : ' prop-inherited'),
    dataset: { testid: 'prop-row', propKey: key, source: isOverride ? 'override' : 'inherited' },
  });

  const head = h('div', { class: 'prop-head' },
    h('span', { class: 'prop-key' }, key),
    isOverride
      ? h('span', { class: 'src-badge src-override', dataset: { testid: 'source-badge' }, title: '该属性只在本实例记录了修改，按节点身份归属' }, '● 覆写')
      : h('span', { class: 'src-badge src-inherited', dataset: { testid: 'source-badge' }, title: '未修改，值实时继承自主组件当前版本' }, '继承')
  );

  if (isOverride) {
    head.append(h('span', { class: 'spacer' }));
    head.append(h('button', {
      type: 'button', class: 'icon-btn reset-prop', title: '清除该覆写，恢复继承主组件值', 'aria-label': '恢复继承',
      dataset: { testid: 'reset-prop-btn' },
      on: { click: () => runMutation(() => api('DELETE', `/api/instances/${encodeURIComponent(inst.id)}/overrides/${encodeURIComponent(nodeId)}/${encodeURIComponent(key)}`),
        { success: () => toast(`已清除 ${key} 的覆写，恢复继承`, 'ok') }) },
    }, '↺'));
  }
  row.append(head);

  row.append(h('div', { class: 'prop-control' }, valueControl(effectiveValue, (v) =>
    runMutation(() => api('POST', `/api/instances/${encodeURIComponent(inst.id)}/overrides`, { nodeId, key, value: v }),
      { success: () => toast(`已记录覆写：${nodeId}.${key}`, 'ok') })
  )));

  if (isOverride && inheritedValue !== undefined) {
    row.append(h('div', { class: 'inherited-value', dataset: { testid: 'inherited-value' } },
      h('span', {}, '主组件继承值：'), h('code', {}, formatValue(inheritedValue))));
  } else if (!isOverride) {
    row.append(h('div', { class: 'inherited-value' }, h('span', {}, '跟随主组件；修改此控件即创建仅属于本实例的覆写')));
  }
  return row;
}

/** 按值类型生成编辑控件；commit 在 change / Enter / 失焦时触发。 */
function valueControl(value, onCommit) {
  if (typeof value === 'boolean') {
    return h('input', {
      type: 'checkbox', class: 'prop-bool', checked: value, dataset: { testid: 'prop-value' },
      on: { change: (e) => onCommit(e.target.checked) },
    });
  }
  const colorHex = typeof value === 'string' && /^#[0-9a-fA-F]{6}$/.test(value);
  if (colorHex) {
    const text = h('input', {
      type: 'text', class: 'prop-input', value, dataset: { testid: 'prop-value-text' },
      on: {
        change: (e) => onCommit(e.target.value),
        keydown: (e) => { if (e.key === 'Enter') e.target.blur(); },
      },
    });
    const picker = h('input', {
      type: 'color', class: 'prop-color', value, dataset: { testid: 'prop-value-color' },
      on: { change: (e) => { text.value = e.target.value; onCommit(e.target.value); } },
    });
    return h('div', { class: 'color-control' }, picker, text);
  }
  if (typeof value === 'number') {
    return h('input', {
      type: 'number', class: 'prop-input', value: String(value), step: 'any', dataset: { testid: 'prop-value' },
      on: { change: (e) => { const n = Number(e.target.value); onCommit(Number.isNaN(n) ? e.target.value : n); } },
    });
  }
  return h('input', {
    type: 'text', class: 'prop-input', value: value === null || value === undefined ? '' : String(value),
    dataset: { testid: 'prop-value' },
    on: {
      change: (e) => onCommit(e.target.value),
      keydown: (e) => { if (e.key === 'Enter') e.target.blur(); },
    },
  });
}

// ---- 孤立覆写区 ----

function renderOrphanSection(ctx) {
  const inst = ctx.inst;
  const section = h('section', { class: 'orphan-section', id: 'orphan-section', dataset: { testid: 'orphan-section' } });
  section.append(
    h('h3', {}, `⚠ 孤立覆写（${ctx.resolved.orphans.length} 个节点身份）`),
    h('p', { class: 'orphan-desc' },
      '这些覆写仍按原节点身份 id 保存，但主组件当前树里已经没有该节点（通常是主节点被删除）。它们不会渲染、也不会按路径贴到邻居；在主组件中“撤销删除”让同 id 节点恢复后，会自动重新生效。')
  );

  for (const o of ctx.resolved.orphans) {
    const card = h('div', { class: 'orphan-card', dataset: { testid: 'orphan-card', nodeId: o.nodeId } });
    const head = h('div', { class: 'orphan-card-head' },
      h('span', { class: 'id-value', dataset: { testid: 'orphan-node-id' } }, `节点身份 ${o.nodeId}`),
      h('span', { class: 'spacer' }),
      h('button', {
        type: 'button', class: 'btn btn-small', dataset: { testid: 'discard-orphan-node-btn' },
        on: {
          click: (ev) => armButton(ev.currentTarget, async () => {
            await runMutation(() => api('DELETE', `/api/instances/${encodeURIComponent(inst.id)}/overrides/${encodeURIComponent(o.nodeId)}`),
              { success: () => toast(`已丢弃节点 ${o.nodeId} 的全部孤立覆写`, 'ok') });
          }, '确认丢弃？'),
        },
      }, '丢弃全部')
    );
    card.append(head);
    for (const [key, val] of Object.entries(o.overrides || {})) {
      card.append(h('div', { class: 'orphan-kv', dataset: { testid: 'orphan-kv', propKey: key } },
        h('span', { class: 'k' }, key),
        h('span', { class: 'v' }, formatValue(val)),
        h('button', {
          type: 'button', class: 'icon-btn prop-del', title: '丢弃这条孤立覆写', 'aria-label': '丢弃该覆写',
          dataset: { testid: 'discard-orphan-key-btn' },
          on: { click: () => runMutation(() => api('DELETE', `/api/instances/${encodeURIComponent(inst.id)}/overrides/${encodeURIComponent(o.nodeId)}/${encodeURIComponent(key)}`)) },
        }, '✕')
      ));
    }
    section.append(card);
  }
  return section;
}

// ---------------------------------------------------------------------------
// 顶栏事件 & 启动
// ---------------------------------------------------------------------------

function bindStaticEvents() {
  $('#btn-undo').addEventListener('click', undo);
  $('#btn-save').addEventListener('click', async () => {
    try {
      await api('POST', '/api/save');
      markSaved();
      toast('已写入 data/store.json', 'ok');
    } catch (e) {
      toast('保存失败：' + e.message, 'error');
    }
  });
  $('#btn-reset').addEventListener('click', (ev) => {
    armButton(ev.currentTarget, async () => {
      const data = await runMutation(() => api('POST', '/api/reset'), {
        success: () => { state.createMode = null; toast('已恢复内置演示数据（可用撤销找回重置前状态）', 'ok'); },
      });
      if (data) {
        state.doc = data;
        $('#btn-undo').disabled = data.undoDepth === 0;
        render();
      }
    }, '确认重置为演示数据？');
  });
  $('#btn-toggle-json').addEventListener('click', (ev) => {
    state.showJson = !state.showJson;
    ev.currentTarget.textContent = state.showJson ? '隐藏有效结果 JSON' : '查看有效结果 JSON';
    renderPreview(currentContext());
  });

  document.addEventListener('keydown', (e) => {
    const target = e.target;
    const typing = target && (target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.tagName === 'SELECT' || target.isContentEditable);
    if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'z' && !typing) {
      e.preventDefault();
      undo();
    }
  });
}

async function init() {
  bindStaticEvents();
  try {
    state.doc = await api('GET', '/api/state');
    $('#btn-undo').disabled = state.doc.undoDepth === 0;
  } catch (e) {
    $('#save-status').textContent = '无法连接 Java 本地服务';
    toast('连接 /api/state 失败：' + e.message + '。请先用 ./run.sh 启动 Java 服务。', 'error');
    return;
  }

  if (!applyHash()) {
    const inst = instances().find((i) => i.id === 'ins-buy') || instances()[0];
    if (inst) {
      state.current = { kind: 'instance', id: inst.id };
      state.selected = (inst.overrides && inst.overrides['btn-label']) ? 'btn-label' : null;
      history.replaceState(null, '', docHash('instance', inst.id, state.selected || undefined));
    } else if (components()[0]) {
      state.current = { kind: 'component', id: components()[0].id };
      history.replaceState(null, '', docHash('component', components()[0].id));
    }
  }
  render();
  markSaved(true);
}

// 暴露少量调试钩子，便于浏览器控制台 / 自动化核对
window.ComponentTree = {
  get state() { return state.doc; },
  resolveInstance,
  currentContext,
  openDoc,
  api,
};

init();
