// document-model.js —— 文档界面侧的权威菜单模型。
// 文档页 document.html、test/checks.mjs、test/e2e.mjs、test/scenario-sim.mjs
// 共用同一份无 DOM 依赖的真实实现。
//
// 职责：
//  - 为每个活动文档维护稳定 ID 的菜单树（标签/父项/顺序/勾选组/可用状态）；
//  - 每次结构变更生成带 baseVersion 的 delta，整批 ops 一个事务原子提交，
//    单选组在每个已发布版本恰好一个勾选；
//  - enabled 变更走 availability 实时通道；
//  - handleClick 是点击的最终复验入口：文档切换 / 会话过期 / 动作删除 / 禁用
//    都在这里按“当前状态 + 稳定 ID”再次拒绝。

import { validateTree } from './menu-sync.js';

let seq = 0;
function fid(prefix) {
  seq += 1;
  return `${prefix}_${Date.now().toString(36)}_${seq}_${Math.random().toString(36).slice(2, 6)}`;
}

function item(id, label, opts = {}) {
  return {
    id,
    label,
    kind: opts.kind ?? 'item', // item | separator | submenu
    parent: opts.parent ?? '',
    order: opts.order ?? 0,
    checkGroup: opts.checkGroup ?? '',
    radio: opts.radio === true,
    checked: opts.checked === true,
    enabled: opts.enabled !== false,
    shortcut: opts.shortcut ?? '',
  };
}

// 两个文档各有一份不同的菜单结构；跨文档复用的 ID（file.save 等）由 docId 隔离。
const INITIAL_DOCS = [
  {
    id: 'doc-a',
    title: '季度报告.md',
    kind: 'markdown',
    text: '# 季度报告\n\n本季度完成菜单同步模拟器的设计与实现。\n',
    items: [
      item('menu.file', '文件', { kind: 'submenu', order: 0 }),
      item('menu.edit', '编辑', { kind: 'submenu', order: 1 }),
      item('menu.view', '视图', { kind: 'submenu', order: 2 }),
      item('menu.help', '帮助', { kind: 'submenu', order: 3 }),

      item('file.new', '新建文档', { parent: 'menu.file', order: 0, shortcut: '⌘N' }),
      item('file.open', '打开…', { parent: 'menu.file', order: 1, shortcut: '⌘O' }),
      item('file.save', '保存', { parent: 'menu.file', order: 2, shortcut: '⌘S' }),
      item('sep.file.1', '', { kind: 'separator', parent: 'menu.file', order: 3 }),
      item('file.recent', '最近打开', { kind: 'submenu', parent: 'menu.file', order: 4 }),
      item('recent.doc1', '季度报告.md', { parent: 'file.recent', order: 0 }),
      item('recent.doc2', '产品方案.docx', { parent: 'file.recent', order: 1 }),
      item('recent.doc3', '会议纪要.txt', { parent: 'file.recent', order: 2 }),
      item('sep.file.2', '', { kind: 'separator', parent: 'menu.file', order: 5 }),
      item('file.close', '关闭文档', { parent: 'menu.file', order: 6, shortcut: '⌘W' }),

      item('edit.undo', '撤销', { parent: 'menu.edit', order: 0, shortcut: '⌘Z', enabled: true }),
      item('edit.redo', '重做', { parent: 'menu.edit', order: 1, shortcut: '⇧⌘Z', enabled: false }),
      item('sep.edit.1', '', { kind: 'separator', parent: 'menu.edit', order: 2 }),
      item('edit.cut', '剪切', { parent: 'menu.edit', order: 3, shortcut: '⌘X' }),
      item('edit.copy', '复制', { parent: 'menu.edit', order: 4, shortcut: '⌘C' }),
      item('edit.paste', '粘贴', { parent: 'menu.edit', order: 5, shortcut: '⌘V' }),
      item('sep.edit.2', '', { kind: 'separator', parent: 'menu.edit', order: 6 }),
      item('edit.select-all', '全选', { parent: 'menu.edit', order: 7, shortcut: '⌘A' }),

      item('view.mode.edit', '编辑模式', { parent: 'menu.view', order: 0, checkGroup: 'view.mode', radio: true, checked: true }),
      item('view.mode.preview', '预览模式', { parent: 'menu.view', order: 1, checkGroup: 'view.mode', radio: true, checked: false }),
      item('sep.view.1', '', { kind: 'separator', parent: 'menu.view', order: 2 }),
      item('view.zoom-in', '放大', { parent: 'menu.view', order: 3, shortcut: '⌘+' }),
      item('view.zoom-out', '缩小', { parent: 'menu.view', order: 4, shortcut: '⌘−' }),
      item('view.zoom-reset', '实际大小', { parent: 'menu.view', order: 5, shortcut: '⌘0' }),
      item('sep.view.2', '', { kind: 'separator', parent: 'menu.view', order: 6 }),
      item('view.sidebar', '显示侧边栏', { parent: 'menu.view', order: 7, checkGroup: 'view.checks', radio: false, checked: true }),

      item('help.about', '关于 MenuSim', { parent: 'menu.help', order: 0 }),
    ],
  },
  {
    id: 'doc-b',
    title: '随手记.txt',
    kind: 'text',
    text: '买咖啡\n记得回复评审意见\n',
    items: [
      item('menu.file', '文件', { kind: 'submenu', order: 0 }),
      item('menu.note', '笔记', { kind: 'submenu', order: 1 }),
      item('menu.help', '帮助', { kind: 'submenu', order: 2 }),

      item('file.new', '新建笔记', { parent: 'menu.file', order: 0, shortcut: '⌘N' }),
      item('file.save', '保存', { parent: 'menu.file', order: 1, shortcut: '⌘S' }),
      item('sep.file.1', '', { kind: 'separator', parent: 'menu.file', order: 2 }),
      item('file.close', '关闭', { parent: 'menu.file', order: 3, shortcut: '⌘W' }),

      item('note.mode.write', '书写模式', { parent: 'menu.note', order: 0, checkGroup: 'note.mode', radio: true, checked: true }),
      item('note.mode.read', '阅读模式', { parent: 'menu.note', order: 1, checkGroup: 'note.mode', radio: true, checked: false }),
      item('sep.note.1', '', { kind: 'separator', parent: 'menu.note', order: 2 }),
      item('note.clear', '清空笔记', { parent: 'menu.note', order: 3 }),
      item('note.wordcount', '字数统计', { parent: 'menu.note', order: 4 }),

      item('help.about', '关于 MenuSim', { parent: 'menu.help', order: 0 }),
    ],
  },
];

