// app.mjs —— 组件导航树主应用（无现成树组件，全部为原生 DOM）。
import { api } from './api.mjs';
import {
  IntentStore, Include, Exclude, Unspecified, STATE,
  computeState, flattenVisible, isFreshReply, intentName,
} from './intents.mjs';
import { VirtualList } from './virtual-list.mjs';

const LS_INTENTS = 'component-tree:intents:v1';
const LS_EXPANDED = 'component-tree:expanded:v1';
const LS_SCROLL = 'component-tree:scroll:v1';
const ROW_H = 36;

export class TreeApp {
  constructor(rootEl) {
    this.root = rootEl;
    this.nodes = new Map();      // 仅含已向客户端揭示的节点
    this.children = new Map();   // parentId('') 为根) -> 已揭示子 ID
    this.loaded = new Set();
    this.expanded = new Set();
    this.intents = new IntentStore();
    this.pending = new Map();    // parentId -> [{parentVer}]
    this.rows = [];
    this.focusIndex = 0;
    this.anchorIndex = 0;
    this.paused = false;
    this.log = [];
  }

  async init() {
    this.renderShell();
    const prefs = this.restorePrefs();
    await this.refresh('');
    // 服务端是新进程：把本地保存的显式意图同步回去，保证两端求值一致。
    if (prefs.hasIntents) {
      await api.restoreIntents(this.intents.toDocument().intents);
    }
    // 恢复上次展开（逐个触发懒加载，含暂停守卫）。
    for (const id of [...this.expanded]) {
      if (this.nodes.has(id) && this.nodes.get(id).hasChild && !this.loaded.has(id)) {
        await this.expand(id, { persist: false });
      }
    }
    this.vlist.setItems(this.rows, { preserveScroll: false });
    const savedScroll = Number(localStorage.getItem(LS_SCROLL));
    if (Number.isFinite(savedScroll)) this.scroller.scrollTop = savedScroll;
    this.bindKeys();
    this.record('初始化完成：根层级已加载，深层组件保持未加载（懒加载）。');
  }

  // ---------- 持久化 ----------
  restorePrefs() {
    let hasIntents = false;
    try {
      const doc = JSON.parse(localStorage.getItem(LS_INTENTS) || 'null');
      if (doc) {
        this.intents = IntentStore.fromDocument(doc);
        hasIntents = this.intents.snapshot().size > 0;
      }
      const ex = JSON.parse(localStorage.getItem(LS_EXPANDED) || '[]');
      this.expanded = new Set(ex);
    } catch { /* 首次启动无存档 */ }
    return { hasIntents };
  }

  persist() {
    localStorage.setItem(LS_INTENTS, JSON.stringify(this.intents.toDocument()));
    localStorage.setItem(LS_EXPANDED, JSON.stringify([...this.expanded]));
    localStorage.setItem(LS_SCROLL, String(this.scroller.scrollTop || 0));
  }

  // ---------- 与后端同步 ----------
  async refresh(parentId) {
    const reply = await api.tree(parentId);
    this.mergeTree(reply);
    this.rebuildRows();
  }

  mergeTree(reply) {
    const ids = [];
    for (const view of reply.children || []) {
      this.nodes.set(view.node.id, view.node);
      ids.push(view.node.id);
    }
    this.children.set(reply.parentId ?? '', ids);
    if (reply.loaded) this.loaded.add(reply.parentId ?? '');
  }

  async expand(id, { persist = true } = {}) {
    const node = this.nodes.get(id);
    if (!node || !node.hasChild) return;
    this.expanded.add(id);
    if (this.loaded.has(id)) { this.rebuildRows(); return; }

    const parentVer = await this.requestLoad(id);
    if (persist) this.persist();
    return parentVer;
  }

  // 发起加载并执行版本守卫；返回挂起/新鲜/过期三种结局。
  async requestLoad(id) {
    const before = await api.load(id);
    if (before.pending) {
      this.pushPending(id, before.parentVer);
      this.rebuildRows();
      this.record(`展开 ${id}：回复已暂停挂起（关系版本 v${before.parentVer}），子孙尚未加载，选择状态记为“未知范围”。`);
      return { outcome: 'pending', parentVer: before.parentVer };
    }
    return this.applyLoadReply(id, before.reply);
  }

  pushPending(id, parentVer) {
    const list = this.pending.get(id) || [];
    list.push({ parentVer });
    this.pending.set(id, list);
  }

