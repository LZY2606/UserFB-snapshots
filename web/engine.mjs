// 死键布局有限状态表运行时 + 校验器（浏览器与 test/checks.mjs 共用同一份真实实现）。
// 纯 ES 模块，不依赖 DOM / Node API，可被浏览器 <script type="module"> 和 Node 直接导入。
//
// 布局模型（finite state table）：
//   layout.states : 状态集合，恰好一个 root:true 的根状态；前缀状态可用 fallback 声明回退文本
//   layout.layers : 层，固定包含 default（默认层）与 shift（Shift 层）
//   layout.edges  : 边 {id, from, layer, code, kind:'prefix'|'commit', to, output}
//     - prefix 边：按键后进入前缀状态（压入前缀栈）
//     - commit 边：提交 output 字符串，然后转到 to（示例布局均回到 root）
//   同一条 (from, layer, code) 只允许一条边 —— 重复边由 validateLayout 拒绝。

export const ROOT_STATE_ID = 'root';
export const DEFAULT_LAYER = 'default';
export const SHIFT_LAYER = 'shift';

export const LAYERS = [
  { id: DEFAULT_LAYER, label: '默认层' },
  { id: SHIFT_LAYER, label: 'Shift 层' },
];

// 模拟键盘的物理键表：code 对应 KeyboardEvent.code（与操作系统键盘布局无关），
// d / s 分别是默认层与 Shift 层下该键直接输出的文本（未在状态表中定义边时的恒等输出）。
export const KEY_ROWS = [
  {
    id: 'num',
    keys: [
      { code: 'Backquote', d: '`', s: '~' },
      { code: 'Digit1', d: '1', s: '!' },
      { code: 'Digit2', d: '2', s: '@' },
      { code: 'Digit3', d: '3', s: '#' },
      { code: 'Digit4', d: '4', s: '$' },
      { code: 'Digit5', d: '5', s: '%' },
      { code: 'Digit6', d: '6', s: '^' },
      { code: 'Digit7', d: '7', s: '&' },
      { code: 'Digit8', d: '8', s: '*' },
      { code: 'Digit9', d: '9', s: '(' },
      { code: 'Digit0', d: '0', s: ')' },
      { code: 'Minus', d: '-', s: '_' },
      { code: 'Equal', d: '=', s: '+' },
    ],
  },
  {
    id: 'qw1',
    keys: [
      { code: 'KeyQ', d: 'q', s: 'Q' },
      { code: 'KeyW', d: 'w', s: 'W' },
      { code: 'KeyE', d: 'e', s: 'E' },
      { code: 'KeyR', d: 'r', s: 'R' },
      { code: 'KeyT', d: 't', s: 'T' },
      { code: 'KeyY', d: 'y', s: 'Y' },
      { code: 'KeyU', d: 'u', s: 'U' },
      { code: 'KeyI', d: 'i', s: 'I' },
      { code: 'KeyO', d: 'o', s: 'O' },
      { code: 'KeyP', d: 'p', s: 'P' },
      { code: 'BracketLeft', d: '[', s: '{' },
      { code: 'BracketRight', d: ']', s: '}' },
      { code: 'Backslash', d: '\\', s: '|' },
    ],
  },
  {
    id: 'qw2',
    keys: [
      { code: 'KeyA', d: 'a', s: 'A' },
      { code: 'KeyS', d: 's', s: 'S' },
      { code: 'KeyD', d: 'd', s: 'D' },
      { code: 'KeyF', d: 'f', s: 'F' },
      { code: 'KeyG', d: 'g', s: 'G' },
      { code: 'KeyH', d: 'h', s: 'H' },
      { code: 'KeyJ', d: 'j', s: 'J' },
      { code: 'KeyK', d: 'k', s: 'K' },
      { code: 'KeyL', d: 'l', s: 'L' },
      { code: 'Semicolon', d: ';', s: ':' },
      { code: 'Quote', d: "'", s: '"' },
    ],
  },
  {
    id: 'qw3',
    keys: [
      { code: 'KeyZ', d: 'z', s: 'Z' },
      { code: 'KeyX', d: 'x', s: 'X' },
      { code: 'KeyC', d: 'c', s: 'C' },
      { code: 'KeyV', d: 'v', s: 'V' },
      { code: 'KeyB', d: 'b', s: 'B' },
      { code: 'KeyN', d: 'n', s: 'N' },
      { code: 'KeyM', d: 'm', s: 'M' },
      { code: 'Comma', d: ',', s: '<' },
      { code: 'Period', d: '.', s: '>' },
      { code: 'Slash', d: '/', s: '?' },
    ],
  },
  {
    id: 'bottom',
    keys: [
      { code: 'Space', d: ' ', s: ' ', cap: '空格', wide: true },
      { code: 'Enter', d: '\n', s: '\n', cap: '↵ Enter' },
    ],
  },
];

