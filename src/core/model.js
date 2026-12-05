// 调试教学用对象检查器的协议核心（Node 与浏览器共用）。
//
// 不变量：
//  * 展开只读 Object.getOwnPropertyDescriptor，绝不调用访问器；
//  * 句柄在一次 Pause 内按对象身份复用，跨 Pause 失效；
//  * 求值必须显式发起，每次恰好调用一次 getter；回复要显式 release 才应用；
//  * 任何对象摘要都不读取对象内容（避免偷偷触发其它 getter）。
//
// 不支持 Proxy：本实现不依赖任何 Proxy 陷阱，内置对象均为普通对象。

export const UNEVALUATED = 'unevaluated';
export const MAX_DEPTH = 12;
export const MAX_SNAPSHOT_OBJECTS = 512;

/* ────────────────────────── 安全值摘要 ────────────────────────── */

const ObjectProto = Object.prototype;
const FunctionProto = Function.prototype;

const knownPrototypes = [
  ['Array', Array.prototype],
  ['Date', Date.prototype],
  ['RegExp', RegExp.prototype],
  ['Map', Map.prototype],
  ['Set', Set.prototype],
  ['WeakMap', WeakMap.prototype],
  ['WeakSet', WeakSet.prototype],
  ['Promise', Promise.prototype],
  ['Error', Error.prototype],
  ['ArrayBuffer', ArrayBuffer.prototype],
  ['DataView', DataView.prototype],
  ['Uint8Array', Uint8Array.prototype],
  ['Int8Array', Int8Array.prototype],
  ['Uint16Array', Uint16Array.prototype],
  ['Int16Array', Int16Array.prototype],
  ['Uint32Array', Uint32Array.prototype],
  ['Int32Array', Int32Array.prototype],
  ['Float32Array', Float32Array.prototype],
  ['Float64Array', Float64Array.prototype],
];

const objectIds = new WeakMap();
let nextObjectId = 1;

export function identityOf(value) {
  if (value === null || (typeof value !== 'object' && typeof value !== 'function')) return null;
  let id = objectIds.get(value);
  if (id === undefined) {
    id = nextObjectId++;
    objectIds.set(value, id);
  }
  return id;
}

function dataProp(obj, key) {
  try {
    const desc = Object.getOwnPropertyDescriptor(obj, key);
    return desc && 'value' in desc ? desc.value : undefined;
  } catch {
    return undefined;
  }
}

function functionName(fn) {
  const name = dataProp(fn, 'name');
  return typeof name === 'string' && name ? name : '(anonymous)';
}

/** 只读描述符/原型身份得到的类型标签，不调用 toString 或构造函数。 */
export function safeTag(value) {
  if (value === null) return 'null';
  const type = typeof value;
  if (type !== 'object' && type !== 'function') return type;
  if (type === 'function') return 'function';
  if (Array.isArray(value)) return 'Array';
  let proto;
  try {
    proto = Object.getPrototypeOf(value);
  } catch {
    return '对象';
  }
  if (proto === null) return 'null-prototype';
  if (proto === ObjectProto) return 'Object';
  if (proto === FunctionProto) return 'function';
  for (const [name, known] of knownPrototypes) if (proto === known) return name;
  return 'Object';
}

/** 不读取对象内容的摘要。字符串会截断，避免把巨大文本塞进树。 */
export function summarize(value) {
  const type = typeof value;
  if (value === undefined) return 'undefined';
  if (value === null) return 'null';
  if (type === 'string') {
    const text = value.length > 80 ? value.slice(0, 80) + '…' : value;
    return JSON.stringify(text);
  }
  if (type === 'number') return Object.is(value, -0) ? '-0' : String(value);
  if (type === 'boolean' || type === 'bigint') return `${value}${type === 'bigint' ? 'n' : ''}`;
  if (type === 'symbol') return value.toString();
  if (type === 'function') return `[function ${functionName(value)}]`;
  if (Array.isArray(value)) return `Array(${value.length})`;
  const tag = safeTag(value);
  return `[${tag}]`;
}

/** 数据属性值的线上表示。对象只给摘要，展开必须由用户另行点击。 */
export function encodeValue(value) {
  const type = typeof value;
  const isObject = value !== null && (type === 'object' || type === 'function');
  return {
    type: isObject ? safeTag(value) : type === 'null' ? 'null' : type,
    summary: summarize(value),
    object: isObject,
    identity: isObject ? identityOf(value) : null,
  };
}

