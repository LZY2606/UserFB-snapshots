/**
 * storage-core.js —— 存储检查器的核心协议（环境无关，浏览器与 Node 检查共用同一份实现）。
 *
 * 安全模型（与 REPLAY.md 中的可重放步骤一一对应）：
 *  1. 生成预览时把「数据库版本 + 精确键集合 + 每个待删值的摘要」冻结成 Plan；
 *  2. 确认时在新的只读遍历中重新读取，比对版本与摘要；
 *  3. 版本变化或任一计划内键的值（含消失）变化 -> 拒绝删除，要求重新预览；
 *  4. 删除只遍历 Plan.items 里冻结的精确键，绝不重新执行键条件，
 *     因此预览之后由其他标签新增、且不在计划中的键（哪怕同样匹配条件）保持原样；
 *  5. 所有删除在同一个 readwrite 事务内排队；事务 abort/error 时 IndexedDB
 *     保证整笔回滚，不会出现半删结果。
 *
 * 本模块只依赖语言标准能力（TextEncoder / Web Crypto）与传入的、
 * 形如 IDBDatabase 的对象（浏览器里是真实 IndexedDB，测试里是 fake-idb）。
 * 它不发起任何网络请求，也不接触 Node 后端。
 */

export const CORE_VERSION = 1;
export const DIGEST_ALGORITHM = 'SHA-256';

/** 演示库固定名称：本应用只创建/写入这一个同源 IndexedDB。 */
export const DEMO_DB_NAME = 'storage-inspector-demo';
/** 演示库当前模式版本（v1：events/sessions/kv；v2：新增 audit 仓与 events_by_session 索引）。 */
export const DEMO_SCHEMA_VERSION = 2;

export const CONDITION_KINDS = ['all', 'prefix', 'session', 'exact', 'range'];

/* ------------------------------------------------------------------ */
/* 规范化摘要：把结构化克隆可存的值稳定序列化为可哈希字符串               */
/* ------------------------------------------------------------------ */

/**
 * 确定性规范化序列化。对象键按 UTF-16 码位排序，保证属性顺序不同、
 * 但内容相同的值得到同一摘要；带类型标签以区分 string/number/boolean 等。
 */
export function canonicalize(value) {
  return canonicalizeNode(value, new WeakSet());
}

