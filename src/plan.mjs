// 清除计划引擎：预览 -> 重验 -> 单事务删除。
// 全部基于标准 IndexedDB API 编写，浏览器使用原生实现，
// Node 测试通过 fake-indexeddb 注入同一接口，业务代码零分叉。

import { digestValue, fingerprintValue, keyToString } from './hash.mjs';
import { compareKeys, matchCondition } from './keys.mjs';

const REQUEST_TIMEOUT_MS = 15000;

function openDB(name, { version, onBlocked, onUpgrading, timeoutMs = REQUEST_TIMEOUT_MS } = {}) {
  return new Promise((resolve, reject) => {
    const args = version === undefined ? [name] : [name, version];
    const req = indexedDB.open(...args);
    let settled = false;
    const timer = setTimeout(() => {
      if (settled) return;
      settled = true;
      try { req.result?.close(); } catch { /* 尚未建立 */ }
      reject(new Error('打开数据库超时（可能被其它标签阻塞）'));
    }, timeoutMs);
    req.onblocked = (event) => onBlocked?.(event);
    req.onupgradeneeded = (event) => onUpgrading?.(event);
    req.onsuccess = () => {
      if (settled) {
        try { req.result.close(); } catch { /* ignore */ }
        return;
      }
      settled = true;
      clearTimeout(timer);
      resolve(req.result);
    };
    req.onerror = () => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      reject(req.error || new Error('打开数据库失败'));
    };
  });
}

function getAllRecords(store) {
  return new Promise((resolve, reject) => {
    const rows = [];
    const req = store.openCursor();
    req.onsuccess = () => {
      const cursor = req.result;
      if (!cursor) {
        resolve(rows);
        return;
      }
      rows.push({ key: cursor.key, value: cursor.value });
      cursor.continue();
    };
    req.onerror = () => reject(req.error || new Error('游标读取失败'));
  });
}

function readonlyTx(db, storeName) {
  const tx = db.transaction(storeName, 'readonly');
  return {
    tx,
    store: tx.objectStore(storeName),
    done: new Promise((resolve, reject) => {
      tx.oncomplete = () => resolve();
      tx.onerror = () => reject(tx.error || new Error('事务失败'));
      tx.onabort = () => reject(tx.error || new Error('事务已中止'));
    }),
  };
}

// 列出当前源下所有数据库名（标准 API；老版本浏览器降级为空数组由界面提示）。
export async function listDatabases() {
  if (typeof indexedDB.databases !== 'function') return [];
  return indexedDB.databases();
}

export async function getDatabaseInfo(name) {
  const db = await openDB(name);
  try {
    return { name: db.name, version: db.version, storeNames: [...db.objectStoreNames] };
  } finally {
    db.close();
  }
}

export async function scanStore(name, storeName) {
  const db = await openDB(name);
  try {
    const { store, done } = readonlyTx(db, storeName);
    const rows = await getAllRecords(store);
    await done;
    return { version: db.version, rows };
  } finally {
    db.close();
  }
}

// 生成清除预览：快照数据库版本、精确键集合，以及每个待删键的值摘要。
// 只对“此刻满足条件”的键做快照；确认时绝不重新执行条件查询，
// 因此预览之后新增的键即使也满足条件，也不会被纳入删除。
export async function buildPlan({ dbName, storeName, condition }) {
  const db = await openDB(dbName);
  try {
    const version = db.version;
    const { store, done } = readonlyTx(db, storeName);
    const rows = await getAllRecords(store);
    await done;

    const matched = rows.filter((row) => matchCondition(row.key, condition));
    matched.sort((a, b) => compareKeys(a.key, b.key));

    const entries = [];
    for (const row of matched) {
      entries.push({
        key: row.key,
        keyText: keyToString(row.key),
        digest: await digestValue(row.value),
        fingerprint: fingerprintValue(row.value),
      });
    }
    return {
      dbName,
      storeName,
      versionAtPreview: version,
      condition,
      createdAt: new Date().toISOString(),
      entries,
    };
  } finally {
    db.close();
  }
}

