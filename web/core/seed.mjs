// seed.mjs — the demo document workspace: two local documents (d1/d2),
// a realistic menu tree with stable action ids, radio/check groups and
// state-derived availability, plus the chaos scenario operation builders
// used by both web/app.mjs and test/checks.mjs.

import { Workspace, Document } from './document.mjs';

// ---- menu tree -----------------------------------------------------------

function fileMenuItems(overrides = {}) {
  return [
    { id: 'menu.file', label: '文件', parent: null, order: 10, kind: 'submenu' },
    { id: 'file.new', label: '新建…', parent: 'menu.file', order: 10, kind: 'action', shortcut: 'Ctrl+N' },
    { id: 'file.open', label: '打开…', parent: 'menu.file', order: 20, kind: 'action', shortcut: 'Ctrl+O' },
    { id: 'file.save', label: '保存', parent: 'menu.file', order: 30, kind: 'action', shortcut: 'Ctrl+S' },
    { id: 'file.saveas', label: '另存为…', parent: 'menu.file', order: 40, kind: 'action' },
    { id: 'sep.file.1', label: '', parent: 'menu.file', order: 50, kind: 'separator' },
    { id: 'file.close', label: '关闭文档', parent: 'menu.file', order: 60, kind: 'action' },

    { id: 'menu.edit', label: '编辑', parent: null, order: 20, kind: 'submenu' },
    { id: 'edit.undo', label: '撤销', parent: 'menu.edit', order: 10, kind: 'action', shortcut: 'Ctrl+Z' },
    { id: 'edit.redo', label: '重做', parent: 'menu.edit', order: 20, kind: 'action', shortcut: 'Ctrl+Y' },
    { id: 'sep.edit.1', label: '', parent: 'menu.edit', order: 30, kind: 'separator' },
    { id: 'edit.cut', label: '剪切', parent: 'menu.edit', order: 40, kind: 'action', shortcut: 'Ctrl+X' },
    { id: 'edit.copy', label: '复制', parent: 'menu.edit', order: 50, kind: 'action', shortcut: 'Ctrl+C' },
    { id: 'edit.paste', label: '粘贴', parent: 'menu.edit', order: 60, kind: 'action', shortcut: 'Ctrl+V' },

    { id: 'menu.view', label: '视图', parent: null, order: 30, kind: 'submenu' },
    { id: 'view.wordwrap', label: '自动换行', parent: 'menu.view', order: 10, kind: 'check', checked: true },
    { id: 'sep.view.1', label: '', parent: 'menu.view', order: 20, kind: 'separator' },
    { id: 'view.zoom.in', label: '放大', parent: 'menu.view', order: 30, kind: 'radio', group: 'zoom', checked: false },
    { id: 'view.zoom.fit', label: '适应窗口', parent: 'menu.view', order: 40, kind: 'radio', group: 'zoom', checked: true },
    { id: 'view.zoom.out', label: '缩小', parent: 'menu.view', order: 50, kind: 'radio', group: 'zoom', checked: false },

    { id: 'menu.format', label: '格式', parent: null, order: 40, kind: 'submenu' },
    { id: 'fmt.light', label: '浅色模式', parent: 'menu.format', order: 10, kind: 'radio', group: 'theme', checked: true },
    { id: 'fmt.dark', label: '深色模式', parent: 'menu.format', order: 20, kind: 'radio', group: 'theme', checked: false },
    { id: 'fmt.sepia', label: '护眼模式', parent: 'menu.format', order: 30, kind: 'radio', group: 'theme', checked: false },

    ...(overrides.extra || []),
  ];
}

