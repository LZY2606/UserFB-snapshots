// 应用行为检查：直接驱动真实实现 src/store.mjs + src/clock.mjs（与 HTTP 服务共用同一套代码）。
// 三组对应 materials/cases.json：normal / counterexample / recovery，每组至少一条断言。
import { NotificationStore, AGG_WINDOW_MS } from '../src/store.mjs';
import { VirtualClock } from '../src/clock.mjs';

const T0 = Date.UTC(2026, 11, 1, 8, 0, 0);

function makeStore() {
  return new NotificationStore(new VirtualClock(T0));
}

function event(over = {}) {
  return {
    id: over.id,
    docId: over.docId ?? 'doc-A',
    reason: over.reason ?? 'share-request',
    kind: over.kind ?? 'persistent',
    channels: over.channels ?? ['persistent'],
    title: over.title ?? `通知 ${over.id ?? ''}`,
    body: over.body ?? '正文说明，过期后仍需保留',
    source: over.source ?? '随包脚本/检查',
    ttl: over.ttl ?? 60_000,
    version: over.version ?? 1,
    actionId: over.actionId,
    actionLabel: over.actionLabel,
    createdAt: over.createdAt,
    hold: over.hold,
  };
}

function findGroup(snap, docId, reason) {
  return snap.groups.find((g) => g.docId === docId && g.reason === reason);
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const store = makeStore();

      // —— 30 秒聚合，原始事件身份分别保留 ——
      store.ingest(event({ id: 'e1' }));
      store.ingest(event({ id: 'e2' }));
      let snap = store.snapshot();
      c.equal(snap.groups.length, 1, '同文档同原因、30 秒内应聚合为一个组');
      const g1 = findGroup(snap, 'doc-A', 'share-request');
      c.equal(g1.count, 2, '聚合组成员数为 2');
      c.equal(g1.members.map((m) => m.id), ['e1', 'e2'], '原始事件身份 e1/e2 分别保留');

      // 窗口内再来一条，仍进同一聚合
      store.ingest(event({ id: 'e2b', createdAt: T0 + 20_000 }));
      snap = store.snapshot();
      c.equal(findGroup(snap, 'doc-A', 'share-request').members.map((m) => m.id), ['e1', 'e2', 'e2b'], '窗口内新事件加入同一聚合且身份保留');

      // 推进超过 30 秒窗口后，同 key 事件切出新聚合（旧聚合不消失）
      store.ingest(event({ id: 'e4', createdAt: T0 + AGG_WINDOW_MS + 1 }));
      snap = store.snapshot();
      const sameKey = snap.groups.filter((g) => g.docId === 'doc-A' && g.reason === 'share-request');
      c.equal(sameKey.length, 2, '超过 30 秒窗口后切分为两个聚合');
      c.equal(sameKey.find((g) => g.count === 1).members[0].id, 'e4', '新聚合包含迟到窗口外的 e4');

      // —— 对应用例 normal：清除 e1/e2 进行中，新到的 e3 不能被一起清掉 ——
      const begin = store.beginOp('clear', ['e1', 'e2']);
      c.equal(begin.memberIds, ['e1', 'e2'], 'begin 时冻结的成员范围就是点击时可见的 e1/e2');
      // 等待服务回复期间新到事件（同 key，本会进入同一聚合显示）
      store.ingest(event({ id: 'e3' }));
      const result = store.completeOp(begin.token);
      c.equal(result.affected, ['e1', 'e2'], '清除只作用于冻结成员，e3 不受影响');
      snap = store.snapshot();
      const e3 = snap.groups.flatMap((g) => g.members).find((m) => m.id === 'e3');
      c.ok(e3 && !e3.cleared && !e3.read, 'e3 仍然可见且未读');
      c.equal(store.counters.cleared, 2, '清除计数为 2，新到事件未被连带清除');

      // 同一完成请求重试：只回原回执，不重复落章
      const retry = store.completeOp(begin.token);
      c.equal(retry.affected, ['e1', 'e2'], '重试返回原回执内容');
      c.equal(store.counters.cleared, 2, '重试不重复执行清除');

      // —— 已读同样只作用于冻结范围 ——
      const rb = store.beginOp('read', ['e3']);
      store.ingest(event({ id: 'e5' })); // 等待期间又到一条
      store.completeOp(rb.token);
      snap = store.snapshot();
      const byId = Object.fromEntries(snap.groups.flatMap((g) => g.members).map((m) => [m.id, m]));
      c.equal(byId.e3.read, true, 'e3 被标记已读');
      c.equal(byId.e5.read, false, '等待期间新到的 e5 不被连带已读');
      c.equal(store.counters.readMarked, 1, '已读落章计数为 1');

      // —— 撤销清除：恢复当时清掉且尚未过期的成员 ——
      const undo = store.undoLastClear();
      c.equal(undo.restored, ['e1', 'e2'], '撤销恢复 e1/e2');
      snap = store.snapshot();
      c.ok(snap.groups.flatMap((g) => g.members).some((m) => m.id === 'e1'), 'e1 重新可见');
      c.equal(store.counters.undoRestored, 2, '撤销恢复计数为 2');

      // 再清一次，然后把时钟推过 TTL：撤销只能跳过已过期成员，历史记录仍保留
      const b2 = store.beginOp('clear', ['e1', 'e2']);
      store.completeOp(b2.token);
      store.clock.advance(61_000);
      const undo2 = store.undoLastClear();
      c.equal(undo2.restored, [], '已过期成员不再恢复');
      c.equal(undo2.skippedExpired, ['e1', 'e2'], '撤销时明确跳过过期成员');
      c.ok(store.events.get('e1') && store.events.get('e1').clearedAt !== null, '过期事件的历史说明记录仍保留在存储中');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const store = makeStore();
      store.ingest(event({
        id: 'a1', kind: 'action', actionId: 'grant-access', actionLabel: '允许访问',
        ttl: 30_000, version: 2,
      }));

      // execute -> reply-lost -> retry:a1：效果一次，重试只返回原回执
      const r1 = store.executeAction({ eventId: 'a1', requestId: 'req-1', expectedVersion: 2 });
      c.equal(r1.ok, true, '首次动作执行成功');
      c.equal(r1.receiptNo, 1, '回执编号 1');
      c.equal(store.counters.actionsExecuted, 1, '动作实际执行计数为 1');

      // 模拟确认回复丢失：客户端用同一请求重试
      const r2 = store.executeAction({ eventId: 'a1', requestId: 'req-1', expectedVersion: 2 });
      c.equal(r2.duplicate, true, '重试被识别为重复请求');
      c.equal(r2.receiptNo, 1, '重试返回的是原回执（同一编号）');
      c.equal(store.counters.actionsExecuted, 1, '重试没有再次执行动作');
      c.equal(store.counters.duplicateReplies, 1, '幂等重复回复计数为 1');

      // 换一个 requestId 重试同一事件：事件已有回执，同样只回原回执
      const r3 = store.executeAction({ eventId: 'a1', requestId: 'req-other', expectedVersion: 2 });
      c.equal(r3.receiptNo, 1, '不同请求重试已执行事件仍返回原回执');
      c.equal(store.counters.actionsExecuted, 1, '动作效果始终只有一次');

      // —— 版本校验：点击动作前校验事件版本 ——
      store.ingest(event({ id: 'a2', kind: 'action', actionId: 'grant-access', actionLabel: '允许访问', version: 5, ttl: 60_000 }));
      const bad = store.executeAction({ eventId: 'a2', requestId: 'req-2', expectedVersion: 4 });
      c.equal(bad.ok, false, '版本不一致时拒绝动作');
      c.equal(bad.code, 'VERSION_MISMATCH', '返回 VERSION_MISMATCH');
      c.equal(bad.currentVersion, 5, '回执告知当前版本');
      c.equal(store.counters.blockedVersion, 1, '版本拦截计数为 1');
      const good = store.executeAction({ eventId: 'a2', requestId: 'req-2', expectedVersion: 5 });
      c.equal(good.ok, true, '版本正确后同一 requestId 正常执行');
      c.equal(store.counters.actionsExecuted, 2, '第二个动作执行，计数为 2');

      // —— 有效期校验：过期后保留历史说明但不能执行动作 ——
      store.ingest(event({ id: 'a3', kind: 'action', actionId: 'grant-access', actionLabel: '允许访问', ttl: 15_000, version: 1 }));
      store.clock.advance(16_000);
      const expired = store.executeAction({ eventId: 'a3', requestId: 'req-3', expectedVersion: 1 });
      c.equal(expired.ok, false, '过期事件动作被拒绝');
      c.equal(expired.code, 'EXPIRED', '返回 EXPIRED');
      c.equal(store.counters.blockedExpired, 1, '过期拦截计数为 1');
      const snap = store.snapshot();
      const a3 = snap.groups.flatMap((g) => g.members).find((m) => m.id === 'a3');
      c.ok(a3, '过期事件仍在聚合视图中保留历史说明');
      c.equal(a3.expired, true, '视图标记为已过期（界面据此禁用动作按钮）');
      c.equal(a3.actionExecuted, false, '过期事件未被执行');

      // 过期事件的失败尝试不产生回执；用同 requestId 在另一有效事件上仍是独立请求
      c.equal(store.receipts.has('req-3'), false, '被拦截的请求不占用幂等回执');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const store = makeStore();

      // —— 对应用例 recovery：toast 关闭 != 持久通知已读 ——
      store.ingest(event({ id: 'e1', kind: 'toast', channels: ['toast', 'persistent'], ttl: 45_000 }));
      let snap = store.snapshot();
      c.equal(snap.toasts.map((t) => t.id), ['e1'], 'e1 同时出现在短暂提示区');

      const dismissed = store.dismissToast('e1');
      c.equal(dismissed, true, '短暂提示关闭成功');
      snap = store.snapshot();
      c.equal(snap.toasts.length, 0, '短暂提示区不再显示 e1');
      const persistent = snap.groups.flatMap((g) => g.members).find((m) => m.id === 'e1');
      c.ok(persistent, '持久通知依然存在');
      c.equal(persistent.read, false, '关闭 toast 不会把持久通知标记为已读');
      c.equal(store.counters.toastDismissed, 1, 'toast 关闭计数为 1');
      c.equal(store.counters.readMarked, 0, '已读计数仍为 0');

      // 重复关闭是幂等空操作
      c.equal(store.dismissToast('e1'), false, '重复关闭 toast 返回 false 且不重复计数');
      c.equal(store.counters.toastDismissed, 1, 'toast 关闭计数保持 1');

      // —— 清除进行中到达的事件，在撤销恢复时也必须能回来 ——
      store.ingest(event({ id: 'e6' }));
      store.ingest(event({ id: 'e7', ttl: 5_000 }));
      const begin = store.beginOp('clear', ['e6', 'e7']);
      store.ingest(event({ id: 'e8' })); // 等待回复期间新到
      store.completeOp(begin.token);
      snap = store.snapshot();
      c.ok(snap.groups.flatMap((g) => g.members).some((m) => m.id === 'e8'), '等待期新到的 e8 未被清除');

      // e7 先过期，再撤销：e6 恢复、e7 跳过，e8 从未被清不受影响
      store.clock.advance(6_000);
      const undo = store.undoLastClear();
      c.equal(undo.restored, ['e6'], '撤销只恢复尚未过期的 e6');
      c.equal(undo.skippedExpired, ['e7'], '已过期的 e7 不恢复但历史保留');
      snap = store.snapshot();
      const ids = snap.groups.flatMap((g) => g.members).map((m) => m.id);
      c.ok(ids.includes('e6') && ids.includes('e8'), 'e6 恢复可见，e8 一直在场');
      c.ok(!ids.includes('e7'), 'e7 已过期且被清除，不回到可见列表');
      c.ok(store.events.get('e7').body.length > 0, 'e7 的历史说明仍保留在存储记录中');

      // —— 按住/释放迟到事件：释放不改变原始 createdAt 与身份 ——
      store.ingest(event({ id: 'late-1', hold: true, createdAt: T0 - 90_000, ttl: 120_000 }));
      snap = store.snapshot();
      c.equal(snap.heldCount, 1, '迟到事件先进入按住队列');
      c.equal(store.counters.held, 1, '按住计数为 1');
      const released = store.releaseHeld();
      c.equal(released[0].id, 'late-1', '控制面板释放该迟到事件');
      snap = store.snapshot();
      const late = snap.groups.flatMap((g) => g.members).find((m) => m.id === 'late-1');
      c.ok(late, '释放后迟到事件进入通知视图');
      c.equal(late.createdAt, T0 - 90_000, '原始事件身份与发生时间保持不变');
      c.equal(store.counters.released, 1, '释放计数为 1');
    },
  },
];