// 确认删除前的重验。返回 { ok: true } 或 { ok: false, reason, details }。
// 不重新跑条件，只逐项核对计划中的键：
//   1) 数据库版本必须与预览时一致（升级即中止）；
//   2) 计划中的键必须仍然存在；
//   3) 每个值的 SHA-256 摘要必须与预览一致（变化即中止）。
// 计划之外的键（含后来新增的）完全不参与判断，保持原样。
export async function verifyPlan(plan) {
  let db;
  try {
    db = await openDB(plan.dbName);
  } catch (error) {
    return { ok: false, reason: 'open-failed', message: error.message, details: [] };
  }
  try {
    if (db.version !== plan.versionAtPreview) {
      return {
        ok: false,
        reason: 'version-changed',
        message: `数据库版本已从 ${plan.versionAtPreview} 变为 ${db.version}（发生过升级），请重新生成预览`,
        details: [{ kind: 'version', expected: plan.versionAtPreview, actual: db.version }],
      };
    }
    if (!db.objectStoreNames.contains(plan.storeName)) {
      return {
        ok: false,
        reason: 'store-missing',
        message: `对象仓 ${plan.storeName} 已不存在，请重新生成预览`,
        details: [],
      };
    }
    const { store, done } = readonlyTx(db, plan.storeName);
    const current = new Map();
    for (const entry of plan.entries) {
      const req = store.get(entry.key);
      const value = await new Promise((resolve, reject) => {
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => reject(req.error);
      });
      current.set(entry.keyText, value);
    }
    await done;

    const details = [];
    for (const entry of plan.entries) {
      const value = current.get(entry.keyText);
      if (value === undefined) {
        details.push({ kind: 'missing', keyText: entry.keyText });
        continue;
      }
      const digest = await digestValue(value);
      if (digest !== entry.digest) {
        details.push({ kind: 'changed', keyText: entry.keyText, expected: entry.digest, actual: digest });
      }
    }
    if (details.length > 0) {
      return {
        ok: false,
        reason: 'value-changed',
        message: '计划中的键有变化（值被修改或已删除），为避免误删已停止，请重新生成预览',
        details,
      };
    }
    return { ok: true, version: db.version };
  } finally {
    db.close();
  }
}

// 在同一个读写事务内删除计划中的全部键。
// 事务具有原子性：任何一步失败都会整体回滚，不会留下半删结果。
// 删除前在同一事务内再做一次同步指纹校验，防止“重验之后、事务之前”的竞态写入。
export async function executePlan(plan, { faultInject = null } = {}) {
  const db = await openDB(plan.dbName);
  try {
    if (db.version !== plan.versionAtPreview) {
      throw new Error(`数据库版本已从 ${plan.versionAtPreview} 变为 ${db.version}，请重新生成预览`);
    }
    if (!db.objectStoreNames.contains(plan.storeName)) {
      throw new Error(`对象仓 ${plan.storeName} 已不存在，请重新生成预览`);
    }

    const tx = db.transaction(plan.storeName, 'readwrite');
    const completion = new Promise((resolve, reject) => {
      tx.oncomplete = () => resolve();
      tx.onerror = () => reject(tx.error || new Error('删除事务失败，已整体回滚'));
      tx.onabort = () => reject(tx.error || new Error('删除事务被中止，已整体回滚'));
    });
    // 主动 abort 后会在 await completion 之前抛错，这里先吸收 rejection，
    // 避免它成为未处理拒绝；正常路径的 await completion 行为不受影响。
    completion.catch(() => {});
    const store = tx.objectStore(plan.storeName);

    for (const entry of plan.entries) {
      // 同事务内读取当前值并比对同步指纹；不一致则主动中止整个事务。
      const getReq = store.get(entry.key);
      const value = await new Promise((resolve, reject) => {
        getReq.onsuccess = () => resolve(getReq.result);
        getReq.onerror = () => reject(getReq.error);
      });
      if (value === undefined || fingerprintValue(value) !== entry.fingerprint) {
        tx.abort();
        throw new Error(`键 ${entry.keyText} 在重验后发生变化，事务已中止且未删除任何记录`);
      }
      // 故障注入钩子：仅用于可重放的“事务失败/回滚”测试，正常界面不启用。
      if (faultInject && (await faultInject(entry, store, tx)) === 'abort') {
        tx.abort();
        throw new Error(`故障注入：删除 ${entry.keyText} 时中止，事务整体回滚`);
      }
      store.delete(entry.key);
    }
    await completion;
    return { deleted: plan.entries.map((e) => e.keyText) };
  } finally {
    db.close();
  }
}