  applyLoadReply(id, reply) {
    const requests = this.pending.get(id) || [];
    const request = requests.length ? requests[requests.length - 1] : { parentId: id, parentVer: reply.parentVer };
    if (!isFreshReply(request, reply)) {
      // 核心恢复规则：旧回复整体丢弃，已移动节点不会被挂回旧父节点。
      this.pending.delete(id);
      this.rebuildRows();
      this.record(`⚠ 丢弃来自 ${id} 的过期回复（请求 v${request.parentVer}，当前 v${reply.currentVer}），不挂载其中任何成员。`);
      return { outcome: 'stale', reply };
    }
    this.pending.delete(id);
    this.loaded.add(id);
    const ids = [];
    for (const child of reply.children || []) {
      this.nodes.set(child.id, child);
      ids.push(child.id);
    }
    this.children.set(id, ids);
    this.rebuildRows();
    this.record(`加载 ${id} 完成（v${reply.parentVer}）：揭示 ${ids.length} 个直接子组件。`);
    return { outcome: 'fresh', reply };
  }

  async togglePause() {
    if (!this.paused) {
      await api.pause();
      this.paused = true;
      this.record('已暂停：之后的展开请求只登记挂起，不返回子节点。');
    } else {
      const out = await api.resume();
      this.paused = false;
      for (const reply of out.replies || []) {
        const r = this.applyLoadReply(reply.parentId, reply);
        if (r.outcome === 'stale' && !this.paused) {
          // 关系已变化：自动重新发起一次新鲜请求，验证恢复后的正确挂载。
          await this.requestLoad(reply.parentId);
        }
      }
      this.record(`已放行 ${out.replies?.length || 0} 个挂起回复，过期回复已按版本守卫丢弃。`);
    }
    this.syncPauseButton();
  }

  collapse(id) {
    this.expanded.delete(id);
    this.rebuildRows();
    this.persist();
  }

  // ---------- 选择意图 ----------
  async setIntent(id, intent) {
    await api.intent(id, intentName(intent));
    this.intents.set(id, intent);
    this.rebuildRows();
    this.persist();
    this.record(`${intent === Include ? '选中（包含当前及未来子孙）' : '取消（明确排除）'}：${id}`);
  }

  async clearIntent(id) {
    await api.intent(id, 'unspecified');
    this.intents.clear(id);
    this.rebuildRows();
    this.persist();
    this.record(`清除 ${id} 的显式意图，恢复祖先继承。`);
  }

  // 鼠标/键盘范围扩选：对可见行区间统一施加同一意图。
  async rangeApply(toIndex, intent) {
    const from = Math.min(this.anchorIndex, toIndex);
    const to = Math.max(this.anchorIndex, toIndex);
    for (let i = from; i <= to; i++) {
      const row = this.rows[i];
      if (!row || row.placeholder) continue;
      this.intents.set(row.id, intent);
      await api.intent(row.id, intentName(intent));
    }
    this.focusIndex = toIndex;
    this.rebuildRows();
    this.persist();
    this.record(`范围扩选 [${from}..${to}] → ${intentName(intent)}（${to - from + 1} 行）。`);
  }

  // ---------- 移动 ----------
  async moveNode(id, newParentId) {
    if (id === newParentId) return;
    try {
      await api.move(id, newParentId);
    } catch (err) {
      this.record(`移动被拒绝：${err.message}`);
      return;
    }
    const node = this.nodes.get(id);
    const oldParent = node?.parentId ?? '';
    node && (node.parentId = newParentId);
    // 旧父节点若已加载，从其客户端列表移除（服务器已移除）。
    for (const [pid, ids] of this.children) {
      if (pid === newParentId) continue;
      const idx = ids.indexOf(id);
      if (idx >= 0) ids.splice(idx, 1);
    }
    // 新父节点已加载则直接刷新；未加载则发起一次加载，让被移动节点在
    // 新位置保持可见（同时揭示该父节点的其他当前子孙）。
    if (newParentId !== '' && !this.loaded.has(newParentId)) {
      await this.requestLoad(newParentId);
    }
    if (this.loaded.has(newParentId) || newParentId === '') await this.refresh(newParentId);
    if (this.loaded.has(oldParent)) await this.refresh(oldParent);
    this.rebuildRows();
    this.persist();
    this.record(`移动 ${id} → 父组件 ${newParentId || '根'}：ID 不变、显式意图保留，有效意图改按新祖先链求值。`);
  }

  // ---------- 导出与重开 ----------
  async exportSelection() {
    const doc = await api.exportSelection();
    this.persist();
    this.showExport(doc);
    this.record('导出：仅包含显式意图与已知成员，unloadedScopes 列出未知范围，enumeratedUnknown=false。');
  }