function getterLabel(getter) {
  if (typeof getter !== 'function') return null;
  const name = dataProp(getter, 'name');
  return typeof name === 'string' && name ? name : '(anonymous getter)';
}

function encodeDescriptor(desc, metrics) {
  if (!desc) return null;
  const base = {
    enumerable: !!desc.enumerable,
    configurable: !!desc.configurable,
  };
  if (!('value' in desc)) {
    return {
      ...base,
      kind: 'accessor',
      state: UNEVALUATED,
      getter: typeof desc.get === 'function',
      setter: typeof desc.set === 'function',
      getterName: typeof desc.get === 'function' ? getterLabel(desc.get) : null,
      getterCalls: typeof desc.get === 'function' && metrics ? metrics.callsFor(desc.get) : null,
    };
  }
  return {
    ...base,
    kind: 'data',
    writable: !!desc.writable,
    value: encodeValue(desc.value),
  };
}

function keyText(key) {
  return typeof key === 'symbol' ? key.toString() : String(key);
}

function pathKey(key) {
  if (typeof key === 'symbol') return `[${key.toString()}]`;
  if (/^[A-Za-z_$][\w$]*$/.test(key)) return `.${key}`;
  return `[${JSON.stringify(key)}]`;
}

/* ────────────────────────── 句柄表 ────────────────────────── */

class HandleTable {
  constructor() {
    this.byObject = new Map();
    this.byHandle = new Map();
    this.nextHandle = 1;
  }

  allocate(obj, path, depth, parentHandle = null) {
    const existing = this.byObject.get(obj);
    if (existing !== undefined) return existing;
    const handle = this.nextHandle++;
    this.byObject.set(obj, handle);
    this.byHandle.set(handle, {obj, path, depth, parentHandle});
    return handle;
  }

  entry(handle) {
    return this.byHandle.get(handle) || null;
  }

  pathOf(handle) {
    const entry = this.byHandle.get(handle);
    return entry ? entry.path : null;
  }

  handleOf(obj) {
    return this.byObject.get(obj);
  }

  /** 由父指针还原本节点路径上的祖先句柄；不依赖调用方传参。 */
  ancestorsOf(handle, limit = 64) {
    const chain = [];
    let current = this.byHandle.get(handle);
    let guard = 0;
    while (current && current.parentHandle !== null && guard++ < limit) {
      chain.push(current.parentHandle);
      current = this.byHandle.get(current.parentHandle);
    }
    return chain;
  }

  clear() {
    this.byObject.clear();
    this.byHandle.clear();
  }
}

/* ────────────────────────── 求值前后快照 ────────────────────────── */

function readDataDescriptors(obj) {
  const props = new Map();
  let keys;
  try {
    keys = Reflect.ownKeys(obj);
  } catch {
    return props;
  }
  for (const key of keys) {
    let desc;
    try {
      desc = Object.getOwnPropertyDescriptor(obj, key);
    } catch {
      continue;
    }
    if (!desc) continue;
    if (!('value' in desc)) {
      props.set(key, {kind: 'accessor', digest: 'accessor'});
    } else {
      const value = desc.value;
      const object = value !== null && (typeof value === 'object' || typeof value === 'function');
      props.set(key, {
        kind: 'data',
        digest: object ? `object#${identityOf(value)}` : `primitive:${typeof value}:${String(value)}`,
        summary: summarize(value),
      });
    }
  }
  return props;
}

/**
 * 从所有根对象与已登记句柄的对象出发，沿“数据属性”遍历。
 * 不读取访问器、不调用任何 getter。
 */
function captureSnapshot(pause) {
  const objects = new Map(); // identity -> {obj, path, props}
  const queue = [];
  const roots = pause.rootObjects();
  for (const {obj, path} of roots) queue.push({obj, path});
  for (const handle of pause.handleEntries()) {
    const entry = pause.handles.entry(handle);
    if (entry) queue.push({obj: entry.obj, path: entry.path});
  }
  while (queue.length && objects.size < MAX_SNAPSHOT_OBJECTS) {
    const {obj, path} = queue.shift();
    if (obj === null || (typeof obj !== 'object' && typeof obj !== 'function')) continue;
    const id = identityOf(obj);
    if (objects.has(id)) continue;
    const props = readDataDescriptors(obj);
    objects.set(id, {obj, path, props});
    for (const [key, info] of props) {
      if (info.kind !== 'data') continue;
      let value;
      try {
        value = Object.getOwnPropertyDescriptor(obj, key)?.value;
      } catch {
        continue;
      }
      if (value !== null && (typeof value === 'object' || typeof value === 'function')) {
        queue.push({obj: value, path: `${path}${pathKey(key)}`});
      }
    }
  }
  return objects;
}