function actionsFor(docId) {
  // Handlers mutate plain state; checks inject their own spies when they need
  // to assert invocation exactly.
  return [
    { id: 'file.new', label: '新建…', run: (s) => { s.edits += 1; s.dirty = true; return { doc: docId, did: 'new' }; } },
    { id: 'file.open', label: '打开…', run: (s) => { s.edits += 1; return { doc: docId, did: 'open' }; } },
    {
      id: 'file.save', label: '保存',
      enabled: (s) => !!s.dirty,
      run: (s) => { s.dirty = false; s.saveCount += 1; s.lastSavedAt = Date.now(); return { doc: docId, saved: true, saveCount: s.saveCount }; },
    },
    { id: 'file.saveas', label: '另存为…', run: (s) => { s.edits += 1; return { doc: docId, did: 'save-as' }; } },
    { id: 'file.close', label: '关闭文档', run: (s) => ({ doc: docId, did: 'close' }) },
    {
      id: 'edit.undo', label: '撤销',
      enabled: (s) => s.undoCount > 0,
      run: (s) => { s.undoCount = Math.max(0, s.undoCount - 1); s.redoCount += 1; s.edits += 1; return { undo: s.undoCount }; },
    },
    {
      id: 'edit.redo', label: '重做',
      enabled: (s) => s.redoCount > 0,
      run: (s) => { s.redoCount = Math.max(0, s.redoCount - 1); s.undoCount += 1; s.edits += 1; return { redo: s.redoCount }; },
    },
    {
      id: 'edit.cut', label: '剪切',
      enabled: (s) => !!s.hasSelection,
      run: (s) => { s.clipboard = 'cut'; s.hasSelection = false; s.dirty = true; return { cut: true }; },
    },
    {
      id: 'edit.copy', label: '复制',
      enabled: (s) => !!s.hasSelection,
      run: (s) => { s.clipboard = 'copy'; return { copied: true }; },
    },
    {
      id: 'edit.paste', label: '粘贴',
      enabled: (s) => !!s.clipboard,
      run: (s) => { s.edits += 1; s.dirty = true; return { pasted: s.clipboard }; },
    },
    { id: 'view.wordwrap', label: '自动换行', run: (s) => { s.wrap = !s.wrap; return { wrap: s.wrap }; } },
    { id: 'view.zoom.in', label: '放大', run: (s) => { s.zoom = Math.min(200, s.zoom + 20); return { zoom: s.zoom }; } },
    { id: 'view.zoom.fit', label: '适应窗口', run: (s) => { s.zoom = 100; return { zoom: s.zoom }; } },
    { id: 'view.zoom.out', label: '缩小', run: (s) => { s.zoom = Math.max(40, s.zoom - 20); return { zoom: s.zoom }; } },
    { id: 'fmt.light', label: '浅色模式', run: (s) => { s.theme = 'light'; return { theme: s.theme }; } },
    { id: 'fmt.dark', label: '深色模式', run: (s) => { s.theme = 'dark'; return { theme: s.theme }; } },
    { id: 'fmt.sepia', label: '护眼模式', run: (s) => { s.theme = 'sepia'; return { theme: s.theme }; } },
  ];
}

export function createDemoWorkspace() {
  const workspace = new Workspace();

  const d1State = {
    text: '第一章 菜单同步\n\n这里是文档 d1 的正文。菜单项通过稳定动作 ID 绑定。',
    dirty: true,
    wrap: true,
    zoom: 100,
    theme: 'light',
    undoCount: 2,
    redoCount: 0,
    hasSelection: true,
    clipboard: '示例文本',
    saveCount: 0,
    lastSavedAt: null,
    edits: 0,
  };

  const d2State = {
    text: '笔记 d2\n\n切换活动文档后，旧菜单的迟到点击必须被拒绝。',
    dirty: false,
    wrap: false,
    zoom: 80,
    theme: 'dark',
    undoCount: 0,
    redoCount: 0,
    hasSelection: false,
    clipboard: null,
    saveCount: 0,
    lastSavedAt: null,
    edits: 0,
  };

  // d2's initial checked marks match its state (zoom=80 -> out, theme=dark).
  const d2Items = fileMenuItems().map((it) => {
    if (it.id === 'view.wordwrap') return { ...it, checked: false };
    if (it.id === 'view.zoom.out') return { ...it, checked: true };
    if (it.id === 'view.zoom.fit') return { ...it, checked: false };
    if (it.id === 'fmt.dark') return { ...it, checked: true };
    if (it.id === 'fmt.light') return { ...it, checked: false };
    return it;
  });

  workspace.add(new Document({
    id: 'd1',
    title: '草稿.md',
    state: d1State,
    actions: actionsFor('d1'),
    menuItems: fileMenuItems(),
  }));
  workspace.add(new Document({
    id: 'd2',
    title: '笔记.md',
    state: d2State,
    actions: actionsFor('d2'),
    menuItems: d2Items,
  }));
  return workspace;
}

