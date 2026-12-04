// End-to-end checks against the real Go implementation. Each group drives the
// Go stdio driver (a separate OS process running the actual credstore state
// machine) and performs real assertions. The three group names are required by
// task_support/run-checks.mjs.
import {buildDriver, Driver} from './helpers/driver-client.mjs';

const bin = buildDriver();
const RESERVE_GATE = 'reserve';
const COMMIT_GATE = 'commit';

async function newSession() {
  const d = new Driver(bin);
  await d.call({op: 'reset', ttlMillis: 30000, gateTimeoutMillis: 30000});
  return d;
}

async function waitUntil(d, predicate, label, deadlineMs = 6000) {
  const start = Date.now();
  let last = null;
  while (Date.now() - start < deadlineMs) {
    last = await d.call({op: 'snapshot'});
    if (predicate(last)) return last;
    await new Promise((r) => setTimeout(r, 25));
  }
  throw new Error('timed out waiting for: ' + label + ' (last=' + JSON.stringify(last?.gates) + ')');
}

async function expectError(promise, expectedCode) {
  try {
    await promise;
  } catch (e) {
    return e;
  }
  throw new Error('expected error ' + expectedCode + ' but the call succeeded');
}

export const checks = [
  /* ---------------- normal: 正常路径与并发保留 ---------------- */
  {
    name: 'normal',
    async run(c) {
      const d = await newSession();
      try {
        const iss = await d.call({op: 'issue', action: 'read', resource: 'doc-42'});
        c.ok(iss.token.startsWith('oct1_') && iss.token.length > 40,
          '发行的凭证带前缀且足够长（随机不可猜）');
        c.ok(iss.digest && iss.digest !== iss.token, '服务端只保留与原凭证不同的摘要');

        // 两个不同请求并发保留，先都阻塞在 reserve 暂停点。
        await d.call({op: 'hold', gate: RESERVE_GATE});
        const r1 = d.send({
          op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r1',
        });
        const r2 = d.send({
          op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r2',
        });
        await waitUntil(d, (s) => s.gates.reserve.blocked === 2, '两个请求阻塞在 reserve 暂停点');
        await d.call({op: 'release', gate: RESERVE_GATE});

        const [out1, out2] = await Promise.allSettled([r1.promise, r2.promise]);
        const succeeded = [out1, out2].filter((x) => x.status === 'fulfilled');
        const conflicts = [out1, out2].filter(
          (x) => x.status === 'rejected' && x.reason.code === 'reservation_conflict');
        c.equal(succeeded.length, 1, '并发的两个不同请求至多一个保留成功');
        c.equal(conflicts.length, 1, '另一个请求收到 reservation_conflict');

        let snap = await d.call({op: 'snapshot'});
        c.equal(snap.effects, 0, '保留阶段效果账本必须为 0');
        c.equal(snap.credentials[0].status, 'reserved', '凭证处于 reserved 状态');
        c.ok(snap.credentials[0].requestId === 'r1' || snap.credentials[0].requestId === 'r2',
          '保留绑定到获胜请求 ID');

        // 获胜请求完成模拟操作并原子提交。
        const winner = snap.credentials[0].requestId;
        const result = await d.call({op: 'commit', token: iss.token, requestId: winner});
        c.equal(result.effectSeq, 1, '首次提交产生序号为 1 的效果');
        c.equal(result.action, 'read', '记账动作与凭证授权一致');
        c.equal(result.resource, 'doc-42', '记账资源与凭证授权一致');

        // 同请求重试（可能是响应丢失后的重试）返回同一结果，不重复记账。
        const retry = await d.call({op: 'commit', token: iss.token, requestId: winner});
        c.equal(retry.effectSeq, result.effectSeq, '同请求重试返回同一 effectSeq');
        c.equal(retry.committedAt, result.committedAt, '同请求重试返回同一提交时间');
        snap = await d.call({op: 'snapshot'});
        c.equal(snap.effects, 1, '重试不产生第二条效果');

        // 不同请求不能复用已消费凭证。
        const err = await expectError(
          d.call({op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r-other'}),
          'credential_exhausted');
        c.equal(err.code, 'credential_exhausted', '不同请求无法再次消费一次性凭证');

        // 快照与日志中任何位置都不出现原凭证。
        const dump = JSON.stringify(snap);
        c.ok(!dump.includes(iss.token), '管理员快照不含原凭证');
        c.ok(snap.log.every((e) => JSON.stringify(e).indexOf(iss.token) < 0),
          '服务端日志不出现原凭证');
      } finally {
        await d.close();
      }
    },
  },

  /* ---------------- counterexample: 撤销先于提交 / 越权 / 错误不泄密 ---------------- */
  {
    name: 'counterexample',
    async run(c) {
      const d = await newSession();
      try {
        const iss = await d.call({op: 'issue', action: 'read', resource: 'doc-42'});
        await d.call({
          op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r1',
        });

        // 把提交挂在原子提交点之前，让撤销确定性地先于提交落库。
        await d.call({op: 'hold', gate: COMMIT_GATE});
        const commit = d.send({op: 'commit', token: iss.token, requestId: 'r1'});
        await waitUntil(d, (s) => s.gates.commit.blocked === 1, '提交阻塞在 commit 暂停点');
        await d.call({op: 'revoke', credentialId: iss.id, reason: '演示撤销先于提交'});
        await d.call({op: 'release', gate: COMMIT_GATE});
        const err = await expectError(commit.promise, 'credential_revoked');
        c.equal(err.code, 'credential_revoked', '撤销先于提交时，挂起的提交被拒绝');

        const snap = await d.call({op: 'snapshot'});
        c.equal(snap.effects, 0, '撤销先于提交：效果账本保持 0，操作无任何效果');
        c.equal(snap.credentials[0].status, 'revoked', '凭证终态为 revoked');
        c.equal(snap.ledger.length, 0, '账本中没有追加任何条目');

        // 被撤销的凭证连新的保留也无法建立。
        const again = await expectError(
          d.call({op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r2'}),
          'credential_revoked');
        c.equal(again.code, 'credential_revoked', '撤销后新请求不能保留该凭证');

        // 凭证只授权指定资源上的指定动作。
        const wrongAction = await expectError(
          d.call({op: 'reserve', token: iss.token, action: 'delete', resource: 'doc-42', requestId: 'r3'}),
          'credential_revoked');
        c.ok(['credential_revoked', 'not_authorized'].includes(wrongAction.code),
          '撤销态凭证的越权动作不会被执行');

        // 另一张有效凭证上验证动作/资源校验与通用错误文案。
        const iss2 = await d.call({op: 'issue', action: 'read', resource: 'doc-42'});
        const scopeErr = await expectError(
          d.call({op: 'reserve', token: iss2.token, action: 'write', resource: 'doc-42', requestId: 'r4'}),
          'not_authorized');
        c.equal(scopeErr.code, 'not_authorized', '动作不匹配被服务端拒绝');
        c.ok(!scopeErr.message.includes('doc-42'), '错误回复不回显资源标识等细节');

        const unknown = await expectError(
          d.call({op: 'reserve', token: 'oct1_unknown-token', action: 'read', resource: 'doc-secret', requestId: 'r5'}),
          'invalid_credential');
        c.equal(unknown.code, 'invalid_credential', '未知凭证统一返回 invalid_credential');
        c.ok(!unknown.message.includes('doc-secret'), '未知凭证错误不透露被访问资源');
      } finally {
        await d.close();
      }
    },
  },

  /* ---------------- recovery: 响应丢失重试 / 保留超时恢复 ---------------- */
  {
    name: 'recovery',
    async run(c) {
      const d = await newSession();
      try {
        const iss = await d.call({op: 'issue', action: 'read', resource: 'doc-42'});

        // 保留响应丢失：服务端已保留，客户端重试同一请求 ID 应拿到同一保留。
        await d.callDropped({
          op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r1',
        });
        const reReserve = await d.call({
          op: 'reserve', token: iss.token, action: 'read', resource: 'doc-42', requestId: 'r1',
        });
        c.equal(reReserve.status, 'reserved', '丢失保留响应后，同请求重试仍得到同一保留');
        c.equal(reReserve.requestId, 'r1', '保留仍绑定原请求 ID');

        // 提交响应丢失：效果已落账，重试返回原结果且计数不变。
        await d.callDropped({op: 'commit', token: iss.token, requestId: 'r1'});
        let snap = await d.call({op: 'snapshot'});
        c.equal(snap.effects, 1, '响应丢失不影响服务端：效果已经落账');
        const retry = await d.call({op: 'commit', token: iss.token, requestId: 'r1'});
        c.equal(retry.requestId, 'r1', '重试返回原请求的结果');
        c.equal(retry.effectSeq, 1, '重试返回原 effectSeq 而非新建效果');
        snap = await d.call({op: 'snapshot'});
        c.equal(snap.effects, 1, '效果计数仍为 1');

        // 保留超时释放：旧请求迟到完成不能占用新保留。
        const iss2 = await d.call({op: 'issue', action: 'read', resource: 'doc-77'});
        await d.call({
          op: 'reserve', token: iss2.token, action: 'read', resource: 'doc-77', requestId: 'r-old',
        });
        await d.call({op: 'advance', millis: 31000}); // 超过 30000ms TTL
        const fresh = await d.call({
          op: 'reserve', token: iss2.token, action: 'read', resource: 'doc-77', requestId: 'r-new',
        });
        c.equal(fresh.status, 'reserved', 'TTL 过后凭证被释放，新请求可以保留');
        c.equal(fresh.requestId, 'r-new', '新保留属于新请求 ID');

        const late = await expectError(
          d.call({op: 'commit', token: iss2.token, requestId: 'r-old'}),
          'reservation_lost');
        c.equal(late.code, 'reservation_lost', '旧请求迟到提交无法占用新保留');
        const committed = await d.call({op: 'commit', token: iss2.token, requestId: 'r-new'});
        c.equal(committed.effectSeq, 2, '新保留正常提交，效果序号顺延为 2');
        snap = await d.call({op: 'snapshot'});
        c.equal(snap.effects, 2, '两张凭证各只产生一个效果，总计 2');

        // 迟到旧请求再次重试也永远不能成功（此时凭证已被新请求消费）。
        const lateAgain = await expectError(
          d.call({op: 'commit', token: iss2.token, requestId: 'r-old'}),
          'credential_exhausted');
        c.equal(lateAgain.code, 'credential_exhausted', '旧请求在凭证被消费后仍被拒绝');
      } finally {
        await d.close();
      }
    },
  },
];