/**
 * 点击复验纯函数：文档侧当前状态是最终权威。
 * @param {{activeDocId:string, menuSession:{openId:string}|null, docs:Map<string,any>}} state
 * @param {{docId?:string, openId?:string, actionId?:string}} click
 */
export function validateClickState(state, click) {
  const { activeDocId, menuSession, docs } = state;
  const c = click ?? {};
  if (!c.docId || c.docId !== activeDocId) {
    return {
      ok: false, reason: 'doc_mismatch',
      message: `点击来自文档 ${c.docId ?? '?'}，当前活动文档是 ${activeDocId}（旧菜单迟到点击不得作用到新文档）`,
    };
  }
  if (menuSession && c.openId && c.openId !== menuSession.openId) {
    return {
      ok: false, reason: 'session_stale',
      message: `菜单会话 ${c.openId} 已过期，当前会话为 ${menuSession.openId}`,
    };
  }
  const doc = docs.get(c.docId);
  if (!doc) {
    return { ok: false, reason: 'doc_mismatch', message: `文档 ${c.docId} 不存在` };
  }
  const act = doc.menu.get(c.actionId);
  if (!act) {
    return {
      ok: false, reason: 'action_removed',
      message: `动作 ${c.actionId} 已不存在于文档当前菜单（可能在菜单打开期间被删除）`,
    };
  }
  if (!act.enabled) {
    return { ok: false, reason: 'action_disabled', message: `动作 ${c.actionId} 当前为可用状态=否，文档再次拒绝` };
  }
  return { ok: true, reason: 'ok', message: `文档当前状态接受 ${c.actionId}` };
}