function diffSnapshots(before, after, pause) {
  const refresh = [];
  // 只有"当前暂停里已有句柄"的对象才可能是界面上的节点；
  // 未登记对象的变化由持有它的父节点属性变化体现，避免给出无法跳转的路径。
  for (const [id, next] of after) {
    const handle = pause.handles.handleOf(next.obj);
    if (handle === undefined) continue;
    const prev = before.get(id);
    if (!prev) continue;
    const changes = [];
    const keys = new Set([...prev.props.keys(), ...next.props.keys()]);
    for (const key of keys) {
      const a = prev.props.get(key);
      const b = next.props.get(key);
      if (!a) {
        changes.push({key: keyText(key), change: 'added', before: null, after: b.summary ?? '访问器（尚未求值）'});
        continue;
      }
      if (!b) {
        changes.push({key: keyText(key), change: 'removed', before: a.summary ?? '访问器（尚未求值）', after: null});
        continue;
      }
      if (a.digest !== b.digest) {
        changes.push({
          key: keyText(key),
          change: 'changed',
          before: a.summary ?? '访问器（尚未求值）',
          after: b.summary ?? '访问器（尚未求值）',
        });
      }
    }
    if (!changes.length) continue;
    refresh.push({
      handle,
      path: pause.handles.pathOf(handle),
      identity: id,
      changes,
    });
  }
  return refresh;
}

/* ────────────────────────── 错误展示 ────────────────────────── */

function readDataAlongChain(value, key) {
  if (value === null || (typeof value !== 'object' && typeof value !== 'function')) return undefined;
  let current = value;
  for (let i = 0; i < 8 && current !== null; i++) {
    let desc;
    try {
      desc = Object.getOwnPropertyDescriptor(current, key);
    } catch {
      return undefined;
    }
    if (desc) {
      if ('value' in desc && typeof desc.value === 'string') return desc.value;
      return undefined; // 访问器：错误展示绝不再调用用户代码
    }
    try {
      current = Object.getPrototypeOf(current);
    } catch {
      return undefined;
    }
  }
  return undefined;
}

/** 异常必须显示为错误对象；绝不返回空字符串冒充结果。 */
export function describeError(error) {
  if (typeof error === 'string') {
    return {name: 'Thrown', message: error.length ? error : '(抛出了空字符串)'};
  }
  if (error === null || typeof error !== 'object') {
    return {name: 'Thrown', message: summarize(error)};
  }
  const name = readDataAlongChain(error, 'name');
  const message = readDataAlongChain(error, 'message');
  return {
    name: typeof name === 'string' && name ? name : safeTag(error),
    message: typeof message === 'string' ? message : `(无法读取错误消息：${safeTag(error)})`,
  };
}

/* ────────────────────────── Pause ────────────────────────── */

export class Pause {
  constructor(pauseId, roots, {metrics = null, maxDepth = MAX_DEPTH} = {}) {
    this.pauseId = pauseId;
    this.metrics = metrics;
    this.maxDepth = maxDepth;
    this.handles = new HandleTable();
    this.rootEntries = roots.map((root, index) => ({
      id: root.id,
      label: root.label || root.id,
      hint: root.hint || '',
      handle: this.handles.allocate(root.obj, `root:${root.id}`, 0),
      obj: root.obj,
      index,
    }));
    this.settled = false;
    this.evaluations = new Map();
    this.replies = new Map();          // replyId -> 待释放/待应用的求值回复
    this.nextReplyId = 1;
  }

  rootObjects() {
    return this.rootEntries.map((entry) => ({obj: entry.obj, path: this.handles.pathOf(entry.handle)}));
  }

  handleEntries() {
    return [...this.handles.byHandle.keys()];
  }

  rootList() {
    return this.rootEntries.map((entry) => ({
      id: entry.id,
      label: entry.label,
      hint: entry.hint,
      handle: entry.handle,
      path: this.handles.pathOf(entry.handle),
      summary: summarize(entry.obj),
      tag: safeTag(entry.obj),
    }));
  }

  nodeInfo(handle) {
    const entry = this.handles.entry(handle);
    if (!entry) return null;
    return {
      handle,
      path: entry.path,
      depth: entry.depth,
      summary: summarize(entry.obj),
      tag: safeTag(entry.obj),
      canExpand: entry.depth < this.maxDepth,
    };
  }