  async reopen() {
    // 模拟重新打开：用导出文档里的已知节点重建层级与懒加载边界，
    // 再仅按显式意图重新求值；未加载子孙依旧保持未知范围。
    const doc = await api.exportSelection();
    const keepExpanded = new Set(this.expanded);
    // 已加载（但未必展开）的父节点也要重新拉取，以恢复其已揭示成员。
    const keepLoaded = [...this.loaded].filter((id) => id !== '');
    this.nodes.clear();
    this.children.clear();
    this.loaded.clear();
    this.pending.clear();
    this.expanded = new Set();
    await api.restoreSnapshot(doc);
    await this.refresh('');
    // 先恢复展开集合，再按深度顺序重新加载曾加载的父节点（父先于子）。
    this.expanded = new Set(keepExpanded);
    for (const id of keepLoaded) {
      if (this.nodes.has(id) && !this.loaded.has(id)) {
        await this.requestLoad(id);
      }
    }
    this.rebuildRows();
    this.record('已按导出文档重新打开：层级（含移动结果）与显式意图恢复，展开节点仍按原意图计算四态。');
  }

  // ---------- 行模型 ----------
  ctx() {
    return {
      nodes: this.nodes,
      children: this.children,
      loaded: this.loaded,
      intents: this.intents.snapshot(),
    };
  }

  rebuildRows() {
    const rootIds = this.children.get('') || [];
    const visible = flattenVisible(rootIds, this.children, this.expanded);
    this.rows = [];
    for (const { id, depth } of visible) {
      const node = this.nodes.get(id);
      const state = computeState(id, this.ctx());
      this.rows.push({ id, depth, node, state, placeholder: false });
      if (this.expanded.has(id) && node.hasChild && !this.loaded.has(id)) {
        const pend = this.pending.get(id);
        this.rows.push({
          id: `${id}::__pending`, depth: depth + 1, placeholder: true,
          text: pend
            ? `⏳ 子节点回复已暂停挂起（${pend.length} 个请求，最新 v${pend[pend.length - 1].parentVer}）`
            : '加载中…',
        });
      }
    }
    if (this.vlist) this.vlist.setItems(this.rows);
    this.updateSummary();
  }

  // ---------- DOM ----------
  renderShell() {
    this.root.innerHTML = `
      <header class="toolbar">
        <button id="btn-pause" class="btn">⏸ 暂停加载</button>
        <button id="btn-export" class="btn">⤓ 导出选择</button>
        <button id="btn-reopen" class="btn">🔁 模拟重新打开</button>
        <span class="legend">
          <i class="box checked"></i>全选
          <i class="box unchecked"></i>未选
          <i class="box partial"></i>部分选
          <i class="box unknown"></i>未知范围
        </span>
      </header>
      <div class="main">
        <div id="tree-scroll" class="tree-scroll" tabindex="0" role="tree" aria-label="组件导航树"></div>
        <aside class="side">
          <section><h3>移动组件</h3>
            <label>节点 <select id="move-node"></select></label>
            <label>新父组件 <select id="move-parent"></select></label>
            <button id="btn-move" class="btn">移动</button>
          </section>
          <section><h3>导出结果</h3><pre id="export-out" class="export">尚未导出</pre></section>
          <section><h3>操作日志</h3><ul id="log" class="log"></ul></section>
        </aside>
      </div>`;
    this.scroller = this.root.querySelector('#tree-scroll');
    this.vlist = new VirtualList(this.scroller, ROW_H, (item, index) => this.renderRow(item, index));
    this.root.querySelector('#btn-pause').onclick = () => this.togglePause();
    this.root.querySelector('#btn-export').onclick = () => this.exportSelection();
    this.root.querySelector('#btn-reopen').onclick = () => this.reopen();
    this.root.querySelector('#btn-move').onclick = () => {
      const id = this.root.querySelector('#move-node').value;
      const pid = this.root.querySelector('#move-parent').value;
      this.moveNode(id, pid);
    };
  }

