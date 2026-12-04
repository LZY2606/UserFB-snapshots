// menu-tree.mjs — the menu tree model, atomic delta reducer and invariants.
//
// Hard rules enforced here:
//  * every item has a stable, unique string id; rendering and clicks bind ids,
//    never array positions;
//  * a delta's ops are applied to a private draft and the radio invariant is
//    validated on the WHOLE result before the caller commits — a batch can
//    therefore never publish a state with zero or two checks in one group.

import { clone } from './protocol.mjs';

export const ITEM_KIND = {
  ACTION: 'action',     // runnable command
  SUBMENU: 'submenu',   // has children
  SEPARATOR: 'separator',
  CHECK: 'check',       // independent checkable toggle
  RADIO: 'radio',       // member of a mutually-exclusive group (item.group)
};

export function normalizeItem(raw) {
  if (!raw || typeof raw !== 'object') throw new Error('menu item must be an object');
  const id = raw.id;
  if (typeof id !== 'string' || id.length === 0) {
    throw new Error(`menu item missing stable string id: ${JSON.stringify(raw).slice(0, 80)}`);
  }
  const kind = raw.kind || ITEM_KIND.ACTION;
  if (!Object.values(ITEM_KIND).includes(kind)) {
    throw new Error(`item ${id}: unknown kind ${kind}`);
  }
  return {
    id,
    label: typeof raw.label === 'string' && raw.label.length > 0 ? raw.label : id,
    parent: raw.parent == null ? null : String(raw.parent),
    order: Number.isFinite(raw.order) ? raw.order : 0,
    kind,
    group: raw.group == null ? null : String(raw.group),
    checked: !!raw.checked,
    enabled: raw.enabled !== false,
    shortcut: raw.shortcut || null,
    hint: raw.hint || null,
  };
}

export function normalizeItems(items) {
  if (!Array.isArray(items)) throw new Error('menu items must be an array');
  const seen = new Set();
  const out = items.map((it, i) => {
    const n = normalizeItem(it);
    if (seen.has(n.id)) throw new Error(`duplicate stable menu item id: ${n.id}`);
    seen.add(n.id);
    if (!Number.isFinite(it.order)) n.order = i * 10;
    return n;
  });
  return out;
}

export function byOrder(a, b) {
  return (a.order - b.order) || (a.id < b.id ? -1 : a.id > b.id ? 1 : 0);
}

export function indexById(items) {
  const m = new Map();
  for (const it of items) m.set(it.id, it);
  return m;
}

export function childrenOf(items, parentId) {
  // Every item (actions, submenus, separators, radio options) belongs to the
  // parent named by its `parent` field; top-level items use parent === null.
  return items
    .filter((it) => (it.parent ?? null) === (parentId ?? null))
    .sort(byOrder);
}

// radioGroups returns group -> checked item ids among radio members.
export function radioGroups(items) {
  const groups = new Map();
  for (const it of items) {
    if (it.group == null) continue;
    if (!groups.has(it.group)) groups.set(it.group, []);
    groups.get(it.group).push(it);
  }
  return groups;
}

// checkRadioInvariant: every non-empty radio group has exactly one checked
// option. Returns { ok, violations:[{group, checkedIds, memberIds}] }.
export function checkRadioInvariant(items) {
  const violations = [];
  for (const [group, members] of radioGroups(items)) {
    const checkedIds = members.filter((m) => m.checked).map((m) => m.id);
    if (checkedIds.length !== 1) {
      violations.push({
        group,
        checkedIds,
        memberIds: members.map((m) => m.id),
      });
    }
  }
  return { ok: violations.length === 0, violations };
}

export class RadioInvariantError extends Error {
  constructor(violations) {
    super(`RADIO_INVARIANT_VIOLATION ${JSON.stringify(violations)}`);
    this.code = 'RADIO_INVARIANT_VIOLATION';
    this.violations = violations;
  }
}

function patchItem(current, patch) {
  if (patch.label !== undefined) {
    if (typeof patch.label !== 'string' || !patch.label) throw new Error('label must be non-empty string');
    current.label = patch.label;
  }
  if (patch.parent !== undefined) current.parent = patch.parent == null ? null : String(patch.parent);
  if (patch.order !== undefined) current.order = Number(patch.order) || 0;
  if (patch.kind !== undefined) {
    if (!Object.values(ITEM_KIND).includes(patch.kind)) throw new Error(`unknown kind ${patch.kind}`);
    current.kind = patch.kind;
  }
  if (patch.group !== undefined) current.group = patch.group == null ? null : String(patch.group);
  if (patch.checked !== undefined) current.checked = !!patch.checked;
  if (patch.enabled !== undefined) current.enabled = !!patch.enabled;
  if (patch.shortcut !== undefined) current.shortcut = patch.shortcut || null;
  if (patch.hint !== undefined) current.hint = patch.hint || null;
}