function canonicalizeNode(value, seen) {
  if (value === null) return 'null';
  const t = typeof value;
  if (t === 'string') return 's:' + JSON.stringify(value);
  if (t === 'boolean') return 'b:' + (value ? '1' : '0');
  if (t === 'number') {
    if (Number.isNaN(value)) return 'n:NaN';
    if (value === Infinity) return 'n:+Infinity';
    if (value === -Infinity) return 'n:-Infinity';
    if (Object.is(value, -0)) return 'n:-0';
    return 'n:' + String(value);
  }
  if (t === 'bigint') return 'z:' + value.toString();
  if (t === 'undefined') return 'u:';
  if (t === 'function') return 'f:' + (value.name || 'anon');
  if (value instanceof Date) return 'd:' + value.toISOString();
  if (value instanceof ArrayBuffer) return 'ab:' + bytesToHex(new Uint8Array(value));
  if (ArrayBuffer.isView(value)) {
    return 'av:' + value.constructor.name + ':' + bytesToHex(new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
  }
  if (value instanceof Map) {
    const parts = [];
    for (const [k, v] of value) parts.push(canonicalizeNode(k, seen) + '=' + canonicalizeNode(v, seen));
    return 'm:{' + parts.join(',') + '}';
  }
  if (value instanceof Set) {
    const parts = [...value].map((v) => canonicalizeNode(v, seen));
    return 'set:{' + parts.join(',') + '}';
  }
  if (Array.isArray(value)) {
    if (seen.has(value)) return 'arr:<cycle>';
    seen.add(value);
    const parts = value.map((v) => canonicalizeNode(v, seen));
    seen.delete(value);
    return 'a:[' + parts.join(',') + ']';
  }
  if (t === 'object') {
    if (seen.has(value)) return 'o:<cycle>';
    seen.add(value);
    const keys = Object.keys(value).sort();
    const parts = keys.map((k) => canonicalizeNode(k, seen) + ':' + canonicalizeNode(value[k], seen));
    seen.delete(value);
    return 'o:{' + parts.join(',') + '}';
  }
  return '?:' + String(value);
}

function bytesToHex(bytes) {
  let out = '';
  for (let i = 0; i < bytes.length; i++) out += bytes[i].toString(16).padStart(2, '0');
  return out;
}

/** 计算值的 SHA-256 十六进制摘要（64 字符）。 */
export async function digestValue(value) {
  const text = canonicalize(value);
  const subtle = globalThis.crypto?.subtle;
  if (!subtle) throw new Error('当前运行环境缺少 crypto.subtle，无法计算值摘要');
  const hash = await subtle.digest(DIGEST_ALGORITHM, new TextEncoder().encode(text));
  return bytesToHex(new Uint8Array(hash));
}

/** 键的稳定标识（计划内用它把重读结果映射回冻结项；键本身仍原样保留用于删除）。 */
export function keyId(key) {
  return 'k:' + canonicalize(key);
}

/** 给界面看的值摘要：短摘要 + 紧凑预览。 */
export function summarizeValue(value) {
  let text;
  try {
    text = typeof value === 'string' ? value : JSON.stringify(value);
  } catch {
    text = String(value);
  }
  if (text === undefined) text = String(value);
  if (text.length > 80) text = text.slice(0, 77) + '…';
  return text;
}

export function shortDigest(digest) {
  return typeof digest === 'string' && digest.length > 12 ? digest.slice(0, 12) : digest;
}

export function displayKey(key) {
  if (typeof key === 'string') return key;
  try {
    return JSON.stringify(key);
  } catch {
    return String(key);
  }
}

/* ------------------------------------------------------------------ */
/* 键条件：只在「生成预览」时执行一次；确认删除阶段绝不重新执行          */
/* ------------------------------------------------------------------ */

export function normalizeCondition(cond = {}) {
  const kind = CONDITION_KINDS.includes(cond.kind) ? cond.kind : 'all';
  return {
    kind,
    prefix: typeof cond.prefix === 'string' ? cond.prefix : '',
    sessionId: typeof cond.sessionId === 'string' ? cond.sessionId : '',
    keys: Array.isArray(cond.keys) ? cond.keys.slice() : [],
    lower: typeof cond.lower === 'string' ? cond.lower : '',
    upper: typeof cond.upper === 'string' ? cond.upper : '',
    lowerInclusive: cond.lowerInclusive !== false,
    upperInclusive: cond.upperInclusive !== false,
  };
}

function deepEqualKey(a, b) {
  return canonicalize(a) === canonicalize(b);
}

/** 判断某个键是否满足条件。注意：该函数只允许在预览快照阶段调用。 */
export function keyMatchesCondition(key, condInput) {
  const cond = normalizeCondition(condInput);
  switch (cond.kind) {
    case 'all':
      return true;
    case 'prefix':
      return typeof key === 'string' && cond.prefix.length > 0 && key.startsWith(cond.prefix);
    case 'session': {
      if (typeof key !== 'string' || cond.sessionId.length === 0) return false;
      return key === `session:${cond.sessionId}` || key.startsWith(`session:${cond.sessionId}:`);
    }
    case 'exact':
      return cond.keys.some((k) => deepEqualKey(k, key));
    case 'range': {
      if (typeof key !== 'string') return false;
      const afterLower = cond.lowerInclusive ? key >= cond.lower : key > cond.lower;
      const beforeUpper = cond.upperInclusive ? key <= cond.upper : key < cond.upper;
      return afterLower && beforeUpper;
    }
    default:
      return false;
  }
}

/** 把条件渲染成人类可读的中文说明（预览卡片/日志用）。 */
export function describeCondition(condInput) {
  const cond = normalizeCondition(condInput);
  switch (cond.kind) {
    case 'all':
      return '全部键（该仓所有记录）';
    case 'prefix':
      return `键前缀 = ${JSON.stringify(cond.prefix)}`;
    case 'session':
      return `测试会话 = ${cond.sessionId}（键 session:${cond.sessionId} 及其子键）`;
    case 'exact':
      return `精确键集合（${cond.keys.length} 个）：${cond.keys.map(displayKey).join(', ')}`;
    case 'range':
      return `键范围 ${cond.lowerInclusive ? '[' : '('}${JSON.stringify(cond.lower)}, ${JSON.stringify(cond.upper)}${cond.upperInclusive ? ']' : ')'}`;
    default:
      return cond.kind;
  }
}

/** 从一批形如 `session:<id>:...` 的字符串键中提取去重的会话 id（供条件下拉框）。 */
export function extractSessionIds(keys) {
  const ids = new Set();
  for (const key of keys) {
    if (typeof key !== 'string') continue;
    const m = /^session:([^:]+)(?::|$)/.exec(key);
    if (m) ids.add(m[1]);
  }
  return [...ids].sort();
}

/* ------------------------------------------------------------------ */
/* 预览计划：冻结版本、精确键集合与值摘要                                */
/* ------------------------------------------------------------------ */

let planCounter = 0;

/**
 * 基于预览时刻的全量条目 [{key, value}] 生成不可扩大范围的清除计划。
 * 返回的 plan.items 顺序即删除顺序，也是唯一允许删除的键集合。
 */
export async function createPlan({ dbName, dbVersion, storeName, condition, entries, now = Date.now() }) {
  const cond = normalizeCondition(condition);
  const matched = [];
  for (const entry of entries) {
    if (keyMatchesCondition(entry.key, cond)) matched.push(entry);
  }
  // 按 IndexedDB 字符串键升序排列，保证计划可复现（删除顺序不影响原子性）。
  matched.sort((a, b) => compareKeys(a.key, b.key));

  const items = [];
  for (const entry of matched) {
    const digest = await digestValue(entry.value);
    items.push({
      key: entry.key,
      keyId: keyId(entry.key),
      digest,
      summary: summarizeValue(entry.value),
    });
  }

  planCounter += 1;
  const rand = globalThis.crypto?.randomUUID
    ? globalThis.crypto.randomUUID().slice(0, 8)
    : Math.random().toString(36).slice(2, 10);

  return Object.freeze({
    protocol: CORE_VERSION,
    planId: `plan-${now.toString(36)}-${rand}-${planCounter}`,
    createdAt: now,
    dbName,
    dbVersion,
    storeName,
    condition: cond,
    conditionDescription: describeCondition(cond),
    items: Object.freeze(items.map((it) => Object.freeze(it))),
  });
}

/** 键比较：字符串按码位；其余类型按类型标签再比较（演示数据均为字符串键）。 */
export function compareKeys(a, b) {
  if (typeof a === 'string' && typeof b === 'string') return a < b ? -1 : a > b ? 1 : 0;
  const ca = canonicalize(a);
  const cb = canonicalize(b);
  return ca < cb ? -1 : ca > cb ? 1 : 0;
}

/**
 * 确认前重验：用确认时刻重新读取的版本与条目，比对冻结计划。
 * 额外新增的键不会出现在 plan.items 中，因此不会产生任何失败项——这正是
 * 「后来新增且不在计划中的键保持原样」的保证来源。
 */
export async function revalidatePlan(plan, { dbVersion, entries }) {
  const versionOk = dbVersion === plan.dbVersion;
  const currentById = new Map();
  for (const entry of entries) currentById.set(keyId(entry.key), entry);

  const changed = [];
  for (const item of plan.items) {
    const current = currentById.get(item.keyId);
    if (!current) {
      changed.push({
        key: item.key,
        keyId: item.keyId,
        kind: 'missing',
        expectedDigest: item.digest,
        actualDigest: null,
        expectedSummary: item.summary,
        actualSummary: null,
      });
      continue;
    }
    const actualDigest = await digestValue(current.value);
    if (actualDigest !== item.digest) {
      changed.push({
        key: item.key,
        keyId: item.keyId,
        kind: 'value',
        expectedDigest: item.digest,
        actualDigest,
        expectedSummary: item.summary,
        actualSummary: summarizeValue(current.value),
      });
    }
  }

  return {
    ok: versionOk && changed.length === 0,
    versionOk,
    versionExpected: plan.dbVersion,
    versionActual: dbVersion,
    changed,
    /** 确认时刻仓内的全部键 id（供界面展示计划外存活键）。 */
    currentKeyIds: entries.map((e) => keyId(e.key)),
  };
}

/* ------------------------------------------------------------------ */
/* 真实 IndexedDB 访问（传入 IDBDatabase 即可；fake-idb 实现同一接口）   */
/* ------------------------------------------------------------------ */

/** 在单个只读事务中用游标读取某仓全部条目 [{key, value}]，按键升序。 */
export function readEntries(db, storeName) {
  return new Promise((resolve, reject) => {
    let tx;
    try {
      tx = db.transaction(storeName, 'readonly');
    } catch (err) {
      reject(err);
      return;
    }
    const store = tx.objectStore(storeName);
    const request = store.openCursor();
    const entries = [];
    let settled = false;

    const fail = (err) => {
      if (settled) return;
      settled = true;
      reject(err || tx.error || new Error('read transaction failed'));
    };

    request.onsuccess = () => {
      const cursor = request.result;
      if (!cursor) return; // 遍历结束，等待事务 complete
      entries.push({ key: cursor.key, value: cursor.value });
      try {
        cursor.continue();
      } catch (err) {
        fail(err);
      }
    };
    request.onerror = () => fail(request.error);
    tx.oncomplete = () => {
      if (settled) return;
      settled = true;
      entries.sort((a, b) => compareKeys(a.key, b.key));
      resolve(entries);
    };
    tx.onabort = () => fail(tx.error || new Error('read transaction aborted'));
    tx.onerror = () => fail(tx.error || request.error);
  });
}

/**
 * 在「同一个 readwrite 事务」内删除计划中的全部精确键。
 *
 * @param {IDBDatabase} db 已打开的库连接
 * @param {string} storeName 对象仓名
 * @param {Plan} plan createPlan() 产出的冻结计划
 * @param {object} [options]
 * @param {string} [options.injectAbortAtKeyId] 故障注入：删除到该计划项时
 *        主动 abort 整个事务（用于可重放的事务失败/回滚演示）。
 * @param {(line:string)=>void} [options.onLog] 逐条排队日志回调
 * @returns {Promise<{committed:boolean, aborted:boolean, injected:boolean,
 *   keys:Array, error:null|{name:string,message:string}}>}
 *
 * 关键：这里遍历的是 plan.items（冻结精确键），不读取条件、不重新匹配。
 * 事务要么全部提交，要么全部回滚。
 */
export function deletePlanInTransaction(db, storeName, plan, options = {}) {
  const { injectAbortAtKeyId = null, onLog = null } = options;

  return new Promise((resolve) => {
    let tx;
    try {
      tx = db.transaction(storeName, 'readwrite');
    } catch (err) {
      resolve({ committed: false, aborted: true, injected: false, keys: plan.items.map((i) => i.key), error: errorInfo(err) });
      return;
    }
    const store = tx.objectStore(storeName);
    const keys = plan.items.map((item) => item.key);
    let settled = false;
    let injected = false;

    const finish = (result) => {
      if (settled) return;
      settled = true;
      resolve(result);
    };

    tx.oncomplete = () => {
      finish({ committed: true, aborted: false, injected: false, keys, error: null });
    };
    tx.onabort = () => {
      finish({
        committed: false,
        aborted: true,
        injected,
        keys,
        error: errorInfo(tx.error) || { name: 'AbortError', message: '事务被中止，所有删除已回滚' },
      });
    };
    tx.onerror = () => {
      // 请求错误会冒泡并导致事务 abort；兜底，真正结论以 onabort 为准。
      if (tx.error) {
        // 不在这里 resolve，等待 onabort；若环境只派发 onerror，则稍后由安全超时处理。
      }
    };

    // 同步地把全部删除请求排队到同一个事务。
    for (const item of plan.items) {
      try {
        store.delete(item.key);
      } catch (err) {
        // 例如键类型非法（演示中不会发生）：主动中止以保证不留半删。
        injected = true;
        try {
          tx.abort();
        } catch {
          /* 事件循环仍会派发 abort */
        }
        onLog?.(`删除 ${displayKey(item.key)} 的请求被拒绝：${err?.message || err}，事务中止`);
        continue;
      }
      onLog?.(`同一事务内排队 delete(${displayKey(item.key)})`);

      if (injectAbortAtKeyId && item.keyId === injectAbortAtKeyId) {
        injected = true;
        onLog?.(`故障注入：在键 ${displayKey(item.key)} 处调用 tx.abort()，整笔事务回滚`);
        try {
          tx.abort();
        } catch (err) {
          onLog?.(`tx.abort() 抛出：${err?.message || err}`);
        }
        break;
      }
    }

    // 防御：空计划不应进入删除；若进入则直接按无操作提交处理。
    if (plan.items.length === 0) {
      finish({ committed: true, aborted: false, injected: false, keys: [], error: null });
    }
  });
}

function errorInfo(err) {
  if (!err) return null;
  return { name: err.name || 'Error', message: err.message || String(err) };
}

/** 对比删除后读取的条目与计划，返回每个计划键的存活状态（提交后核验用）。 */
export function verifyDeletion(plan, entriesAfter) {
  const afterById = new Map(entriesAfter.map((e) => [keyId(e.key), e]));
  const stillPresent = [];
  const deleted = [];
  for (const item of plan.items) {
    if (afterById.has(item.keyId)) stillPresent.push(item.key);
    else deleted.push(item.key);
  }
  const plannedIdSet = new Set(plan.items.map((i) => i.keyId));
  const survivorsOutsidePlan = entriesAfter.filter((e) => !plannedIdSet.has(keyId(e.key))).map((e) => e.key);
  return { allDeleted: stillPresent.length === 0, deleted, stillPresent, survivorsOutsidePlan };
}

/** 供界面/测试使用：构造一个带时间戳的日志行。 */
export function logLine(message, level = 'info') {
  return { at: new Date().toISOString(), level, message };
}