// 一体化确认入口：先重验，通过才执行；任何不过都原样返回，不触碰数据。
export async function confirmPlan(plan, options = {}) {
  const verification = await verifyPlan(plan);
  if (!verification.ok) return { status: 'rejected', verification };
  try {
    const result = await executePlan(plan, options);
    return { status: 'deleted', result };
  } catch (error) {
    return { status: 'transaction-failed', error: error.message };
  }
}

// 删除整个数据库。其它标签仍持有连接时会触发 blocked：
// onBlocked 回调用于在界面显示阻塞来源；调用 cancel() 可取消等待，
// 取消后绝不报告“已清除”。
export function deleteDatabase(dbName, { onBlocked, timeoutMs = REQUEST_TIMEOUT_MS } = {}) {
  const req = indexedDB.deleteDatabase(dbName);
  let settled = false;
  let rejectCancel;
  const promise = new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      if (settled) return;
      settled = true;
      reject(new Error('删除数据库超时（可能被其它标签阻塞）'));
    }, timeoutMs);
    req.onblocked = (event) => onBlocked?.(event);
    req.onsuccess = () => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      resolve({ deleted: dbName });
    };
    req.onerror = () => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      reject(req.error || new Error('删除数据库失败'));
    };
    req.onupgradeneeded = () => {
      try { req.result?.close(); } catch { /* deleteDatabase 正常不会走到 */ }
    };
    // cancel() 通过这里让等待方立即收口；底层删除在其它标签释放前仍 blocked，
    // 数据库不会被删掉，因此不存在“取消了却已删除”的假报。
    rejectCancel = (error) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      reject(error);
    };
  });
  return {
    promise,
    cancel() {
      if (settled || !rejectCancel) return false;
      const error = new Error('已取消等待：其它标签仍持有数据库连接，数据库未删除');
      error.cancelled = true;
      rejectCancel(error);
      return true;
    },
  };
}

// 带版本升级的打开（演示“另一个标签阻塞升级”场景）。
// 返回 { dbPromise, cancel }：blocked 时界面可显示来源并取消等待。
export function openWithUpgrade(dbName, version, { onBlocked, onUpgrading, timeoutMs = REQUEST_TIMEOUT_MS } = {}) {
  const req = indexedDB.open(dbName, version);
  let settled = false;
  let rejectCancel;
  const dbPromise = new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      if (settled) return;
      settled = true;
      try { req.result?.close(); } catch { /* ignore */ }
      reject(new Error('升级等待超时（其它标签未释放连接）'));
    }, timeoutMs);
    req.onblocked = (event) => onBlocked?.(event);
    req.onupgradeneeded = (event) => onUpgrading?.(event);
    req.onsuccess = () => {
      if (settled) {
        try { req.result.close(); } catch { /* ignore */ }
        return;
      }
      settled = true;
      clearTimeout(timer);
      resolve(req.result);
    };
    req.onerror = () => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      reject(req.error || new Error('升级打开失败'));
    };
    rejectCancel = (error) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      // 若连接已建立则立即关闭，避免本侧也成为新的阻塞者
      try { req.result?.close(); } catch { /* blocked 时尚无 result */ }
      reject(error);
    };
  });
  return {
    dbPromise,
    cancel() {
      if (settled || !rejectCancel) return false;
      const error = new Error('已取消等待升级：其它标签仍持有旧版本连接，未做任何结构变更');
      error.cancelled = true;
      rejectCancel(error);
      return true;
    },
  };
}