const KEY_INDEX = new Map();
for (const row of KEY_ROWS) for (const k of row.keys) KEY_INDEX.set(k.code, k);

/** 某物理键在指定层的恒等输出文本（未匹配任何边时使用）。 */
export function keyLabel(code, layer = DEFAULT_LAYER) {
  const k = KEY_INDEX.get(code);
  if (!k) return code;
  if (layer === SHIFT_LAYER) return k.s ?? k.d;
  return k.d;
}

export function keyCapLabel(code, layer = DEFAULT_LAYER) {
  const k = KEY_INDEX.get(code);
  if (!k) return code;
  if (k.cap) return k.cap;
  return layer === SHIFT_LAYER ? (k.s ?? k.d) : k.d;
}

export function findEdge(layout, stateId, layer, code) {
  return layout.edges.find((e) => e.from === stateId && e.layer === layer && e.code === code) || null;
}

function cloneSeed() {
  return JSON.parse(JSON.stringify(SEED_LAYOUT));
}

/**
 * 材料示例布局：重音（acute，回退 ´）+ 双前缀（double，root→acute→double）。
 * 固定状态身份 id（root/acute/diaeresis/double/tilde），保存重开不得重新生成 id。
 */
export const SEED_LAYOUT = {
  format: 'deadkey-layout/1',
  name: '材料示例 · 重音与双前缀（含 Shift 层）',
  layers: LAYERS.map((l) => ({ ...l })),
  states: [
    { id: 'root', name: '根状态（普通键直接输出）', root: true, fallback: '' },
    { id: 'acute', name: '急性重音前缀', root: false, fallback: '´' },
    { id: 'diaeresis', name: '分音符号前缀', root: false, fallback: '¨' },
    { id: 'double', name: '双前缀（急性 + 分音）', root: false, fallback: '´¨' },
    { id: 'tilde', name: '波浪号前缀', root: false, fallback: '~' },
  ],
  edges: [
    // —— 根状态 · 默认层：' 是急性重音死键 ——
    { id: 'ed-root-quote', from: 'root', layer: 'default', code: 'Quote', kind: 'prefix', to: 'acute', output: '' },
    // —— 根状态 · Shift 层：Shift+' 即 " 是分音死键；Shift+` 即 ~ 是波浪死键 ——
    { id: 'ed-root-shift-quote', from: 'root', layer: 'shift', code: 'Quote', kind: 'prefix', to: 'diaeresis', output: '' },
    { id: 'ed-root-shift-backquote', from: 'root', layer: 'shift', code: 'Backquote', kind: 'prefix', to: 'tilde', output: '' },

    // —— acute · 默认层：元音提交带急性重音的字符串 ——
    { id: 'ed-acute-a', from: 'acute', layer: 'default', code: 'KeyA', kind: 'commit', to: 'root', output: 'á' },
    { id: 'ed-acute-e', from: 'acute', layer: 'default', code: 'KeyE', kind: 'commit', to: 'root', output: 'é' },
    { id: 'ed-acute-i', from: 'acute', layer: 'default', code: 'KeyI', kind: 'commit', to: 'root', output: 'í' },
    { id: 'ed-acute-o', from: 'acute', layer: 'default', code: 'KeyO', kind: 'commit', to: 'root', output: 'ó' },
    { id: 'ed-acute-u', from: 'acute', layer: 'default', code: 'KeyU', kind: 'commit', to: 'root', output: 'ú' },
    { id: 'ed-acute-c', from: 'acute', layer: 'default', code: 'KeyC', kind: 'commit', to: 'root', output: 'ć' },
    // —— acute · Shift 层：大写带调提交 ——
    { id: 'ed-acute-shift-a', from: 'acute', layer: 'shift', code: 'KeyA', kind: 'commit', to: 'root', output: 'Á' },
    { id: 'ed-acute-shift-e', from: 'acute', layer: 'shift', code: 'KeyE', kind: 'commit', to: 'root', output: 'É' },
    { id: 'ed-acute-shift-o', from: 'acute', layer: 'shift', code: 'KeyO', kind: 'commit', to: 'root', output: 'Ó' },
    // —— acute · Shift+Quote（"）：继续前缀，进入双前缀状态 double ——
    { id: 'ed-acute-shift-quote-double', from: 'acute', layer: 'shift', code: 'Quote', kind: 'prefix', to: 'double', output: '' },

    // —— diaeresis · 默认层 ——
    { id: 'ed-diae-a', from: 'diaeresis', layer: 'default', code: 'KeyA', kind: 'commit', to: 'root', output: 'ä' },
    { id: 'ed-diae-o', from: 'diaeresis', layer: 'default', code: 'KeyO', kind: 'commit', to: 'root', output: 'ö' },
    { id: 'ed-diae-u', from: 'diaeresis', layer: 'default', code: 'KeyU', kind: 'commit', to: 'root', output: 'ü' },
    { id: 'ed-diae-y', from: 'diaeresis', layer: 'default', code: 'KeyY', kind: 'commit', to: 'root', output: 'ÿ' },
    // —— diaeresis · Shift 层 ——
    { id: 'ed-diae-shift-a', from: 'diaeresis', layer: 'shift', code: 'KeyA', kind: 'commit', to: 'root', output: 'Ä' },
    { id: 'ed-diae-shift-o', from: 'diaeresis', layer: 'shift', code: 'KeyO', kind: 'commit', to: 'root', output: 'Ö' },
    { id: 'ed-diae-shift-u', from: 'diaeresis', layer: 'shift', code: 'KeyU', kind: 'commit', to: 'root', output: 'Ü' },
    // —— diaeresis · Shift+Quote 同样汇入双前缀 ——
    { id: 'ed-diae-shift-quote-double', from: 'diaeresis', layer: 'shift', code: 'Quote', kind: 'prefix', to: 'double', output: '' },

    // —— double · 默认层：两个前缀叠加后的提交字符串（基字母 +  acute + 分音组合记号）——
    { id: 'ed-double-a', from: 'double', layer: 'default', code: 'KeyA', kind: 'commit', to: 'root', output: 'a\u0301\u0308' },
    { id: 'ed-double-e', from: 'double', layer: 'default', code: 'KeyE', kind: 'commit', to: 'root', output: 'e\u0301\u0308' },
    { id: 'ed-double-i', from: 'double', layer: 'default', code: 'KeyI', kind: 'commit', to: 'root', output: 'i\u0301\u0308' },
    { id: 'ed-double-o', from: 'double', layer: 'default', code: 'KeyO', kind: 'commit', to: 'root', output: 'o\u0301\u0308' },
    { id: 'ed-double-u', from: 'double', layer: 'default', code: 'KeyU', kind: 'commit', to: 'root', output: 'u\u0301\u0308' },

    // —— tilde · 默认 / Shift 层（西班牙语 ñ 等）——
    { id: 'ed-tilde-n', from: 'tilde', layer: 'default', code: 'KeyN', kind: 'commit', to: 'root', output: 'ñ' },
    { id: 'ed-tilde-a', from: 'tilde', layer: 'default', code: 'KeyA', kind: 'commit', to: 'root', output: 'ã' },
    { id: 'ed-tilde-o', from: 'tilde', layer: 'default', code: 'KeyO', kind: 'commit', to: 'root', output: 'õ' },
    { id: 'ed-tilde-shift-n', from: 'tilde', layer: 'shift', code: 'KeyN', kind: 'commit', to: 'root', output: 'Ñ' },
  ],
};