  renderRow(item, index) {
    const el = document.createElement('div');
    el.className = 'tree-row';
    el.style.height = `${ROW_H}px`;
    if (item.placeholder) {
      el.classList.add('placeholder-row');
      el.style.paddingLeft = `${12 + item.depth * 20}px`;
      el.textContent = item.text;
      return el;
    }
    const { node, state, depth } = item;
    el.style.paddingLeft = `${8 + depth * 20}px`;
    el.dataset.id = node.id;
    el.dataset.index = String(index);
    el.setAttribute('role', 'treeitem');
    el.setAttribute('aria-level', String(depth + 1));
    el.setAttribute('aria-selected', String(index === this.focusIndex));
    el.setAttribute('aria-checked', state === STATE.PARTIAL || state === STATE.UNKNOWN ? 'mixed'
      : state === STATE.CHECKED ? 'true' : 'false');

    const twisty = document.createElement('span');
    twisty.className = 'twisty';
    twisty.textContent = node.hasChild ? (this.expanded.has(node.id) ? '▾' : '▸') : '·';
    twisty.onclick = (e) => {
      e.stopPropagation();
      this.expanded.has(node.id) ? this.collapse(node.id) : this.expand(node.id);
    };

    const box = document.createElement('span');
    box.className = `box ${state}`;
    box.title = this.stateTitle(state);
    box.setAttribute('role', 'checkbox');
    box.onclick = (e) => {
      e.stopPropagation();
      this.focusIndex = index;
      this.anchorIndex = index;
      const next = state === STATE.CHECKED ? Exclude : Include;
      if (e.shiftKey) this.rangeApply(index, next);
      else this.setIntent(node.id, next);
    };

    const label = document.createElement('span');
    label.className = 'label';
    label.innerHTML = `<b>${node.name}</b><small>${node.kind} · ${node.id}</small>`;
    label.onclick = (e) => {
      this.focusIndex = index;
      if (e.shiftKey) {
        const cur = this.rows[index].state;
        this.rangeApply(index, cur === STATE.CHECKED ? Exclude : Include);
      }
      this.rebuildRows();
    };

    const inherit = document.createElement('span');
    inherit.className = 'inherit';
    const explicit = this.intents.explicit(node.id);
    inherit.textContent = explicit === Unspecified ? '继承' : intentName(explicit);
    inherit.title = '点击清除显式意图，恢复继承';
    inherit.onclick = (e) => { e.stopPropagation(); this.clearIntent(node.id); };

    el.append(twisty, box, label, inherit);
    return el;
  }

  stateTitle(state) {
    return {
      [STATE.CHECKED]: '全选：已知范围全部选中，无未加载子孙',
      [STATE.UNCHECKED]: '未选',
      [STATE.PARTIAL]: '部分选：已知子孙中同时存在选中与排除',
      [STATE.UNKNOWN]: '未知范围：选中意图下仍有未加载子孙，不能视为全选',
    }[state];
  }

  syncPauseButton() {
    const btn = this.root.querySelector('#btn-pause');
    btn.textContent = this.paused ? '▶ 放行挂起回复' : '⏸ 暂停加载';
    btn.classList.toggle('active', this.paused);
  }

  updateSummary() {
    const sel = this.root.querySelector('#move-node');
    const par = this.root.querySelector('#move-parent');
    if (!sel) return;
    const nodeIds = [...this.nodes.keys()].sort();
    sel.innerHTML = nodeIds.map((id) => `<option value="${id}">${id}</option>`).join('');
    const parentIds = ['', ...nodeIds];
    par.innerHTML = parentIds.map((id) => `<option value="${id}">${id || '（根）'}</option>`).join('');
  }

  showExport(doc) {
    const pre = this.root.querySelector('#export-out');
    pre.textContent = JSON.stringify(doc, null, 2);
  }

  record(msg) {
    this.log.push(msg);
    const ul = this.root.querySelector('#log');
    if (!ul) return;
    const li = document.createElement('li');
    li.textContent = msg;
    ul.prepend(li);
  }

  // ---------- 键盘 ----------
  bindKeys() {
    this.scroller.addEventListener('keydown', (e) => {
      const n = this.rows.length;
      const clamp = (i) => Math.max(0, Math.min(n - 1, i));
      const current = this.rows[this.focusIndex];
      switch (e.key) {
        case 'ArrowDown': e.preventDefault();
          if (e.shiftKey) { const i = clamp(this.focusIndex + 1); this.rangeApply(i, Include); }
          else this.focusIndex = clamp(this.focusIndex + 1);
          break;
        case 'ArrowUp': e.preventDefault();
          if (e.shiftKey) { const i = clamp(this.focusIndex - 1); this.rangeApply(i, Include); }
          else this.focusIndex = clamp(this.focusIndex - 1);
          break;
        case 'ArrowRight': e.preventDefault();
          if (current && !current.placeholder && current.node.hasChild && !this.expanded.has(current.id)) {
            this.anchorIndex = this.focusIndex;
            this.expand(current.id);
          }
          break;
        case 'ArrowLeft': e.preventDefault();
          if (current && this.expanded.has(current.id)) this.collapse(current.id);
          break;
        case 'Home': e.preventDefault(); this.focusIndex = 0; break;
        case 'End': e.preventDefault(); this.focusIndex = n - 1; break;
        case ' ': e.preventDefault();
          if (current && !current.placeholder) {
            this.anchorIndex = this.focusIndex;
            this.setIntent(current.id, current.state === STATE.CHECKED ? Exclude : Include);
          }
          break;
        case 'Enter': e.preventDefault();
          if (current && !current.placeholder) this.clearIntent(current.id);
          break;
        default: return;
      }
      this.rebuildRows();
      this.vlist.ensureVisible(this.focusIndex);
    });
  }
}
