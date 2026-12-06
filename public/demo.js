/**
 * demo.js —— 本应用自有的同源演示 IndexedDB 的建库/迁移/播种。
 * 只操作固定名称 DEMO_DB_NAME，数据全部是可识别的测试会话样例。
 */

import { DEMO_DB_NAME, DEMO_SCHEMA_VERSION } from './core.js';

/**
 * 版本迁移：
 *  v0 -> v1：创建 events / sessions / kv 三个对象仓（均使用应用提供的字符串键）
 *  v1 -> v2：新增 audit 仓，并为 events 建 by_session 索引
 *  v2+     ：仅抬版本（演练「库升级使旧预览失效」），不再改结构
 * 每次升级都由真实的 indexedDB.open(name, version) + upgradeneeded 驱动，
 * 因此会真实经历 blocked / versionchange 多标签语义。
 */
export function applyUpgrade(db, oldVersion, tx) {
  if (oldVersion < 1) {
    if (!db.objectStoreNames.contains('events')) {
      const events = db.createObjectStore('events');
      events.createIndex('by_session', 'sessionId', { unique: false });
    }
    if (!db.objectStoreNames.contains('sessions')) {
      db.createObjectStore('sessions');
    }
    if (!db.objectStoreNames.contains('kv')) {
      db.createObjectStore('kv');
    }
  }
  if (oldVersion < 2) {
    if (!db.objectStoreNames.contains('audit')) {
      db.createObjectStore('audit');
    }
    const events = tx?.objectStore?.('events');
    if (events && !events.indexNames.contains('by_session')) {
      events.createIndex('by_session', 'sessionId', { unique: false });
    }
  }
}

/** 以当前版本打开任意同源库（不触发升级）。 */
export function openPlainDb(name) {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(name);
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error || new Error(`打开数据库 ${name} 失败`));
  });
}

/** 打开演示库到指定版本（默认当前模式版本）。返回原始 IDB 连接。 */
export function openDemoDb(version = DEMO_SCHEMA_VERSION) {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(DEMO_DB_NAME, version);
    request.onupgradeneeded = (event) => {
      applyUpgrade(request.result, event.oldVersion, request.transaction);
    };
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error || new Error('打开演示库失败'));
  });
}

/**
 * 带完整升级事件信息的打开：供需要处理 blocked/upgradeneeded 的演练按钮使用。
 * hooks: { onBlocked, onUpgradeNeeded(event, request) }
 */
export function openDemoDbWithHooks(version, hooks = {}) {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(DEMO_DB_NAME, version);
    request.onupgradeneeded = (event) => {
      applyUpgrade(request.result, event.oldVersion, request.transaction);
      hooks.onUpgradeNeeded?.(event, request);
    };
    request.onblocked = (event) => hooks.onBlocked?.(event, request);
    request.onsuccess = () => resolve({ db: request.result, request });
    request.onerror = () => reject(request.error || new Error('打开演示库失败'));
  });
}

/** 固定种子数据：两个测试会话 + kv 用例键 a/b（与 materials/cases.json 对应）。 */
export function buildSeedData(now = new Date()) {
  const iso = now.toISOString();
  return {
    sessions: [
      ['session:s1', { id: 's1', title: '测试会话 S1（待清除）', createdAt: iso, owner: 'engineer' }],
      ['session:s2', { id: 's2', title: '测试会话 S2（另一标签，保留）', createdAt: iso, owner: 'engineer' }],
    ],
    events: [
      ['session:s1:e1', { key: 'session:s1:e1', sessionId: 's1', seq: 1, type: 'session.start', payload: 's1 started', createdAt: iso }],
      ['session:s1:e2', { key: 'session:s1:e2', sessionId: 's1', seq: 2, type: 'note', payload: 's1 checkpoint', createdAt: iso }],
      ['session:s1:e3', { key: 'session:s1:e3', sessionId: 's1', seq: 3, type: 'heartbeat', payload: 's1 alive', createdAt: iso }],
      ['session:s2:e1', { key: 'session:s2:e1', sessionId: 's2', seq: 1, type: 'session.start', payload: 's2 started', createdAt: iso }],
      ['session:s2:e2', { key: 'session:s2:e2', sessionId: 's2', seq: 2, type: 'note', payload: 's2 checkpoint', createdAt: iso }],
    ],
    // 抽象用例 normal/counterexample/recovery 的直接对应键。
    kv: [
      ['a', 'a:v1'],
      ['b', 'b:v1'],
    ],
  };
}

/**
 * 初始化/重置演示数据：确保 schema 为最新，然后在各仓内清空并写入固定种子。
 * 清空+播种各自使用独立事务；这是「重置演示环境」，与清除计划流程无关。
 */
export async function seedDemoDatabase({ onLog = () => {} } = {}) {
  // 若演练已把库升级到高于 DEMO_SCHEMA_VERSION，open(name, 2) 会 VersionError；
  // 此时按当前版本打开即可——播种只清空/写入固定仓，不依赖版本号。
  let db;
  try {
    db = await openDemoDb(DEMO_SCHEMA_VERSION);
  } catch (err) {
    if (err?.name === 'VersionError') {
      onLog(`库当前版本高于模式版本 v${DEMO_SCHEMA_VERSION}，按当前版本打开进行重置`);
      db = await openPlainDb(DEMO_DB_NAME);
    } else {
      throw err;
    }
  }
  try {
    const seed = buildSeedData();
    for (const [storeName, rows] of Object.entries(seed)) {
      await new Promise((resolve, reject) => {
        const tx = db.transaction(storeName, 'readwrite');
        const store = tx.objectStore(storeName);
        store.clear();
        for (const [key, value] of rows) store.put(value, key);
        tx.oncomplete = () => resolve();
        tx.onabort = () => reject(tx.error || new Error(`播种 ${storeName} 被中止`));
        tx.onerror = () => reject(tx.error);
      });
      onLog(`已重置对象仓 ${storeName}：写入 ${rows.length} 条种子记录`);
    }
    onLog(`演示数据就绪：库 ${DEMO_DB_NAME} v${db.version}`);
    return db;
  } finally {
    db.close();
  }
}

/** 读取各仓键数量，供页面状态展示。 */
export async function demoCounts(db) {
  const names = [...db.objectStoreNames];
  const counts = {};
  for (const name of names) {
    counts[name] = await new Promise((resolve, reject) => {
      const tx = db.transaction(name, 'readonly');
      const req = tx.objectStore(name).count();
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => reject(req.error);
      tx.onabort = () => reject(tx.error);
    });
  }
  return counts;
}