// ---- scenario operation builders (return packets via a MenuSource) --------

/** Counterexample shape: swap the first two siblings of a parent. */
export function reorderFirstTwo(source, { bindingEpoch } = {}) {
  const siblings = source.items
    .filter((i) => (i.parent ?? null) === 'menu.file' && i.kind !== 'separator')
    .sort((a, b) => a.order - b.order);
  const [first, second] = siblings;
  const all = source.items
    .filter((i) => (i.parent ?? null) === 'menu.file')
    .sort((a, b) => a.order - b.order)
    .map((i) => i.id);
  const reordered = [...all];
  const ia = reordered.indexOf(first.id);
  const ib = reordered.indexOf(second.id);
  [reordered[ia], reordered[ib]] = [reordered[ib], reordered[ia]];
  return source.reorderSiblings('menu.file', reordered, {
    bindingEpoch,
    note: `重排：${first.id} 与 ${second.id} 交换位置`,
  });
}

/** "Delete an action while the menu is open": remove file.saveas. */
export function deleteSaveAs(source, { bindingEpoch } = {}) {
  return source.removeItem('file.saveas', { bindingEpoch, note: '打开期间删除动作 file.saveas' });
}

/**
 * Legitimate atomic radio-group batch reorg: add a new zoom option and move
 * the single check to it in ONE batch. Every intermediate draft is private;
 * the committed result has exactly one checked option in group `zoom`.
 */
export function atomicZoomReorg(source, { bindingEpoch } = {}) {
  const ops = [
    {
      op: 'add',
      item: {
        id: 'view.zoom.150', label: '150%', parent: 'menu.view', order: 25,
        kind: 'radio', group: 'zoom', checked: false,
      },
    },
    { op: 'update', id: 'view.zoom.in', patch: { checked: false } },
    { op: 'update', id: 'view.zoom.fit', patch: { checked: false } },
    { op: 'update', id: 'view.zoom.out', patch: { checked: false } },
    { op: 'update', id: 'view.zoom.150', patch: { checked: true } },
  ];
  return source.batch(ops, { bindingEpoch, note: '原子批量改组 zoom 单选组（新增 150% 并接管勾选）' });
}

/**
 * Invalid batch that would leave group `zoom` with TWO checked options if
 * applied naively op-by-op. The atomic reducer must reject the whole packet.
 */
export function doubleCheckBatch() {
  return {
    ops: [
      { op: 'update', id: 'view.zoom.fit', patch: { checked: true } },
      { op: 'update', id: 'view.zoom.in', patch: { checked: true } },
    ],
  };
}

/** Availability patch toggling one action's enabled flag. */
export function setActionEnabled(source, actionId, enabled, { bindingEpoch } = {}) {
  return source.availability([{ id: actionId, enabled }], { bindingEpoch });
}

/**
 * After a check/radio click mutates document state, derive the checked-flag
 * updates needed in the menu tree and emit them as one atomic batch delta.
 * Returns null when the tree already matches state.
 */
export function syncCheckedFromState(doc, { bindingEpoch } = {}) {
  const s = doc.state;
  const desired = new Map();
  desired.set('view.wordwrap', !!s.wrap);
  desired.set('view.zoom.in', s.zoom === 120);
  desired.set('view.zoom.fit', s.zoom === 100);
  desired.set('view.zoom.out', s.zoom === 80);
  desired.set('view.zoom.150', s.zoom === 150);
  desired.set('fmt.light', s.theme === 'light');
  desired.set('fmt.dark', s.theme === 'dark');
  desired.set('fmt.sepia', s.theme === 'sepia');
  const ops = [];
  for (const [id, checked] of desired) {
    const it = doc.menu.items.find((i) => i.id === id);
    if (it && it.checked !== checked) ops.push({ op: 'update', id, patch: { checked } });
  }
  if (ops.length === 0) return null;
  return doc.menu.batch(ops, { bindingEpoch, note: '点击后同步勾选状态（原子批次）' });
}