export function createSeedLayout() {
  return cloneSeed();
}

// ---------------------------------------------------------------------------
// 校验：与 server/validate.go 的 Go 校验服务保持同一套规则与 code。
// ---------------------------------------------------------------------------

function tarjanSCC(nodes, adj) {
  const index = new Map();
  const low = new Map();
  const stack = [];
  const onStack = new Set();
  let next = 0;
  const sccs = [];
  const visit = (v) => {
    index.set(v, next);
    low.set(v, next);
    next += 1;
    stack.push(v);
    onStack.add(v);
    for (const w of adj.get(v) || []) {
      if (!index.has(w)) {
        visit(w);
        low.set(v, Math.min(low.get(v), low.get(w)));
      } else if (onStack.has(w)) {
        low.set(v, Math.min(low.get(v), index.get(w)));
      }
    }
    if (low.get(v) === index.get(v)) {
      const comp = [];
      let w;
      do {
        w = stack.pop();
        onStack.delete(w);
        comp.push(w);
      } while (w !== v);
      sccs.push(comp);
    }
  };
  for (const n of nodes) if (!index.has(n)) visit(n);
  return sccs;
}

/**
 * 校验布局。返回 { valid, findings }；finding = {code, severity:'error'|'warning', message, ...}。
 * error 会拒绝保存；warning（不可达状态）仅提示。
 */