  /**
   * 展开：默认只列自身属性描述符；includeInherited 才读原型链。
   * 无论哪种情况都不调用访问器。
   */
  expand(handle, {includeInherited = false} = {}) {
    if (this.settled) return {ok: false, stale: true, reason: 'pause-settled'};
    const entry = this.handles.entry(handle);
    if (!entry) return {ok: false, error: 'unknown-handle', handle};
    const ancestors = this.handles.ancestorsOf(handle);
    const node = this.nodeInfo(handle);
    const own = [];
    for (const key of safeOwnKeys(entry.obj)) {
      const desc = safeDescriptor(entry.obj, key);
      if (!desc) continue;
      own.push(this.propertyItem({key, desc, owner: entry.obj, parentHandle: handle, path: `${entry.path}${pathKey(key)}`, depth: entry.depth, ancestors, kind: 'own'}));
    }

    const inherited = {loaded: false, groups: [], shadowed: []};
    if (includeInherited) {
      inherited.loaded = true;
      // 自身键与更近原型层优先：远层同名属性单独列出，但标记 shadowedByOwn，
      // 界面上归属"被遮蔽"分组，绝不与自身同名属性合并。
      const shadowed = new Set(safeOwnKeys(entry.obj));
      const exposed = new Set();
      let proto = safeProto(entry.obj);
      let level = 1;
      while (proto !== null && level <= 32) {
        const protoHandle = this.handles.allocate(proto, `${entry.path}⟂prototype[${level}]`, entry.depth, handle);
        const protoInfo = this.handles.entry(protoHandle);
        const group = {
          level,
          fromHandle: protoHandle,
          fromPath: protoInfo.path,
          fromSummary: summarize(proto),
          fromTag: safeTag(proto),
          items: [],
        };
        for (const key of safeOwnKeys(proto)) {
          const name = keyText(key);
          if (exposed.has(key)) {
            // 更近的原型层已经展示过同名属性，远层不再重复。
            if (!shadowed.has(key)) inherited.shadowed.push({key: name, level, reason: 'nearer-prototype'});
            continue;
          }
          const desc = safeDescriptor(proto, key);
          if (!desc) continue;
          exposed.add(key);
          group.items.push(this.propertyItem({
            key,
            desc,
            owner: proto,
            parentHandle: handle,
            path: `${entry.path}.继承[${name}]`,
            depth: entry.depth,
            ancestors,
            kind: 'inherited',
            level,
            fromHandle: protoHandle,
            shadowedByOwn: shadowed.has(key),
          }));
        }
        if (group.items.length) inherited.groups.push(group);
        proto = safeProto(proto);
        level++;
      }
    }

    return {
      ok: true,
      pauseId: this.pauseId,
      handle,
      node,
      own,
      inherited,
      counterSample: this.counterSample(),
    };
  }

  propertyItem({key, desc, parentHandle, path, depth, ancestors, kind, level = null, fromHandle = null, shadowedByOwn = false}) {
    const item = {
      key: keyText(key),
      symbol: typeof key === 'symbol',
      path,
      kind,
      level,
      fromHandle,
      shadowedByOwn,
      descriptor: encodeDescriptor(desc, this.metrics),
    };
    if ('value' in desc) {
      const value = desc.value;
      const object = value !== null && (typeof value === 'object' || typeof value === 'function');
      if (object) {
        const existing = this.handles.handleOf(value);
        // 指向当前对象或当前路径上的祖先 → 循环回链；
        // 指向同一暂停里另一个已登记对象 → 身份复用（共享引用）。
        const isAncestor = existing !== undefined && (existing === parentHandle || ancestors.includes(existing));
        if (existing !== undefined) {
          item.childHandle = existing;
          item.reused = true;
          item.circular = isAncestor;
          item.backRef = {pauseId: this.pauseId, handle: existing, path: this.handles.pathOf(existing)};
        } else if (depth + 1 <= this.maxDepth) {
          item.childHandle = this.handles.allocate(value, path, depth + 1, parentHandle);
          item.reused = false;
          item.circular = false;
          item.expandable = true;
        } else {
          item.childHandle = null;
          item.expandable = false;
          item.truncated = true;
        }
      }
    }
    return item;
  }

