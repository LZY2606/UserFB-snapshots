// 应用检查：normal / counterexample / recovery 三组，均调用 src/ 下的真实实现。
// Node 环境没有原生 IndexedDB，这里注入 fake-indexeddb 的标准实现；
// 浏览器中加载同一份 src/ 代码时使用浏览器原生 indexedDB，业务代码无分叉。

import { IDBFactory } from 'fake-indexeddb';
import {
  buildPlan,
  confirmPlan,
  verifyPlan,
  executePlan,
  deleteDatabase,
  openWithUpgrade,
  scanStore,
} from '../src/plan.mjs';
import { matchCondition, compareKeys } from '../src/keys.mjs';
import { digestValue } from '../src/hash.mjs';
import { runServerChecks } from './server.test.mjs';

function freshIDB() {
  globalThis.indexedDB = new IDBFactory();
}

function openRaw(name, version, upgrade) {
  return new Promise((resolve, reject) => {
    const req = indexedDB.open(name, version);
    req.onupgradeneeded = () => upgrade(req.result, req.transaction);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
}

async function setupDB(name, seed, store = 'sessions', version = 1) {
  const db = await openRaw(name, version, (d) => {
    if (!d.objectStoreNames.contains(store)) d.createObjectStore(store);
  });
  await new Promise((resolve, reject) => {
    const tx = db.transaction(store, 'readwrite');
    for (const [key, value] of Object.entries(seed)) tx.objectStore(store).put(value, key);
    tx.oncomplete = resolve;
    tx.onerror = () => reject(tx.error);
    tx.onabort = () => reject(tx.error);
  });
  return db;
}

async function keysOf(name, store = 'sessions') {
  const { rows } = await scanStore(name, store);
  return rows.map((r) => r.key);
}

async function valueOf(name, key, store = 'sessions') {
  const db = await openRaw(name);
  try {
    return await getVia(db, key, store);
  } finally {
    db.close();
  }
}

// 通过“指定连接”读取：模拟另一个仍打开的标签查看自己的数据，
// 避免在删库请求阻塞排队时再开新连接（真实浏览器里新 open 也会排队阻塞）。
async function getVia(db, key, store) {
  return new Promise((resolve, reject) => {
    const tx = db.transaction(store);
    const req = tx.objectStore(store).get(key);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
}

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

export const checks = [
  {
    // 正常路径：预览只快照计划内的键；确认时不重跑条件，
    // 第二个标签后来新增的键即使满足同样条件也必须保留。
    name: 'normal',
    async run(c) {
      freshIDB();
      const dbName = 'normal-demo';
      const store = 'sessions';
      await setupDB(dbName, { a: { tag: 'session-a', v: 1 } }, store);

      // 1) 预览：记录数据库版本与精确键集合（对应 cases.json 的 condition=all, planned=[a]）
      const plan = await buildPlan({ dbName, storeName: store, condition: { type: 'all' } });
      c.equal(plan.versionAtPreview, 1, '预览快照数据库版本为 1');
      c.equal(plan.entries.map((e) => e.key), ['a'], '预览精确键集合只有 a');
      c.ok(/^[0-9a-f]{64}$/.test(plan.entries[0].digest), '每个待删键记录 SHA-256 值摘要');

      // 2) 第二个“标签”（另一条连接）在预览之后新增 b
      const secondTab = await openRaw(dbName);
      await new Promise((resolve, reject) => {
        const tx = secondTab.transaction(store, 'readwrite');
        tx.objectStore(store).put({ tag: 'session-b', v: 9 }, 'b');
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
        tx.onabort = () => reject(tx.error);
      });

      // 3) 确认删除：不得重新执行 all 条件把 b 纳入
      const outcome = await confirmPlan(plan);
      c.equal(outcome.status, 'deleted', '计划通过重验并完成删除');
      c.equal(outcome.result.deleted, ['s:a'], '删除清单严格等于预览键集合');
      c.equal(await keysOf(dbName, store), ['b'], '只删计划中的 a，后来新增的 b 保持原样');
      const bValue = await valueOf(dbName, 'b', store);
      c.equal(bValue, { tag: 'session-b', v: 9 }, 'b 的内容未被触碰');
      secondTab.close();

      // 4) 范围条件：只快照范围内键，范围外与新增键同样保留
      const rangeDB = 'range-demo';
      await setupDB(rangeDB, { a: 1, b: 2, c: 3 }, store);
      const rangePlan = await buildPlan({
        dbName: rangeDB,
        storeName: store,
        condition: { type: 'range', lower: 'a', upper: 'b' },
      });
      c.equal(
        rangePlan.entries.map((e) => e.key),
        ['a', 'b'],
        '闭区间条件只选中 a 与 b',
      );
      const writer = await openRaw(rangeDB);
      await new Promise((resolve, reject) => {
        const tx = writer.transaction(store, 'readwrite');
        tx.objectStore(store).put(4, 'd');
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
      });
      const rangeOutcome = await confirmPlan(rangePlan);
      c.equal(rangeOutcome.status, 'deleted', '范围计划删除成功');
      c.equal(await keysOf(rangeDB, store), ['c', 'd'], '范围外的 c 与新增的 d 均保留');
      writer.close();

      // 5) 多标签阻塞：另一个标签持有连接时，删库/升级进入 blocked，
      //    界面可取消等待且绝不假报已清除。
      const deleteHolder = await setupDB('block-demo', { keep: { v: 1 } }, store);
      let deleteBlocked = false;
      const del = deleteDatabase('block-demo', { onBlocked: () => { deleteBlocked = true; } });
      await sleep(40);
      c.ok(deleteBlocked, '删库被仍持有连接的标签阻塞时触发 blocked 事件');
      const cancelled = del.cancel();
      c.ok(cancelled, '取消等待返回 true');
      let cancelError = null;
      try {
        await del.promise;
      } catch (error) {
        cancelError = error;
      }
      c.ok(cancelError?.cancelled === true, '取消后等待方收到取消错误而非成功');
      c.equal(await getVia(deleteHolder, 'keep', store), { v: 1 }, '取消后数据库与数据仍然存在，未假报清除');
      deleteHolder.close();

      const upgradeHolder = await setupDB('upgrade-demo', { keep: { v: 1 } }, store);
      let upgradeBlocked = false;
      const upgrade = openWithUpgrade('upgrade-demo', 2, { onBlocked: () => { upgradeBlocked = true; } });
      await sleep(40);
      c.ok(upgradeBlocked, '版本升级被另一标签阻塞时触发 blocked 事件');
      upgrade.cancel();
      let upError = null;
      try {
        await upgrade.dbPromise;
      } catch (error) {
        upError = error;
      }
      c.ok(upError?.cancelled === true, '升级等待可取消');
      c.equal(upgradeHolder.version, 1, '取消升级后数据库版本仍为 1，未发生结构变更');
      c.equal(await getVia(upgradeHolder, 'keep', store), { v: 1 }, '取消升级后原数据完整可读');
      upgradeHolder.close();

      // 6) 纯函数层面的条件/比较断言
      c.ok(matchCondition('a', { type: 'all' }), 'all 条件匹配任意键');
      c.ok(!matchCondition('z', { type: 'keys', values: ['a'] }), '精确键条件不匹配计划外键');
      c.equal(compareKeys('a', 'b') < 0, true, 'IndexedDB 键序：a < b');

      // 7) 后端只读：静态服务可用，但任何删除类 HTTP 方法一律被拒
      await runServerChecks(c);
    },
  },

  {
    // 反例：预览后待删值被修改，或数据库发生升级，确认必须停下要求重新预览，
    // 计划内键一个都不能删。
    name: 'counterexample',
    async run(c) {
      freshIDB();
      const dbName = 'change-demo';
      const store = 'sessions';
      await setupDB(dbName, { a: { v: 'v1' } }, store);

      const plan = await buildPlan({ dbName, storeName: store, condition: { type: 'keys', values: ['a'] } });
      const plannedHash = plan.entries[0].digest;
      c.ok(plannedHash.length === 64, '预览记录 a:v1 的值摘要');

      // 第二个标签把 a 从 v1 改成 v2（对应 cases.json: planned a:v1 / current a:v2）
      const writer = await openRaw(dbName);
      await new Promise((resolve, reject) => {
        const tx = writer.transaction(store, 'readwrite');
        tx.objectStore(store).put({ v: 'v2' }, 'a');
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
        tx.onabort = () => reject(tx.error);
      });
      writer.close();

      const currentHash = await digestValue({ v: 'v2' });
      c.ok(currentHash !== plannedHash, 'a:v2 的摘要与预览摘要不同');

      const verification = await verifyPlan(plan);
      c.equal(verification.ok, false, '值变化后重验不通过');
      c.equal(verification.reason, 'value-changed', '返回 value-changed 原因');
      c.equal(verification.details[0].keyText, 's:a', '定位到发生变化的键 a');

      const outcome = await confirmPlan(plan);
      c.equal(outcome.status, 'rejected', '一体化确认拒绝执行删除');
      c.equal(await valueOf(dbName, 'a', store), { v: 'v2' }, 'a 未被删除，新值完整保留');
      c.equal(await keysOf(dbName, store), ['a'], '没有任何记录被清除');

      // 数据库升级同样必须拦截
      const verDB = 'version-demo';
      const verSeed = await setupDB(verDB, { x: 1 }, store);
      const verPlan = await buildPlan({ dbName: verDB, storeName: store, condition: { type: 'all' } });
      verSeed.close(); // 释放连接，允许另一条连接执行版本升级
      const upgraded = await openRaw(verDB, 2, (d) => {
        if (!d.objectStoreNames.contains('extra')) d.createObjectStore('extra');
      });
      upgraded.close();
      const verCheck = await verifyPlan(verPlan);
      c.equal(verCheck.ok, false, '数据库升级后重验不通过');
      c.equal(verCheck.reason, 'version-changed', '返回 version-changed 原因');
      const verOutcome = await confirmPlan(verPlan);
      c.equal(verOutcome.status, 'rejected', '升级后确认流程拒绝删除');
      c.equal(await valueOf(verDB, 'x', store), 1, '升级拦截下原有数据保持不变');

      // 键被另一标签直接删掉：重验报 missing 而不是静默跳过
      const missDB = 'missing-demo';
      await setupDB(missDB, { a: 1, b: 2 }, store);
      const missPlan = await buildPlan({
        dbName: missDB,
        storeName: store,
        condition: { type: 'keys', values: ['a', 'b'] },
      });
      const remover = await openRaw(missDB);
      await new Promise((resolve, reject) => {
        const tx = remover.transaction(store, 'readwrite');
        tx.objectStore(store).delete('a');
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
      });
      remover.close();
      const missCheck = await verifyPlan(missPlan);
      c.equal(missCheck.ok, false, '计划键缺失时重验不通过');
      c.equal(missCheck.details.some((d) => d.kind === 'missing' && d.keyText === 's:a'), true, '报出缺失键 a');
      c.equal(await keysOf(missDB, store), ['b'], '缺失场景下 b 也不允许被连带删除');
    },
  },

  {
    // 恢复：同一对象仓的删除必须在单个读写事务内完成，
    // 任一步失败（含故障注入与重验后的竞态写入）整体回滚，不保留半删结果。
    name: 'recovery',
    async run(c) {
      freshIDB();
      const dbName = 'rollback-demo';
      const store = 'sessions';
      const holder = await setupDB(dbName, { a: { v: 1 }, b: { v: 2 } }, store);

      const plan = await buildPlan({
        dbName,
        storeName: store,
        condition: { type: 'keys', values: ['a', 'b'] },
      });
      c.equal(plan.entries.map((e) => e.key), ['a', 'b'], '预览计划删除 a 与 b');

      // 统计 executePlan 实际开启的读写事务数量（原型插桩，用后还原）
      const proto = Object.getPrototypeOf(holder);
      const originalTransaction = proto.transaction;
      let readwriteTxCount = 0;
      proto.transaction = function (...args) {
        if (args[1] === 'readwrite') readwriteTxCount += 1;
        return originalTransaction.apply(this, args);
      };

      // 故障注入：删除 b 时中止事务（对应 cases.json fail_on=b）
      const outcome = await confirmPlan(plan, {
        faultInject: (entry) => (entry.key === 'b' ? 'abort' : null),
      });
      proto.transaction = originalTransaction;

      c.equal(readwriteTxCount, 1, '同一对象仓的全部删除只使用一个读写事务');
      c.equal(outcome.status, 'transaction-failed', '事务失败返回事务失败状态而非成功');
      c.ok(/回滚|中止/.test(outcome.error), '错误信息说明事务已回滚/中止');
      c.equal(await keysOf(dbName, store), ['a', 'b'], '回滚后 a 与 b 均保留，无半删结果');
      c.equal(await valueOf(dbName, 'a', store), { v: 1 }, '回滚后 a 的值不变');
      c.equal(await valueOf(dbName, 'b', store), { v: 2 }, '回滚后 b 的值不变');

      // 重验之后、删除事务之前发生竞态写入：同事务指纹校验拦截并整体中止
      const raceDB = 'race-demo';
      await setupDB(raceDB, { a: { v: 1 }, b: { v: 2 } }, store);
      const racePlan = await buildPlan({
        dbName: raceDB,
        storeName: store,
        condition: { type: 'keys', values: ['a', 'b'] },
      });
      const racer = await openRaw(raceDB);
      await new Promise((resolve, reject) => {
        const tx = racer.transaction(store, 'readwrite');
        tx.objectStore(store).put({ v: 'changed' }, 'a');
        tx.oncomplete = resolve;
        tx.onerror = () => reject(tx.error);
        tx.onabort = () => reject(tx.error);
      });
      racer.close();
      let raceError = null;
      try {
        await executePlan(racePlan);
      } catch (error) {
        raceError = error;
      }
      c.ok(raceError !== null, '竞态写入后执行删除抛出错误');
      c.equal(await keysOf(raceDB, store), ['a', 'b'], '竞态拦截下两个键都保留');
      c.equal(await valueOf(raceDB, 'a', store), { v: 'changed' }, '竞态写入的新值原样保留');
      c.equal(await valueOf(raceDB, 'b', store), { v: 2 }, '未参与变化的 b 也未被删除');

      // 无故障时同一事务正常提交，计划内键全部删除
      const okOutcome = await confirmPlan(plan);
      c.equal(okOutcome.status, 'deleted', '故障消除后同一计划可重新确认并删除');
      c.equal(await keysOf(dbName, store), [], '计划内键全部清除');
      holder.close();
    },
  },
];