export function validateLayout(layout) {
  const findings = [];
  const add = (code, severity, message, extra = {}) => findings.push({ code, severity, message, ...extra });

  if (!layout || typeof layout !== 'object' || Array.isArray(layout)) {
    add('bad-layout', 'error', '布局数据不是合法对象');
    return { valid: false, findings };
  }

  const states = Array.isArray(layout.states) ? layout.states : [];
  const layers = Array.isArray(layout.layers) ? layout.layers : [];
  const edges = Array.isArray(layout.edges) ? layout.edges : [];

  const stateIds = new Set();
  for (const s of states) {
    if (!s || typeof s.id !== 'string' || s.id.length === 0) {
      add('state-missing-id', 'error', '存在没有 id 的状态');
      continue;
    }
    if (stateIds.has(s.id)) add('duplicate-state-id', 'error', `状态 id 重复：${s.id}`, { stateId: s.id });
    stateIds.add(s.id);
  }

  const rootStates = states.filter((s) => s && s.root === true);
  if (rootStates.length === 0) add('missing-root', 'error', '缺少根状态（需要恰好一个 root:true 的状态）');
  if (rootStates.length > 1) add('multiple-roots', 'error', `存在 ${rootStates.length} 个根状态，只能有一个`);
  const rootId = rootStates[0]?.id || ROOT_STATE_ID;

  const layerIds = new Set(layers.map((l) => l?.id).filter(Boolean));
  if (!layerIds.has(DEFAULT_LAYER)) add('missing-layer', 'error', '缺少 default（默认层）定义');
  if (!layerIds.has(SHIFT_LAYER)) add('missing-layer', 'error', '缺少 shift（Shift 层）定义');

  const edgeKey = (from, layer, code) => `${from}\u0000${layer}\u0000${code}`;
  const seenEdgeKey = new Map();
  const outEdges = new Map(); // stateId -> Edge[]
  const graphAdj = new Map(); // stateId -> stateId[]（去重）

  for (const e of edges) {
    if (!e || typeof e !== 'object') {
      add('edge-malformed', 'error', '存在不是对象的边');
      continue;
    }
    if (!e.id) add('edge-missing-id', 'error', `边缺少 id（${e.from ?? '?'}→${e.to ?? '?'}）`, { edgeId: e.id });
    if (!stateIds.has(e.from)) add('dangling-edge', 'error', `边 ${e.id || '?'} 的来源状态不存在：${String(e.from)}`, { edgeId: e.id, stateId: e.from });
    if (!stateIds.has(e.to)) add('dangling-edge', 'error', `边 ${e.id || '?'} 的目标状态不存在：${String(e.to)}`, { edgeId: e.id, stateId: e.to });
    if (!layerIds.has(e.layer)) add('bad-layer', 'error', `边 ${e.id || '?'} 使用了未定义的层：${String(e.layer)}`, { edgeId: e.id, layer: e.layer });
    if (typeof e.code !== 'string' || e.code.length === 0) add('bad-key', 'error', `边 ${e.id || '?'} 缺少按键 code`, { edgeId: e.id });
    if (e.kind !== 'prefix' && e.kind !== 'commit') add('bad-kind', 'error', `边 ${e.id || '?'} 的类型必须是 prefix 或 commit`, { edgeId: e.id });
    if (e.kind === 'commit' && typeof e.output !== 'string') {
      add('commit-no-output', 'error', `提交边 ${e.id || '?'} 缺少 output 字符串`, { edgeId: e.id });
    }

    if (e.from && e.layer && e.code) {
      const k = edgeKey(e.from, e.layer, e.code);
      const prior = seenEdgeKey.get(k);
      if (prior) {
        add(
          'duplicate-edge',
          'error',
          `相同状态同键存在两条边：状态「${e.from}」/ 层「${e.layer}」/ 键「${e.code}」同时有 ${prior.id} 与 ${e.id}，拒绝保存`,
          { code: 'duplicate-edge', edgeId: e.id, otherEdgeId: prior.id, stateId: e.from, layer: e.layer, keyCode: e.code },
        );
      } else {
        seenEdgeKey.set(k, { id: e.id });
      }
    }

    if (stateIds.has(e.from)) {
      if (!outEdges.has(e.from)) outEdges.set(e.from, []);
      outEdges.get(e.from).push(e);
      if (!graphAdj.has(e.from)) graphAdj.set(e.from, []);
      if (stateIds.has(e.to) && !graphAdj.get(e.from).includes(e.to)) graphAdj.get(e.from).push(e.to);
    }
  }

  // 可达性：从根状态沿所有边（前缀边与提交边）BFS。
  if (stateIds.has(rootId)) {
    const reachable = new Set([rootId]);
    const queue = [rootId];
    while (queue.length) {
      const id = queue.shift();
      for (const e of outEdges.get(id) || []) {
        if (stateIds.has(e.to) && !reachable.has(e.to)) {
          reachable.add(e.to);
          queue.push(e.to);
        }
      }
    }
    for (const s of states) {
      if (s && s.id && !reachable.has(s.id)) {
        add('unreachable-state', 'warning', `状态「${s.name || s.id}」(${s.id}) 从根状态不可达，任何操作都到不了它`, { stateId: s.id });
      }
    }

    // 无提交出口的环：找所有 SCC；含环的 SCC 若沿其边闭包到不了任何 commit 边，则为死环。
    const sccs = tarjanSCC([...stateIds], graphAdj);
    for (const comp of sccs) {
      const cyclic = comp.length > 1 || (comp.length === 1 && (graphAdj.get(comp[0]) || []).includes(comp[0]));
      if (!cyclic) continue;
      const seenStates = new Set(comp);
      const queue2 = [...comp];
      let hasCommitExit = false;
      while (queue2.length && !hasCommitExit) {
        const id = queue2.shift();
        for (const e of outEdges.get(id) || []) {
          if (e.kind === 'commit') {
            hasCommitExit = true;
            break;
          }
          if (stateIds.has(e.to) && !seenStates.has(e.to)) {
            seenStates.add(e.to);
            queue2.push(e.to);
          }
        }
      }
      if (!hasCommitExit) {
        add(
          'dead-cycle',
          'error',
          `检测到没有任何提交出口的环（状态：${comp.join(' → ')}）：环内所有路径都只能继续前缀，永远无法提交字符串`,
          { cycleStates: comp },
        );
      }
    }
  }

  const valid = !findings.some((f) => f.severity === 'error');
  return { valid, findings };
}