export function createDocumentModel(opts = {}) {
  const emit = opts.emit ?? (() => {});
  const now = opts.now ?? (() => Date.now());

  /** @type {Map<string, any>} */
  const docs = new Map();
  let activeDocId = 'doc-a';
  /** @type {{openId:string,docId:string,version:number}|null} */
  let menuSession = null;

  function buildDoc(spec) {
    const menu = new Map(spec.items.map((it) => [it.id, { ...it }]));
    const errors = validateTree(menu);
    if (errors.length) throw new Error(`种子菜单不变量失败 ${spec.id}: ${errors.join('; ')}`);
    return {
      id: spec.id,
      title: spec.title,
      kind: spec.kind,
      text: spec.text ?? '',
      history: [{ label: '初始内容', text: spec.text ?? '' }],
      redo: [],
      mode: spec.id === 'doc-b' ? 'write' : 'edit',
      zoom: 100,
      sidebar: true,
      clipboard: '',
      counters: { save: 0, new: 0, open: 0, close: 0, clear: 0, actions: 0 },
      status: '就绪',
      menu,
      version: 1, // 每个文档的首个已发布结构版本是 v1（快照）
      deleted: [], // 被删除动作的归档，供“恢复动作”
      lastSavedAt: null,
    };
  }

  function send(frame) {
    if (!frame.id) frame.id = fid(frame.type ?? 'f');
    if (!frame.ts) frame.ts = now();
    emit(frame);
    return frame;
  }

  function reset() {
    docs.clear();
    for (const spec of INITIAL_DOCS) docs.set(spec.id, buildDoc(spec));
    activeDocId = 'doc-a';
    menuSession = null;
    publishSnapshot('doc-a');
    emitMetrics();
  }

  function getDoc(docId = activeDocId) {
    return docs.get(docId);
  }

  function activeDoc() {
    return docs.get(activeDocId);
  }

  function getActiveDocId() {
    return activeDocId;
  }

  function getMenuSession() {
    return menuSession ? { ...menuSession } : null;
  }

  function setMenuSession(session) {
    menuSession = session ? { ...session } : null;
  }

  function clearMenuSession(openId) {
    if (menuSession && (!openId || menuSession.openId === openId)) menuSession = null;
  }

  /** 发布某文档的完整结构快照（恢复 / 切换文档 / 初始）。 */
  function publishSnapshot(docId) {
    const doc = docs.get(docId);
    if (!doc) return null;
    return send({
      type: 'snapshot',
      from: 'document',
      to: 'menu',
      docId,
      version: doc.version,
      items: [...doc.menu.values()].map((it) => ({ ...it })),
    });
  }

  function switchDoc(docId) {
    if (!docs.has(docId)) return null;
    if (docId === activeDocId) return publishSnapshot(docId);
    activeDocId = docId;
    menuSession = null; // 切换活动文档后旧菜单会话不再被信任
    const snap = publishSnapshot(docId);
    emitMetrics();
    return snap;
  }

  /**
   * 版本化结构事务：在草稿 Map 上修改，校验单选不变量后一次性生成 ops 并
   * 提交、发布带 baseVersion 的 delta。fn 抛错或不变量失败则不产生任何发布。
   */
  function transact(docId, label, fn) {
    const doc = docs.get(docId);
    if (!doc) throw new Error(`未知文档 ${docId}`);
    const baseVersion = doc.version;
    // before 是用于 diff 的不可变快照；draft 是独立克隆，fn 对 draft 的原地修改
    // 绝不能别名到 before，否则 JSON  diff 会漏掉 upsert ops。
    const before = new Map();
    for (const [id, it] of doc.menu) before.set(id, { ...it });
    const draft = new Map();
    for (const [id, it] of before) draft.set(id, { ...it });
    fn({ doc, draft });

    const errors = validateTree(draft);
    if (errors.length) {
      const err = new Error(`结构事务被拒绝（不变量）: ${errors.join('; ')}`);
      err.errors = errors;
      throw err;
    }

    const ops = [];
    for (const [id, next] of draft) {
      const old = before.get(id);
      if (!old || JSON.stringify(old) !== JSON.stringify(next)) {
        ops.push({ op: 'upsert', item: { ...next } });
      }
    }
    for (const id of before.keys()) {
      if (!draft.has(id)) ops.push({ op: 'remove', id });
    }

    doc.menu = draft;
    doc.version = baseVersion + 1;
    const delta = send({
      type: 'delta',
      from: 'document',
      to: 'menu',
      docId,
      version: doc.version,
      baseVersion,
      ops,
      label: label ?? '',
    });
    return delta;
  }

  /** 实时可用状态补丁（不推进结构版本）。 */
  function setEnabled(docId, actionId, enabled) {
    const doc = docs.get(docId);
    const it = doc?.menu.get(actionId);
    if (!it) return null;
    it.enabled = enabled === true;
    return send({
      type: 'availability',
      from: 'document',
      to: 'menu',
      docId,
      updates: [{ id: actionId, enabled: it.enabled }],
    });
  }

  function emitAvailabilityFor(doc, ids) {
    const updates = ids
      .map((id) => doc.menu.get(id))
      .filter(Boolean)
      .map((it) => ({ id: it.id, enabled: it.enabled }));
    if (updates.length) {
      send({ type: 'availability', from: 'document', to: 'menu', docId: doc.id, updates });
    }
  }

  // ---- 结构操作（文档界面控件 / 控制台剧本共用）----

  function deleteAction(docId, actionId) {
    const doc = docs.get(docId);
    const it = doc?.menu.get(actionId);
    if (!it) return null;
    doc.deleted.push({ item: { ...it }, at: now() });
    return transact(docId, `删除动作 ${it.label || actionId}`, ({ draft }) => {
      draft.delete(actionId);
    });
  }

  function restoreAction(docId, actionId) {
    const doc = docs.get(docId);
    if (!doc) return null;
    const idx = doc.deleted.findIndex((d) => d.item.id === actionId);
    if (idx < 0) return null;
    const archived = doc.deleted[idx].item;
    doc.deleted.splice(idx, 1);
    return transact(docId, `恢复动作 ${archived.label || actionId}`, ({ draft }) => {
      draft.set(actionId, { ...archived, enabled: true });
    });
  }

  function moveAction(docId, actionId, dir) {
    const doc = docs.get(docId);
    const it = doc?.menu.get(actionId);
    if (!it) return null;
    return transact(docId, `移动 ${it.label || actionId}`, ({ draft }) => {
      const siblings = [...draft.values()]
        .filter((x) => (x.parent || '') === (it.parent || ''))
        .sort((a, b) => (a.order ?? 0) - (b.order ?? 0) || String(a.id).localeCompare(String(b.id)));
      const i = siblings.findIndex((x) => x.id === actionId);
      const j = i + (dir > 0 ? 1 : -1);
      if (i < 0 || j < 0 || j >= siblings.length) return;
      [siblings[i], siblings[j]] = [siblings[j], siblings[i]];
      siblings.forEach((x, order) => { draft.get(x.id).order = order; });
    });
  }

  function renameAction(docId, actionId, label) {
    return transact(docId, `重命名 ${actionId}`, ({ draft }) => {
      const it = draft.get(actionId);
      if (it) it.label = String(label ?? '');
    });
  }

  function switchRadio(docId, group, actionId) {
    const doc = docs.get(docId);
    if (!doc || !doc.menu.has(actionId)) return null;
    return transact(docId, `单选组 ${group} 切换到 ${actionId}`, ({ draft }) => {
      for (const it of draft.values()) {
        if (it.checkGroup === group && it.radio) it.checked = it.id === actionId;
      }
      if (group === 'view.mode') doc.mode = actionId === 'view.mode.preview' ? 'preview' : 'edit';
      if (group === 'note.mode') doc.mode = actionId === 'note.mode.read' ? 'read' : 'write';
    });
  }

  function toggleCheck(docId, actionId) {
    const doc = docs.get(docId);
    const it = doc?.menu.get(actionId);
    if (!it) return null;
    if (it.radio && it.checkGroup) return switchRadio(docId, it.checkGroup, actionId);
    return transact(docId, `勾选切换 ${it.label || actionId}`, ({ draft }) => {
      const cur = draft.get(actionId);
      cur.checked = !cur.checked;
      if (actionId === 'view.sidebar') doc.sidebar = cur.checked;
    });
  }

  function addAction(docId, spec) {
    const doc = docs.get(docId);
    if (!doc || !spec?.id) return null;
    if (doc.menu.has(spec.id)) return null;
    return transact(docId, `新增动作 ${spec.id}`, ({ draft }) => {
      const siblings = [...draft.values()].filter((x) => (x.parent || '') === (spec.parent || ''));
      const order = siblings.reduce((m, x) => Math.max(m, x.order ?? 0), -1) + 1;
      draft.set(spec.id, item(spec.id, spec.label || spec.id, {
        kind: spec.kind ?? 'item', parent: spec.parent ?? '', order: spec.order ?? order,
        shortcut: spec.shortcut ?? '',
      }));
    });
  }

  /** 模拟一次文档编辑：产生撤销历史，实时刷新 撤销/重做 可用状态。 */
  function simulateEdit(docId) {
    const doc = docs.get(docId);
    if (!doc) return null;
    doc.history.push({ label: `编辑 #${doc.history.length}`, text: doc.text });
    doc.redo = [];
    doc.text += `\n编辑于 ${new Date(now()).toLocaleTimeString()}（模拟输入）`;
    const undo = doc.menu.get('edit.undo');
    const redo = doc.menu.get('edit.redo');
    if (undo) undo.enabled = true;
    if (redo) redo.enabled = false;
    emitAvailabilityFor(doc, ['edit.undo', 'edit.redo']);
    emitMetrics();
    return doc.status = `已模拟编辑，历史 ${doc.history.length} 步`;
  }

  // ---- 点击复验（文档当前状态是最终权威）----

  /**
   * 纯判定：不执行副作用。返回 {ok, reason, message}。
   */
  function validateClick(click) {
    const c = click ?? {};
    if (!c.docId || c.docId !== activeDocId) {
      return {
        ok: false, reason: 'doc_mismatch',
        message: `点击来自文档 ${c.docId ?? '?'}，当前活动文档是 ${activeDocId}（旧菜单迟到点击不得作用到新文档）`,
      };
    }
    if (menuSession && c.openId && c.openId !== menuSession.openId) {
      return {
        ok: false, reason: 'session_stale',
        message: `菜单会话 ${c.openId} 已过期，当前会话为 ${menuSession.openId}`,
      };
    }
    const doc = docs.get(c.docId);
    if (!doc) {
      return { ok: false, reason: 'doc_mismatch', message: `文档 ${c.docId} 不存在` };
    }
    const act = doc.menu.get(c.actionId);
    if (!act) {
      return {
        ok: false, reason: 'action_removed',
        message: `动作 ${c.actionId} 已不存在于文档当前菜单（可能在菜单打开期间被删除）`,
      };
    }
    if (!act.enabled) {
      return { ok: false, reason: 'action_disabled', message: `动作 ${c.actionId} 当前为可用状态=否，文档再次拒绝` };
    }
    return { ok: true, reason: 'ok', message: `文档当前状态接受 ${c.actionId}` };
  }

  /** 执行已通过复验的动作，返回人类可读结果摘要。 */
  function perform(doc, act) {
    const id = act.id;
    doc.counters.actions += 1;
    switch (id) {
      case 'file.new':
        doc.counters.new += 1; doc.status = '已新建文档（模拟器内计数）'; break;
      case 'file.open':
        doc.counters.open += 1; doc.status = '已打开文件选择（模拟）'; break;
      case 'file.save':
        doc.counters.save += 1; doc.lastSavedAt = now(); doc.status = `已保存 ${doc.title}（第 ${doc.counters.save} 次）`; break;
      case 'file.close':
        doc.counters.close += 1; doc.status = '已关闭当前文档（模拟，活动文档不自动切换）'; break;
      case 'edit.undo': {
        if (doc.history.length > 1) {
          const cur = doc.history.pop();
          doc.redo.push(cur);
          const prev = doc.history[doc.history.length - 1];
          if (prev) doc.text = prev.text;
        }
        const undo = doc.menu.get('edit.undo');
        const redo = doc.menu.get('edit.redo');
        if (undo) undo.enabled = doc.history.length > 1;
        if (redo) redo.enabled = doc.redo.length > 0;
        emitAvailabilityFor(doc, ['edit.undo', 'edit.redo']);
        doc.status = '已撤销一步';
        break;
      }
      case 'edit.redo': {
        const entry = doc.redo.pop();
        if (entry) doc.history.push(entry);
        const undo = doc.menu.get('edit.undo');
        const redo = doc.menu.get('edit.redo');
        if (undo) undo.enabled = doc.history.length > 1;
        if (redo) redo.enabled = doc.redo.length > 0;
        emitAvailabilityFor(doc, ['edit.undo', 'edit.redo']);
        doc.status = '已重做一步';
        break;
      }
      case 'edit.cut':
        doc.clipboard = '（模拟剪切的选区文本）'; doc.status = '已剪切（模拟剪贴板）'; break;
      case 'edit.copy':
        doc.clipboard = '（模拟复制的选区文本）'; doc.status = '已复制（模拟剪贴板）'; break;
      case 'edit.paste':
        doc.text += `\n${doc.clipboard || '（模拟粘贴内容）'}`; doc.status = '已粘贴'; break;
      case 'edit.select-all':
        doc.status = `已全选 ${doc.text.length} 个字符`; break;
      case 'view.mode.edit':
      case 'view.mode.preview':
        switchRadio(doc.id, 'view.mode', id); doc.status = `视图模式切换为 ${act.label}`; break;
      case 'note.mode.write':
      case 'note.mode.read':
        switchRadio(doc.id, 'note.mode', id); doc.status = `笔记模式切换为 ${act.label}`; break;
      case 'view.zoom-in':
        doc.zoom = Math.min(200, doc.zoom + 10); doc.status = `缩放 ${doc.zoom}%`; break;
      case 'view.zoom-out':
        doc.zoom = Math.max(50, doc.zoom - 10); doc.status = `缩放 ${doc.zoom}%`; break;
      case 'view.zoom-reset':
        doc.zoom = 100; doc.status = '缩放已重置为 100%'; break;
      case 'view.sidebar':
        toggleCheck(doc.id, 'view.sidebar'); doc.status = doc.sidebar ? '侧边栏已显示' : '侧边栏已隐藏'; break;
      case 'note.clear':
        doc.counters.clear += 1; doc.text = ''; doc.history = [{ label: '清空', text: '' }]; doc.redo = [];
        setEnabled(doc.id, 'note.clear', true); doc.status = '笔记已清空'; break;
      case 'note.wordcount':
        doc.status = `字数统计：${doc.text.replace(/\s/g, '').length} 个非空白字符`; break;
      case 'help.about':
        doc.status = 'MenuSim 双面菜单同步模拟器 v1.0（本地运行）'; break;
      default:
        if (id.startsWith('recent.')) { doc.status = `打开最近文档：${act.label}`; break; }
        doc.status = `已执行动作 ${act.label || id}`;
    }
    return doc.status;
  }

  /** 处理入站 click 帧：复验 → 执行 → 返回 click-result（调用方负责回发）。 */
  function handleClick(click) {
    const verdict = validateClickState({ activeDocId, menuSession, docs }, click);
    const result = {
      id: fid('cr'),
      type: 'click-result',
      from: 'document',
      to: 'menu',
      ts: now(),
      clickId: click?.id ?? null,
      docId: click?.docId ?? null,
      openId: click?.openId ?? null,
      actionId: click?.actionId ?? null,
      ok: verdict.ok,
      reason: verdict.reason,
      message: verdict.message,
    };
    if (verdict.ok) {
      const doc = docs.get(click.docId);
      const act = doc.menu.get(click.actionId);
      try {
        result.executed = perform(doc, act);
      } catch (err) {
        result.ok = false;
        result.reason = 'execution-error';
        result.message = String(err?.message ?? err);
      }
      emitMetrics();
    }
    return result;
  }

  function metricsFrame() {
    return send({
      type: 'doc-metrics',
      from: 'document',
      to: 'control',
      activeDocId,
      ts: now(),
      docs: [...docs.values()].map((d) => ({
        id: d.id,
        title: d.title,
        version: d.version,
        saves: d.counters.save,
        actions: d.counters.actions,
        new: d.counters.new,
        close: d.counters.close,
        clear: d.counters.clear,
        canUndo: d.menu.get('edit.undo')?.enabled ?? false,
        canRedo: d.menu.get('edit.redo')?.enabled ?? false,
        mode: d.mode,
        zoom: d.zoom,
        sidebar: d.sidebar,
        textLength: d.text.length,
        menuSize: d.menu.size,
      })),
    });
  }

  function emitMetrics() {
    return metricsFrame();
  }

  // 初始播种（不经过 reset 的发布，供构造后按需调用；构造时自动 reset 一次）。
  reset();

  return {
    // 状态
    reset,
    getDoc,
    activeDoc,
    getActiveDocId,
    docs: () => docs,
    getMenuSession,
    setMenuSession,
    clearMenuSession,
    // 发布
    publishSnapshot,
    emitMetrics,
    // 结构 / 可用操作
    transact,
    setEnabled,
    deleteAction,
    restoreAction,
    moveAction,
    renameAction,
    switchRadio,
    toggleCheck,
    addAction,
    simulateEdit,
    switchDoc,
    // 点击
    validateClick,
    handleClick,
    perform,
  };
}

/** 解析材料里的抽象点击串 "old:d1/save" → {docId:'d1', actionId:'save'}。 */
export function parseAbstractClick(s) {
  const m = String(s).match(/^(?:old:)?([^/]+)\/(.+)$/);
  if (!m) return { docId: String(s), actionId: '' };
  return { docId: m[1], actionId: m[2] };
}