  /**
   * 显式求值：每个请求恰好一次 getter 调用。返回待释放的回复数据。
   * scope='inherited' 时从 fromHandle 指向的原型对象取描述符；
   * receiver 始终是当前被检查对象，符合 JavaScript 的访问语义。
   */
  evaluate(handle, key, {requestId = null, scope = 'auto', fromHandle = null} = {}) {
    if (this.settled) return {ok: false, stale: true, reason: 'pause-settled'};
    const entry = this.handles.entry(handle);
    if (!entry) return {ok: false, error: 'unknown-handle', handle};
    const name = keyText(key);
    let desc;
    let descriptorFrom = handle;
    if (scope === 'inherited' && fromHandle !== null) {
      const protoEntry = this.handles.entry(fromHandle);
      if (!protoEntry) return {ok: false, error: 'unknown-prototype-handle', handle, fromHandle};
      desc = safeDescriptor(protoEntry.obj, key);
      descriptorFrom = fromHandle;
    } else {
      desc = safeDescriptor(entry.obj, key);
      if (!desc) {
        const protoObj = safeProto(entry.obj);
        if (protoObj !== null) {
          desc = safeDescriptor(protoObj, key);
          descriptorFrom = this.handles.handleOf(protoObj) ?? handle;
        }
        if (!desc) desc = inheritedDescriptor(entry.obj, key);
      }
    }
    if (!desc) return {ok: false, error: 'missing-property', handle, key: name};

    if ('value' in desc) {
      return this.valueReply(handle, name, desc, 'data');
    }
    if (typeof desc.get !== 'function') {
      return {ok: true, pauseId: this.pauseId, handle, key: name, kind: 'accessor', state: 'no-getter', getterCallsBefore: 0, getterCallsAfter: 0, delta: 0, error: null, value: null, refresh: []};
    }

    const getter = desc.get;
    const callsBefore = this.metrics ? this.metrics.callsFor(getter) : 0;
    const totalBefore = this.metrics ? this.metrics.totalCalls() : 0;
    const before = captureSnapshot(this);
    const receiver = entry.obj;
    let value;
    let failure = null;
    // 被计数包装的 getter 自己会记录这一次调用；未包装的 getter 只能
    // 由这里根据"本次确实调用了一次"推断，绝不让它执行两次去测量。
    const getterIsTracked = this.metrics ? this.metrics.isTracked(getter) : false;
    try {
      // 唯一的 getter 调用点。
      value = getter.call(receiver);
    } catch (error) {
      failure = describeError(error);
    }
    const callsAfter = this.metrics ? this.metrics.callsFor(getter) : 0;
    const totalAfter = this.metrics ? this.metrics.totalCalls() : 0;
    const after = captureSnapshot(this);
    const refresh = diffSnapshots(before, after, this);
    // 计数包装的 getter 在调用后的计数差就是本次调用次数；未包装的 getter
    // 无法读出内部计数，但本次确实只调用了一次，因此报告为 1。
    const observedDelta = callsAfter - callsBefore;
    const getterCallsDelta = getterIsTracked ? observedDelta : 1;

    const reply = {
      ok: true,
      pauseId: this.pauseId,
      requestId,
      handle,
      key: name,
      kind: 'accessor',
      descriptorFrom,
      getterName: getterLabel(getter),
      state: failure ? 'error' : 'value',
      error: failure,
      value: null,
      valueHandle: null,
      getterCallsBefore: callsBefore,
      getterCallsAfter: callsAfter,
      getterCallsDelta,
      getterTracked: getterIsTracked,
      totalGetterCallsBefore: totalBefore,
      totalGetterCallsAfter: totalAfter,
      refresh,
    };
    if (!failure) {
      reply.value = encodeValue(value);
      if (reply.value.object) {
        const path = `${entry.path}${pathKey(key)}→结果`;
        reply.valueHandle = this.handles.allocate(value, path, entry.depth + 1, handle);
      }
    }
    this.evaluations.set(evaluationKey(handle, name), {reply, key: name, handle});
    return reply;
  }

  /**
   * 回复面板：把求值结果放进"待释放"队列。应用前对象树不变。
   * 旧暂停被 settle 后，任何残留回复都会被 apply 拒绝（pauseId 不匹配）。
   */
  queueReply(reply, replyId = null) {
    if (!reply || reply.pauseId !== this.pauseId || this.settled) return null;
    const id = replyId === null ? String(this.nextReplyId++) : replyId;
    const entry = {
      replyId: id,
      pauseId: this.pauseId,
      handle: reply.handle,
      key: reply.key,
      state: reply.state,
      value: reply.value,
      error: reply.error,
      getterCallsDelta: reply.getterCallsDelta,
      totalGetterCallsAfter: reply.totalGetterCallsAfter,
      refresh: reply.refresh,
      released: false,
      applied: false,
      releasedAt: null,
    };
    this.replies.set(id, entry);
    return entry;
  }