// ---------------------------------------------------------------------------
// 会话运行时：维护已提交正文 doc 与前缀状态栈 stack（栈底恒为根状态）。
// ---------------------------------------------------------------------------

export function createSession(layout) {
  const rootState = (layout.states || []).find((s) => s.root === true);
  const rootId = rootState?.id || ROOT_STATE_ID;

  const session = {
    layout,
    rootId,
    /** 已经提交的正文（前缀回退文本只在“未匹配普通键”时才会追加到这里）。 */
    doc: '',
    /** 前缀状态路径栈，如 ['root','acute','double']；当前状态为栈顶。 */
    stack: [rootId],
    /** 模拟器层切换控件当前选择的层（switchLayer 会同时取消前缀）。 */
    layer: DEFAULT_LAYER,
    /** 最近一次操作的归一化结果，供界面轨迹与测试使用。 */
    last: null,

    get stateId() {
      return this.stack[this.stack.length - 1];
    },

    currentState() {
      return (this.layout.states || []).find((s) => s.id === this.stateId) || null;
    },

    isPrefixActive() {
      return this.stack.length > 1;
    },

    clearDoc() {
      this.doc = '';
      this.last = { type: 'clear-doc' };
      return this.last;
    },

    /** Escape：丢掉整个前缀，不输出回退文本。 */
    escape() {
      const cancelled = this.isPrefixActive();
      this.stack = [this.rootId];
      this.last = { type: 'escape', cancelled, stateId: this.rootId };
      return this.last;
    },

    /**
     * Backspace：前缀未完成时回退一级（弹出栈顶），绝不删除已提交正文；
     * 已在根状态时，按常规键盘行为删除正文最后一个字符。
     */
    backspace() {
      if (this.stack.length > 1) {
        const removed = this.stack.pop();
        this.last = { type: 'backspace', mode: 'prefix-pop', removedStateId: removed, stateId: this.stateId, doc: this.doc };
        return this.last;
      }
      if (this.doc.length > 0) {
        const chars = Array.from(this.doc);
        const removed = chars.pop();
        this.doc = chars.join('');
        this.last = { type: 'backspace', mode: 'root-delete', removed, stateId: this.rootId, doc: this.doc };
        return this.last;
      }
      this.last = { type: 'backspace', mode: 'empty', stateId: this.rootId, doc: this.doc };
      return this.last;
    },

    /**
     * 切换布局层（材料 recovery 场景）：取消前缀且不输出任何回退文本。
     * 注意与按键时携带 Shift 修饰不同：Shift 只是本次按键的层选择，不取消前缀。
     */
    switchLayer(layerId) {
      if (!LAYERS.some((l) => l.id === layerId)) throw new Error(`unknown layer: ${layerId}`);
      const cancelled = this.isPrefixActive();
      this.stack = [this.rootId];
      this.layer = layerId;
      this.last = { type: 'layer-switch', layer: layerId, cancelled, stateId: this.rootId };
      return this.last;
    },

    /**
     * 按下一个模拟键。ev = { code: KeyboardEvent.code, shift?: boolean, text?: string }。
     * 语义顺序：
     *   1. 控制键 Escape / Backspace 优先；
     *   2. 在当前栈顶状态按 (layer, code) 查边：prefix 压栈 / commit 追加 output 并跳转；
     *   3. 当前前缀状态无匹配边：先追加当前前缀的 fallback 到正文，回根，再按根状态处理该键；
     *   4. 根状态仍无匹配边：直接输出该层键的恒等文本（普通键直接输出）。
     */
    press(ev) {
      const code = ev?.code;
      if (!code) throw new Error('press: missing code');
      if (code === 'Escape') return this.escape();
      if (code === 'Backspace') return this.backspace();

      const layer = ev.shift ? SHIFT_LAYER : DEFAULT_LAYER;
      const topId = this.stateId;
      const edge = findEdge(this.layout, topId, layer, code);

      if (edge) {
        return this.applyEdge(edge, code, layer);
      }

      if (this.stack.length > 1) {
        // 未匹配的普通键：先输出当前前缀的回退文本，再回根处理同一键。
        const prefixState = this.currentState();
        const fallback = typeof prefixState?.fallback === 'string' ? prefixState.fallback : '';
        if (fallback.length > 0) this.doc += fallback;
        this.stack = [this.rootId];

        const rootEdge = findEdge(this.layout, this.rootId, layer, code);
        const inner = rootEdge
          ? this.applyEdge(rootEdge, code, layer)
          : this.appendLiteral(code, layer, ev.text);
        this.last = {
          type: 'fallback-reprocess',
          code,
          layer,
          fallback,
          fallbackStateId: prefixState?.id ?? null,
          doc: this.doc,
          inner,
        };
        return this.last;
      }

      return this.appendLiteral(code, layer, ev.text);
    },

    applyEdge(edge, code, layer) {
      if (edge.kind === 'prefix') {
        this.stack.push(edge.to);
        this.last = { type: 'prefix', code, layer, edgeId: edge.id, from: edge.from, to: edge.to, stateId: edge.to };
        return this.last;
      }
      // commit：提交字符串，组合序列结束，转到边声明的目标状态（示例均为 root）。
      const output = typeof edge.output === 'string' ? edge.output : '';
      this.doc += output;
      const targetExists = (this.layout.states || []).some((s) => s.id === edge.to);
      this.stack = [targetExists ? edge.to : this.rootId];
      this.last = { type: 'commit', code, layer, edgeId: edge.id, output, to: this.stateId, doc: this.doc };
      return this.last;
    },

    appendLiteral(code, layer, explicitText) {
      const text = typeof explicitText === 'string' && explicitText.length > 0 ? explicitText : keyLabel(code, layer);
      this.doc += text;
      this.last = { type: 'literal', code, layer, text, stateId: this.rootId, doc: this.doc };
      return this.last;
    },

    /** 当前前缀的候选预览数据：回退文本 + 全部出边候选。 */
    candidates() {
      const state = this.currentState();
      const active = this.isPrefixActive();
      return {
        active,
        state,
        fallback: state?.fallback ?? '',
        edges: active ? (this.layout.edges || []).filter((e) => e.from === this.stateId) : [],
      };
    },
  };

  return session;
}

/** 码位可读表示，便于在界面上核对 ´ (U+00B4) 与组合记号等。 */
export function codePoints(text) {
  return Array.from(text).map((ch) => 'U+' + ch.codePointAt(0).toString(16).toUpperCase().padStart(4, '0')).join(' ');
}

export function newId(prefix) {
  return `${prefix}_${Date.now().toString(36)}${Math.random().toString(36).slice(2, 8)}`;
}
