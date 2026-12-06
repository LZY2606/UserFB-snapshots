/**
 * test/checks.mjs —— 任务入口 task_support/run-checks.mjs 执行的真实实现检查。
 *
 * 导出 checks 数组，固定三组：normal / counterexample / recovery，
 * 与 materials/cases.json 的三个抽象用例一一对应，并调用前端共用的
 * 真实核心实现 ../public/core.js（计划冻结、摘要重验、单事务删除）。
 * 浏览器端的等价演示由 scripts/replay-cdp.mjs 与 REPLAY.md 提供。
 */

import { createFakeDatabase, otherTabPut, otherTabDelete, otherTabUpgrade } from './fake-idb.mjs';
import {
  DEMO_DB_NAME,
  createPlan,
  revalidatePlan,
  readEntries,
  deletePlanInTransaction,
  digestValue,
  keyMatchesCondition,
} from '../public/core.js';

function kvDatabase(rows, version = 1) {
  return createFakeDatabase({ version, stores: { kv: new Map(rows) } });
}

function eventsDatabase(rows, version = 1) {
  return createFakeDatabase({ version, stores: { events: new Map(rows) } });
}

export const checks = [
  /* ---------------------------------------------------------------- */
  /* normal：只删计划中的 a，预览后新增的 b 保留（含同前缀竞态加强）     */
  /* ---------------------------------------------------------------- */
  {
    name: 'normal',
    async run(c) {
      // 对应 cases.json: planned_keys=["a"], later_added="b", condition="all"
      const db = kvDatabase([['a', 'a:v1']]);
      const condition = { kind: 'all' };

      c.ok(keyMatchesCondition('a', condition), 'all 条件应匹配键 a');

      const plan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: db.version,
        storeName: 'kv',
        condition,
        entries: await readEntries(db, 'kv'),
      });
      c.equal(plan.items.map((i) => i.key), ['a'], '预览必须冻结精确键集合 [a]');
      c.equal(plan.dbVersion, 1, '计划必须记录预览时数据库版本 1');
      c.equal(plan.items[0].digest, await digestValue('a:v1'), '计划必须记录 a:v1 的值摘要');

      // 另一个标签在预览之后新增 b（即使它也满足 all 条件，也不在冻结集合里）。
      otherTabPut(db, 'kv', 'b', 'b:v1');

      const revalidation = await revalidatePlan(plan, {
        dbVersion: db.version,
        entries: await readEntries(db, 'kv'),
      });
      c.ok(revalidation.ok, '仅新增计划外键时重验应通过');
      c.equal(revalidation.changed.length, 0, '计划内键没有任何变化');

      const deletion = await deletePlanInTransaction(db, 'kv', plan, { onLog: () => {} });
      c.ok(deletion.committed, '同一事务删除应提交');

      const after = await readEntries(db, 'kv');
      c.equal(after.map((e) => e.key), ['b'], '只删除计划中的 a，后来新增的 b 必须保留');
      c.equal(after.map((e) => e.value), ['b:v1'], '保留的 b 值不变');

      // 加强竞态：新增键与条件同前缀（session:s1:late 匹配 session:s1:），
      // 证明确认阶段不会重新执行条件而扩大删除范围。
      const events = eventsDatabase([
        ['session:s1:e1', { sessionId: 's1', seq: 1 }],
        ['session:s1:e2', { sessionId: 's1', seq: 2 }],
        ['session:s2:e1', { sessionId: 's2', seq: 1 }],
      ]);
      const prefix = { kind: 'prefix', prefix: 'session:s1:' };
      c.ok(keyMatchesCondition('session:s1:late', prefix), '迟到键确实满足同一前缀条件');

      const prefixPlan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: events.version,
        storeName: 'events',
        condition: prefix,
        entries: await readEntries(events, 'events'),
      });
      c.equal(
        prefixPlan.items.map((i) => i.key),
        ['session:s1:e1', 'session:s1:e2'],
        '前缀预览只冻结当时的两个 s1 键',
      );

      otherTabPut(events, 'events', 'session:s1:late', { sessionId: 's1', seq: 99 });
      const prefixRev = await revalidatePlan(prefixPlan, {
        dbVersion: events.version,
        entries: await readEntries(events, 'events'),
      });
      c.ok(prefixRev.ok, '新增同前缀计划外键不影响计划内摘要校验');

      const prefixDelete = await deletePlanInTransaction(events, 'events', prefixPlan);
      c.ok(prefixDelete.committed, '前缀计划的单事务删除应提交');
      const survivors = (await readEntries(events, 'events')).map((e) => e.key);
      c.equal(survivors, ['session:s1:late', 'session:s2:e1'], '同前缀迟到键与其它会话键均保持原样');
    },
  },

  /* ---------------------------------------------------------------- */
  /* counterexample：a:v1 -> a:v2，停止并要求新预览，a 不删；           */
  /* 另覆盖版本升级与键消失两种拦截                                      */
  /* ---------------------------------------------------------------- */
  {
    name: 'counterexample',
    async run(c) {
      // 对应 cases.json: planned_hash="a:v1", current_hash="a:v2"
      const db = kvDatabase([['a', 'a:v1']]);
      const plan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: 1,
        storeName: 'kv',
        condition: { kind: 'exact', keys: ['a'] },
        entries: await readEntries(db, 'kv'),
      });
      c.equal(plan.items[0].summary, 'a:v1', '预览记录的旧值摘要文本为 a:v1');
      c.equal(plan.items[0].digest, await digestValue('a:v1'), '计划摘要等于 a:v1 的 SHA-256');

      // 另一个标签把 a 改成 a:v2。
      otherTabPut(db, 'kv', 'a', 'a:v2');
      const rev = await revalidatePlan(plan, {
        dbVersion: 1,
        entries: await readEntries(db, 'kv'),
      });

      c.ok(!rev.ok, '待删值变化时重验必须失败');
      c.equal(rev.changed.length, 1, '恰好一个计划键发生变化');
      c.equal(rev.changed[0].kind, 'value', '变化类型为 value');
      c.equal(rev.changed[0].expectedSummary, 'a:v1', '保留预览旧值');
      c.equal(rev.changed[0].actualSummary, 'a:v2', '读到确认时新值');
      c.equal(rev.changed[0].actualDigest, await digestValue('a:v2'), '新值摘要应为 a:v2 哈希');

      // 控制器闸门语义：只有 rev.ok 才允许调用删除执行器。
      const controllerWouldDelete = rev.ok;
      c.ok(controllerWouldDelete === false, '重验失败时控制器必须停止，不得删除');
      c.equal(db._stores.kv.get('a'), 'a:v2', 'a 未被删除，仍为新值 a:v2');

      // 分支一：数据库版本升级（v1 -> v2），即使值没变也必须停下。
      const upgraded = kvDatabase([['a', 'a:v1']], 1);
      const versionPlan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: 1,
        storeName: 'kv',
        condition: { kind: 'all' },
        entries: await readEntries(upgraded, 'kv'),
      });
      otherTabUpgrade(upgraded, 2);
      const versionRev = await revalidatePlan(versionPlan, {
        dbVersion: upgraded.version,
        entries: await readEntries(upgraded, 'kv'),
      });
      c.ok(!versionRev.ok && !versionRev.versionOk, '库升级后版本校验失败');
      c.equal(versionRev.versionExpected, 1, '计划记录版本 1');
      c.equal(versionRev.versionActual, 2, '确认时版本为 2');
      c.equal(upgraded._stores.kv.get('a'), 'a:v1', '版本升级场景下不得执行删除');

      // 分支二：计划键被另一标签删除（值消失），同样按变化拦截。
      const removed = kvDatabase([['a', 'a:v1']]);
      const missingPlan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: 1,
        storeName: 'kv',
        condition: { kind: 'exact', keys: ['a'] },
        entries: await readEntries(removed, 'kv'),
      });
      otherTabDelete(removed, 'kv', 'a');
      const missingRev = await revalidatePlan(missingPlan, {
        dbVersion: 1,
        entries: await readEntries(removed, 'kv'),
      });
      c.ok(!missingRev.ok, '计划键消失时重验失败');
      c.equal(missingRev.changed[0].kind, 'missing', '变化类型标记为 missing');
    },
  },

  /* ---------------------------------------------------------------- */
  /* recovery：删除 [a,b]，在 b 处注入事务失败 -> 同仓事务回滚，          */
  /* a、b 均保留；关闭注入后同一计划可重试成功                            */
  /* ---------------------------------------------------------------- */
  {
    name: 'recovery',
    async run(c) {
      // 对应 cases.json: delete_keys=["a","b"], fail_on="b"
      const db = kvDatabase([['a', 'a:v1'], ['b', 'b:v1']]);
      const plan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: 1,
        storeName: 'kv',
        condition: { kind: 'exact', keys: ['a', 'b'] },
        entries: await readEntries(db, 'kv'),
      });
      c.equal(plan.items.map((i) => i.key), ['a', 'b'], '删除计划包含 a、b 且顺序确定');

      const failOnKeyId = plan.items.find((item) => item.key === 'b').keyId;
      const failed = await deletePlanInTransaction(db, 'kv', plan, {
        injectAbortAtKeyId: failOnKeyId,
        onLog: () => {},
      });

      c.ok(!failed.committed, '故障注入下事务不得提交');
      c.ok(failed.aborted, '执行结果标记为 aborted');
      c.ok(failed.injected, '确认走的是故障注入中止路径');
      c.equal(failed.error.name, 'AbortError', '中止错误名为 AbortError（与真实 IDB 一致）');

      const afterAbort = await readEntries(db, 'kv');
      c.equal(
        afterAbort.map((e) => [e.key, e.value]),
        [['a', 'a:v1'], ['b', 'b:v1']],
        '同一事务回滚后 a 和 b 均保留、值不变（失败不保留半删结果）',
      );

      // 回滚后数据与冻结摘要仍一致，说明同一计划可以安全重试。
      const recheck = await revalidatePlan(plan, {
        dbVersion: 1,
        entries: afterAbort,
      });
      c.ok(recheck.ok, '回滚后原计划重验仍通过，支持重试恢复');

      // 关闭故障注入，对同一冻结计划重新执行（UI 的「重新校验并清除」路径）。
      const retried = await deletePlanInTransaction(db, 'kv', plan, { onLog: () => {} });
      c.ok(retried.committed, '排除故障后重试应在单个事务内提交');
      const afterRetry = await readEntries(db, 'kv');
      c.equal(afterRetry.length, 0, '重试后 a、b 全部删除');

      // 对照组：没有故障时 [a,b] 一次事务原子删除。
      const clean = kvDatabase([['a', 'a:v1'], ['b', 'b:v1']]);
      const cleanPlan = await createPlan({
        dbName: DEMO_DB_NAME,
        dbVersion: 1,
        storeName: 'kv',
        condition: { kind: 'all' },
        entries: await readEntries(clean, 'kv'),
      });
      const cleanResult = await deletePlanInTransaction(clean, 'kv', cleanPlan);
      c.ok(cleanResult.committed, '正常路径事务提交');
      c.equal((await readEntries(clean, 'kv')).length, 0, '正常路径两个键同事务删除');
    },
  },
];

export default checks;