  /** 应用回复：只有同代次、未释放的回复才允许进入当前树。 */
  applyReply(replyId, {pauseId = null} = {}) {
    const entry = this.replies.get(replyId);
    if (!entry) return {ok: false, applied: false, reason: 'unknown-reply', replyId};
    if (pauseId !== null && pauseId !== this.pauseId) {
      return {ok: false, applied: false, reason: 'stale-pause', replyId, pauseId, currentPauseId: this.pauseId};
    }
    if (entry.pauseId !== this.pauseId || this.settled) {
      return {ok: false, applied: false, reason: 'stale-pause', replyId, replyPauseId: entry.pauseId, currentPauseId: this.pauseId};
    }
    if (entry.released) {
      return {ok: false, applied: false, reason: 'released', replyId};
    }
    entry.released = true;
    entry.applied = true;
    entry.releasedAt = {pauseId: this.pauseId, handle: entry.handle, key: entry.key};
    return {
      ok: true,
      applied: true,
      replyId,
      handle: entry.handle,
      key: entry.key,
      state: entry.state,
      value: entry.value,
      error: entry.error,
      refresh: entry.refresh,
    };
  }

  /** 手动释放：丢弃尚未应用的回复（不改变树）。 */
  releaseReply(replyId) {
    const entry = this.replies.get(replyId);
    if (!entry) return {ok: false, reason: 'unknown-reply', replyId};
    if (entry.released) return {ok: false, reason: 'already-released', replyId};
    entry.released = true;
    entry.applied = false;
    entry.releasedAt = {pauseId: this.pauseId, handle: entry.handle, key: entry.key};
    return {ok: true, released: true, replyId, handle: entry.handle, key: entry.key};
  }

  pendingReplies() {
    return [...this.replies.values()]
      .filter((entry) => !entry.released)
      .map((entry) => ({
        replyId: entry.replyId,
        pauseId: entry.pauseId,
        handle: entry.handle,
        key: entry.key,
        state: entry.state,
        value: entry.value,
        error: entry.error,
        getterCallsDelta: entry.getterCallsDelta,
        refresh: entry.refresh,
      }));
  }

  valueReply(handle, name, desc, kind) {
    return {
      ok: true,
      pauseId: this.pauseId,
      handle,
      key: name,
      kind,
      state: 'value',
      error: null,
      value: encodeValue(desc.value),
      valueHandle: null,
      getterCallsBefore: 0,
      getterCallsAfter: 0,
      getterCallsDelta: 0,
      getterTracked: false,
      totalGetterCallsBefore: this.metrics ? this.metrics.totalCalls() : 0,
      totalGetterCallsAfter: this.metrics ? this.metrics.totalCalls() : 0,
      refresh: [],
    };
  }

  counterSample() {
    if (!this.metrics) return {total: 0, getters: []};
    return {
      total: this.metrics.totalCalls(),
      getters: this.metrics.list ? this.metrics.list() : [],
    };
  }

  settle() {
    if (this.settled) return;
    this.settled = true;
    this.handles.clear();
    this.evaluations.clear();
    this.replies.clear();
  }
}

function safeOwnKeys(obj) {
  try {
    return Reflect.ownKeys(obj);
  } catch {
    return [];
  }
}

function safeDescriptor(obj, key) {
  try {
    return Object.getOwnPropertyDescriptor(obj, key);
  } catch {
    return undefined;
  }
}

function safeProto(obj) {
  try {
    return Object.getPrototypeOf(obj);
  } catch {
    return null;
  }
}

function hasOwn(obj, key) {
  try {
    return Object.prototype.hasOwnProperty.call(obj, key);
  } catch {
    return false;
  }
}

function inheritedDescriptor(obj, key) {
  let proto = safeProto(obj);
  let level = 0;
  while (proto !== null && level < 32) {
    if (!hasOwn(obj, key) && hasOwn(proto, key)) return safeDescriptor(proto, key);
    proto = safeProto(proto);
    level++;
  }
  return undefined;
}

function evaluationKey(handle, name) {
  return `${handle}\u0000${name}`;
}

export function createPause(pauseId, roots, options) {
  return new Pause(pauseId, roots, options);
}
