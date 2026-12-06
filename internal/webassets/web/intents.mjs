// intents.mjs
//
// 浏览器端的选择意图纯逻辑模块，不依赖 DOM，可在 Node 中直接 import。
// 规则与 Go 包 internal/selection、internal/evaluate 保持一致：
//   - 意图只保存显式记录，键为稳定节点 ID，节点移动后记录天然保留；
//   - 有效意图沿祖先链继承，最近的显式记录胜出；
//   - 复选框四态：checked / unchecked / partial / unknown；
//   - unknown 表示“选中意图下仍有未加载子孙”，绝不折算成 checked。

export const Include = 1;
export const Exclude = -1;
export const Unspecified = 0;

export const STATE = Object.freeze({
  CHECKED: 'checked',
  UNCHECKED: 'unchecked',
  PARTIAL: 'partial',
  UNKNOWN: 'unknown',
});

export function intentName(v) {
  if (v === Include) return 'include';
  if (v === Exclude) return 'exclude';
  return 'unspecified';
}

export function parseIntent(s) {
  if (s === 'include' || s === 1) return Include;
  if (s === 'exclude' || s === -1) return Exclude;
  return Unspecified;
}

// 显式意图存储：只持有 Include/Exclude，Unspecified 即删除记录。
export class IntentStore {
  #map = new Map();

  set(id, intent) {
    if (!id) throw new Error('IntentStore.set: empty node id');
    if (intent === Unspecified) {
      this.#map.delete(id);
    } else {
      this.#map.set(id, intent);
    }
  }

  clear(id) {
    this.#map.delete(id);
  }

  explicit(id) {
    return this.#map.has(id) ? this.#map.get(id) : Unspecified;
  }

  snapshot() {
    return new Map(this.#map);
  }

  restore(entries) {
    this.#map = new Map();
    for (const [id, v] of entries) {
      const iv = typeof v === 'string' ? parseIntent(v) : v;
      if (iv !== Unspecified) this.#map.set(id, iv);
    }
  }

  toDocument() {
    const intents = {};
    for (const [id, v] of this.#map) intents[id] = intentName(v);
    return { schema: 1, intents };
  }

  static fromDocument(doc) {
    const store = new IntentStore();
    store.restore(Object.entries(doc?.intents ?? {}));
    return store;
  }
}

// chain 为根在前、节点自身在末的祖先 ID 链。
export function effectiveIntent(chain, intents) {
  let effective = Unspecified;
  for (const id of chain) {
    const v = intents.get ? intents.get(id) : intents[id];
    if (v === Include || v === Exclude) effective = v;
  }
  return effective;
}

export function ancestorChain(id, nodes) {
  const chain = [];
  let cur = id;
  while (cur) {
    chain.push(cur);
    const n = nodes.get(cur);
    if (!n) break;
    cur = n.parentId;
  }
  return chain.reverse();
}

// 计算单个节点的四态。ctx：
//   nodes    : Map<id, {id,parentId,hasChild}>
//   children : Map<parentId, id[]>  仅含已向客户端揭示的成员
//   loaded   : Set<parentId>        已收到版本匹配加载回复的父节点
//   intents  : Map<id, Include|Exclude>
export function computeState(id, ctx) {
  const [state] = stateOf(id, ctx);
  return state;
}

function stateOf(id, { nodes, children, loaded, intents }) {
  const node = nodes.get(id);
  if (!node) return [STATE.UNCHECKED, { anyChecked: false, anyUnchecked: false, anyUnknown: false }];

  const chain = ancestorChain(id, nodes);
  const eff = effectiveIntent(chain, intents);
  const isLoaded = loaded.has(id);
  const unloadedScope = node.hasChild === true && !isLoaded;

  const f = { anyChecked: false, anyUnchecked: false, anyUnknown: false };

  // 未加载父节点不揭示成员，子孙不参与证据。
  if (isLoaded) {
    for (const childId of children.get(id) ?? []) {
      const [, cf] = stateOf(childId, { nodes, children, loaded, intents });
      f.anyChecked = f.anyChecked || cf.anyChecked;
      f.anyUnchecked = f.anyUnchecked || cf.anyUnchecked;
      f.anyUnknown = f.anyUnknown || cf.anyUnknown;
    }
  }

  const selfSelected = eff === Include;
  if (selfSelected) f.anyChecked = true;
  else f.anyUnchecked = true;
  if (unloadedScope && selfSelected) f.anyUnknown = true;

  const partial = f.anyChecked && f.anyUnchecked;
  const unknown = !partial && f.anyUnknown;

  if (partial) return [STATE.PARTIAL, f];
  if (unknown) return [STATE.UNKNOWN, f];
  if (f.anyChecked && !f.anyUnchecked) return [STATE.CHECKED, f];
  return [STATE.UNCHECKED, f];
}

// 按展开集合把树拍平成可见行（虚拟化的输入）。
export function flattenVisible(rootIds, children, expanded) {
  const rows = [];
  const walk = (parentId, depth) => {
    for (const id of children.get(parentId) ?? []) {
      rows.push({ id, depth });
      if (expanded.has(id)) walk(id, depth + 1);
    }
  };
  walk('', 0);
  return rows;
}

// 客户端对懒加载回复的版本守卫。
// 请求记录了发起时的 parentVer；回复 stale 或版本不一致时必须丢弃。
export function isFreshReply(request, reply) {
  if (!reply || reply.stale) return false;
  if (reply.parentId !== request.parentId) return false;
  return reply.parentVer === request.parentVer;
}
