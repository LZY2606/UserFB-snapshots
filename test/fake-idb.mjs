/**
 * fake-idb.mjs —— 仅供 test/checks.mjs 使用的最小 IndexedDB 语义垫片。
 *
 * 它不是 IndexedDB 的完整实现，只实现 storage-core.js 实际用到的接口面，
 * 但严格复刻了与本任务安全性质相关的事务语义：
 *  - 同一事务内的 delete 先记入日志（journal），事务 complete 时才落盘；
 *  - 事务 abort 时丢弃整个 journal -> 已排队的删除全部回滚，不存在半删；
 *  - 请求成功/事务事件以微任务异步派发，顺序与真实 IDB 一致；
 *  - 游标按字符串键升序遍历，continue 驱动下一条。
 *
 * 浏览器端的同一份 core.js 跑在真实 IndexedDB 上；本垫片让 Node 检查
 * 能够直接对「真实的计划/重验/单事务删除实现」做断言。
 */

export class FakeIDBError extends Error {
  constructor(message, name = 'Error') {
    super(message);
    this.name = name;
  }
}

class FakeRequest {
  constructor() {
    this.onsuccess = null;
    this.onerror = null;
    this.result = undefined;
    this.error = null;
  }
}

class FakeNameList {
  constructor(names) {
    this._names = names;
    this.length = names.length;
  }
  contains(name) {
    return this._names.includes(name);
  }
  item(index) {
    return this._names[index] ?? null;
  }
  [Symbol.iterator]() {
    return this._names[Symbol.iterator]();
  }
}

class FakeObjectStore {
  constructor(tx, name) {
    this.tx = tx;
    this.name = name;
  }

  delete(key) {
    const req = new FakeRequest();
    this.tx._stageDelete(this.name, key, req);
    return req;
  }

  put(value, key) {
    const req = new FakeRequest();
    this.tx._stagePut(this.name, key, value, req);
    return req;
  }

  get(key) {
    const req = new FakeRequest();
    queueMicrotask(() => {
      if (this.tx._state !== 'active') return;
      req.result = this.tx.db._stores[this.name]?.get(key) ?? undefined;
      req.onsuccess?.({ target: req });
    });
    return req;
  }

  count() {
    const req = new FakeRequest();
    queueMicrotask(() => {
      if (this.tx._state !== 'active') return;
      req.result = this.tx.db._stores[this.name]?.size ?? 0;
      req.onsuccess?.({ target: req });
    });
    return req;
  }

  openCursor() {
    const req = new FakeRequest();
    const map = this.tx.db._stores[this.name];
    const entries = [...(map ? map.entries() : [])].sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
    let index = 0;

    const advance = () => {
      if (this.tx._state !== 'active') return;
      if (index >= entries.length) {
        req.result = null;
        req.onsuccess?.({ target: req });
        this.tx._cursorFinished();
        return;
      }
      const [key, value] = entries[index++];
      const cursor = {
        key,
        value,
        continue: () => queueMicrotask(advance),
      };
      req.result = cursor;
      req.onsuccess?.({ target: req });
    };
    queueMicrotask(advance);
    return req;
  }
}

class FakeTransaction {
  constructor(db, storeNames, mode) {
    this.db = db;
    this.names = Array.isArray(storeNames) ? storeNames.slice() : [storeNames];
    this.mode = mode;
    this.oncomplete = null;
    this.onabort = null;
    this.onerror = null;
    this.error = null;
    this._state = 'active'; // active -> complete | aborted
    this._pending = 0;
    this._journal = [];
  }

  objectStore(name) {
    if (!this.db.objectStoreNames.contains(name)) {
      throw new FakeIDBError(`NotFoundError: object store '${name}' does not exist`, 'NotFoundError');
    }
    return new FakeObjectStore(this, name);
  }

  abort(error) {
    if (this._state !== 'active') return;
    this._state = 'aborted';
    this.error =
      error instanceof Error ? error : new FakeIDBError('The transaction was aborted', 'AbortError');
    queueMicrotask(() => {
      try {
        this.onabort?.({ target: this });
      } catch (err) {
        queueMicrotask(() => {
          throw err;
        });
      }
    });
  }

  _stageDelete(storeName, key, req) {
    this._pending += 1;
    this._journal.push({ op: 'delete', store: storeName, key });
    queueMicrotask(() => {
      if (this._state !== 'active') return;
      req.result = undefined;
      req.onsuccess?.({ target: req });
      this._requestFinished();
    });
  }

  _stagePut(storeName, key, value, req) {
    this._pending += 1;
    this._journal.push({ op: 'put', store: storeName, key, value });
    queueMicrotask(() => {
      if (this._state !== 'active') return;
      req.result = key;
      req.onsuccess?.({ target: req });
      this._requestFinished();
    });
  }

  _requestFinished() {
    this._pending -= 1;
    if (this._pending === 0) queueMicrotask(() => this._commit());
  }

  _commit() {
    if (this._state !== 'active') return;
    this._state = 'complete';
    for (const entry of this._journal) {
      const map = this.db._stores[entry.store];
      if (!map) continue;
      if (entry.op === 'delete') map.delete(entry.key);
      else map.set(entry.key, entry.value);
    }
    queueMicrotask(() => {
      try {
        this.oncomplete?.({ target: this });
      } catch (err) {
        queueMicrotask(() => {
          throw err;
        });
      }
    });
  }

  _cursorFinished() {
    if (this._state !== 'active') return;
    this._state = 'complete';
    queueMicrotask(() => {
      try {
        this.oncomplete?.({ target: this });
      } catch (err) {
        queueMicrotask(() => {
          throw err;
        });
      }
    });
  }
}

/**
 * 创建一个伪 IDBDatabase。
 * @param {object} opts
 * @param {number} [opts.version=1]
 * @param {Record<string, Map|Iterable>} [opts.stores] 仓名 -> Map 或 [k,v] 可迭代
 */
export function createFakeDatabase({ version = 1, stores = {} } = {}) {
  const _stores = {};
  for (const [name, source] of Object.entries(stores)) {
    _stores[name] = source instanceof Map ? new Map(source) : new Map(source || []);
  }
  return {
    version,
    objectStoreNames: new FakeNameList(Object.keys(_stores)),
    _stores,
    transaction(storeNames, mode = 'readonly') {
      return new FakeTransaction(this, storeNames, mode);
    },
    close() {
      /* no-op */
    },
  };
}

/** 模拟「另一个标签」直接提交写入（测试中通过共享底层 Map 制造竞态变化）。 */
export function otherTabPut(db, storeName, key, value) {
  db._stores[storeName].set(key, value);
}

export function otherTabDelete(db, storeName, key) {
  db._stores[storeName].delete(key);
}

export function otherTabUpgrade(db, newVersion) {
  db.version = newVersion;
}