/**
 * Apply structure ops to a draft copy and return the new ordered item array.
 * The input array is never mutated. Throws (without touching the caller's
 * state) when an op is invalid or the resulting radio invariant is broken.
 *
 * Supported ops:
 *   {op:'add', item}
 *   {op:'remove', id}
 *   {op:'update', id, ...patch}
 *   {op:'reorder', parent, ids:[...]}  // ids must be the full sibling set
 *   {op:'move', id, parent, order}
 */
export function applyOps(items, ops) {
  const draft = normalizeItems(clone(items));
  const byId = indexById(draft);

  for (const op of ops || []) {
    switch (op.op) {
      case 'add': {
        const item = normalizeItem(op.item);
        if (byId.has(item.id)) throw new Error(`add: duplicate id ${item.id}`);
        if (item.parent != null && !byId.has(item.parent)) {
          throw new Error(`add ${item.id}: parent ${item.parent} does not exist`);
        }
        draft.push(item);
        byId.set(item.id, item);
        break;
      }
      case 'remove': {
        const idx = draft.findIndex((i) => i.id === op.id);
        if (idx < 0) throw new Error(`remove: unknown id ${op.id}`);
        draft.splice(idx, 1);
        byId.delete(op.id);
        // Detach children of a removed submenu? The publisher is expected to
        // remove children first; reject orphan parents loudly instead of
        // silently reparenting.
        for (const child of draft) {
          if (child.parent === op.id) {
            throw new Error(`remove ${op.id}: still has child ${child.id}; remove children first`);
          }
        }
        break;
      }
      case 'update': {
        const it = byId.get(op.id);
        if (!it) throw new Error(`update: unknown id ${op.id}`);
        // Accept both flat updates ({op:'update',id,checked:true}) and
        // nested patch form ({op:'update',id,patch:{checked:true}}).
        patchItem(it, op.patch || op);
        if (it.parent != null && !byId.has(it.parent) && it.parent !== op.id) {
          throw new Error(`update ${it.id}: parent ${it.parent} does not exist`);
        }
        break;
      }
      case 'reorder': {
        const parent = op.parent == null ? null : String(op.parent);
        const ids = Array.isArray(op.ids) ? op.ids : [];
        const siblings = draft.filter((i) => (i.parent ?? null) === parent);
        const siblingIds = new Set(siblings.map((i) => i.id));
        const given = new Set(ids);
        if (ids.length !== siblingIds.size || ![...siblingIds].every((id) => given.has(id))) {
          throw new Error(`reorder under parent ${parent}: ids must list exactly the current siblings`);
        }
        ids.forEach((id, idx) => {
          const it = byId.get(id);
          it.order = idx * 10;
        });
        break;
      }
      case 'move': {
        const it = byId.get(op.id);
        if (!it) throw new Error(`move: unknown id ${op.id}`);
        it.parent = op.parent == null ? null : String(op.parent);
        if (Number.isFinite(op.order)) it.order = op.order;
        if (it.parent != null && !byId.has(it.parent)) {
          throw new Error(`move ${it.id}: parent ${it.parent} does not exist`);
        }
        break;
      }
      default:
        throw new Error(`unknown structure op: ${op.op}`);
    }
  }

  const inv = checkRadioInvariant(draft);
  if (!inv.ok) throw new RadioInvariantError(inv.violations);
  return draft;
}

/**
 * Build render rows for the dropdown under `parentId`. Each row carries the
 * stable id plus a display index (position among ALL returned rows including
 * separators). The index is kept only for diagnostics / the counterexample
 * probe — click dispatch always uses row.id.
 */
export function menuRows(items, parentId) {
  const ordered = childrenOf(items, parentId);
  return ordered.map((item, index) => ({
    index,
    id: item.id,
    label: item.label,
    kind: item.kind,
    group: item.group,
    checked: item.checked,
    enabled: item.enabled,
    shortcut: item.shortcut,
    hint: item.hint,
  }));
}

// The deliberately unsafe lookup from the cases.json counterexample:
// resolve a click by POSITION against the *current* array. After a reorder
// this binds the wrong action. Kept so checks and the UI's "buggy对照" mode
// can demonstrate the failure mode we must never ship.
export function resolveByArrayIndex(items, index) {
  if (!Number.isInteger(index) || index < 0 || index >= items.length) return null;
  return items[index];
}

// The correct binding: stable id lookup against any tree revision.
export function resolveActionById(items, actionId) {
  return items.find((it) => it.id === actionId) || null;
}
