// Checks for the offline virtual-network simulator.
// Every group calls the real implementation: the Go engine is invoked in
// batch mode (no port binding required) and the browser UI model is imported
// from web/ui-core.js, the same module the page renders with.
import {runJobs} from './lib/go-engine.mjs';
import {
  pageModel, snapshotSequence, CompletionNotifications,
  canAdvance, nextEventTime, PAGE_STATUS, statusLabel,
  replayReport,
} from '../web/ui-core.js';

function findApplied(state, kind, request) {
  return (state.executed ?? []).filter(
    (e) => e.applied && e.kind === kind && (request === undefined || e.request === request),
  );
}

function requestById(state, id) {
  return (state.requests ?? []).find((r) => r.id === id);
}

// ---------------------------------------------------------------- normal
async function runNormal(c) {
  // The materials normal case: A(10,seq1) and B(10,seq2), A creates C at
  // time 10. Same-time execution must follow creation seq, so A, B, C.
  const [queue, applied] = await runJobs([
    {
      kind: 'queue',
      until: 10,
      specs: [
        {time: 10, seq: 1, kind: 'chunk', request: 'r', data: 'A', label: 'A',
         create: [{time: 10, seq: 3, kind: 'chunk', request: 'r', data: 'C', label: 'C'}]},
        {time: 10, seq: 2, kind: 'chunk', request: 'r', data: 'B', label: 'B'},
      ],
    },
    {
      kind: 'apply',
      session: 'normal-real',
      actions: [
        {op: 'retry', request: 'r1', events: [
          {time: 10, kind: 'headers', request: 'r1', status: 200, headers: {'content-type': 'text/plain; charset=utf-8'}},
          {time: 10, kind: 'chunk', request: 'r1', data: 'hello '},
          {time: 10, kind: 'chunk', request: 'r1', data: 'world'},
          {time: 10, kind: 'complete', request: 'r1'},
        ]},
        {op: 'advance', time: 10},
      ],
    },
  ]);

  const order = queue.order.map((e) => e.label);
  c.equal(order, ['A', 'B', 'C'], '同一时刻按事件创建序号执行，执行中新建的 C 排在 A、B 之后');
  c.ok(
    queue.order.every((e, i, all) => i === 0 || all[i - 1].time <= e.time || all[i - 1].seq < e.seq),
    '执行序列按 (time, seq) 单调有序',
  );

  // Real engine + real UI model: the page shows actual delivered content and
  // confirmed bytes, not a fabricated progress bar.
  const model = pageModel(applied.state.page);
  c.equal(model.status, PAGE_STATUS.completed, 'normal 请求在真实引擎中完成');
  c.equal(model.received, 'hello world', '页面展示实际收到的内容');
  c.equal(model.receivedBytes, 11, '页面展示已确认字节（11 个 UTF-8 字节）');
  c.equal(model.chunks.length, 2, '页面逐块展示已交付的字节块');
  c.equal(model.headers.length, 1, '页面展示实际收到的响应头');
  c.ok(!('progress' in model) && !('percent' in model), '页面模型不含伪进度百分比');

  // The materials expected line, driven through the shared UI projection.
  c.equal(
    snapshotSequence(applied.state.snapshots).map((s) => s.statusLabel).at(-1),
    statusLabel('completed'),
    '推进后界面状态序列以“已完成”收尾',
  );
}

// --------------------------------------------------------- counterexample
async function runCounterexample(c) {
  // r1 delivers "ab" (2 bytes), then is cancelled; r2 is a retry that later
  // receives a late completion addressed to r1. r1's delivered bytes must
  // survive, and the late completion must not mark the retried page successful.
  const [afterCancel, atLateComplete, applied] = await runJobs([
    {
      kind: 'apply',
      session: 'counterexample-real',
      actions: [
        {op: 'retry', request: 'r1', events: [
          {time: 5, kind: 'chunk', request: 'r1', data: 'a'},
          {time: 8, kind: 'chunk', request: 'r1', data: 'b'},
          {time: 10, kind: 'disconnect', request: 'r1', reason: '连接已断开'},
          {time: 20, kind: 'complete', request: 'r1'},
        ]},
        {op: 'advance', time: 8},
        {op: 'cancel', request: 'r1'},
      ],
    },
    {
      kind: 'apply',
      session: 'counterexample-real',
      actions: [
        {op: 'retry', request: 'r2', events: [
          {time: 30, kind: 'chunk', request: 'r2', data: 'xy'},
          {time: 40, kind: 'complete', request: 'r2'},
        ]},
        // An old request's completion still arrives late, after the retry has
        // become the current request.
        {op: 'schedule', events: [
          {time: 25, kind: 'complete', request: 'r1'},
        ]},
        {op: 'advance', time: 25},
      ],
    },
    {
      kind: 'apply',
      session: 'counterexample-real',
      actions: [
        {op: 'advance', time: 40},
      ],
    },
    {
      kind: 'export',
      session: 'counterexample-real',
    },
  ]);

  c.equal(afterCancel.state.pending.length, 0, '取消立即撤销 r1 的全部剩余事件');
  c.equal(afterCancel.state.requests[0].receivedBytes, 2, '取消后 r1 已确认字节保持为 2');

  const r1 = requestById(applied.state, 'r1');
  c.ok(r1, 'r1 在真实引擎中有记录');
  c.equal(r1.received, 'ab', '取消不会改写 r1 已交付字节');
  c.equal(r1.receivedBytes, 2, 'r1 已确认字节仍为 2');
  c.equal(r1.status, 'cancelled', 'r1 状态为 cancelled');

  const latePage = pageModel(atLateComplete.state.page);
  c.equal(latePage.requestId, 'r2', '当前请求已切换到重试的 r2');
  c.equal(latePage.status, PAGE_STATUS.loading, '旧的晚到完成没有把 r2 页面标为成功');
  c.equal(latePage.receivedBytes, 0, 'r2 页面此时尚未收到任何字节');
  c.equal(latePage.chunks.length, 0, 'r2 页面没有伪造的旧内容');
  c.equal(atLateComplete.state.page.ignoredLateCompletions, 1, 'r1 的晚到完成被计为忽略');
  c.ok(
    findApplied(atLateComplete.state, 'complete', 'r1').length === 0,
    '真实执行记录中 r1 的完成事件未被应用',
  );

  // Only r2's own completion may later complete the page.
  const finalPage = pageModel(applied.state.page);
  c.equal(finalPage.requestId, 'r2', '最终页面仍属于 r2');
  c.equal(finalPage.status, PAGE_STATUS.completed, 'r2 由自己的完成事件正常完成');
  c.equal(finalPage.received, 'xy', 'r2 页面内容只来自 r2 交付的字节');

  // The UI completion notification is keyed by request id: switching to r2
  // immediately invalidates any notice belonging to r1.
  const tracker = new CompletionNotifications();
  tracker.setRequest('r1');
  c.equal(tracker.notifyComplete('r1', 20), true, 'r1 的完成通知可入队');
  tracker.setRequest('r2');
  c.equal(tracker.take(), null, '切换当前请求 ID 后 r1 的完成通知失效，不会通知 r2');
  const stale = tracker.stats();
  c.ok(stale.invalidated >= 1, 'UI 记录了至少一次被作废的完成通知');
}

// ---------------------------------------------------------------- recovery
async function runRecovery(c) {
  // Two independent sessions: advancing a's clock to 10 must leave b at 0 and
  // must not execute any of b's events. Then replay a from the beginning and
  // get the exact same UI-state sequence.
  const [a, b] = await runJobs([
    {
      kind: 'apply',
      session: 'a',
      actions: [
        {op: 'retry', request: 'a1', events: [
          {time: 10, kind: 'chunk', request: 'a1', data: 'A'},
          {time: 15, kind: 'complete', request: 'a1'},
        ]},
        {op: 'advance', time: 10},
      ],
    },
    {
      kind: 'apply',
      session: 'b',
      actions: [
        {op: 'retry', request: 'b1', events: [
          {time: 10, kind: 'chunk', request: 'b1', data: 'B'},
        ]},
      ],
    },
    {
      kind: 'export',
      session: 'b',
    },
  ]);

  c.equal(a.state.clock, 10, '会话 a 的虚拟时钟推进到 10');
  c.equal(b.state.clock, 0, '会话 b 的时钟不因 a 推进而改变');
  c.equal(b.state.executed.length, 0, '会话 b 没有执行任何事件');
  c.equal(b.state.pending.length, 1, '会话 b 的事件仍在队列中等待');
  c.equal(b.state.pending[0].seq, 0, '会话 b 的事件保持自己的 seq 空间');

  // Replay from the script beginning in a live session: advance, capture the
  // sequence, then replay and verify the rebuilt sequence is character-for-
  // character identical.
  const [beforeReplay, afterReplay] = await runJobs([
    {
      kind: 'apply',
      session: 'replay-real',
      actions: [
        {op: 'retry', request: 'r1', events: [
          {time: 1, kind: 'headers', request: 'r1', status: 200},
          {time: 5, kind: 'chunk', request: 'r1', data: 'ab'},
          {time: 9, kind: 'disconnect', request: 'r1', reason: '断开'},
        ]},
        {op: 'advance', time: 6},
        {op: 'advance', time: 10},
        {op: 'retry', request: 'r2', events: [
          {time: 12, kind: 'chunk', request: 'r2', data: '成功'},
          {time: 20, kind: 'complete', request: 'r2'},
        ]},
        {op: 'advance', time: 15},
        {op: 'advance', time: 25},
      ],
    },
    {
      kind: 'apply',
      session: 'replay-real',
      actions: [{op: 'replay'}],
    },
  ]);

  const seq = snapshotSequence(afterReplay.state.snapshots);
  c.ok(seq.length >= 3, '重放后仍保留每次推进产生的界面状态序列');
  c.equal(seq.map((s) => s.clock), [6, 10, 15, 25], '重放得到相同的时钟序列');
  c.equal(
    seq.map((s) => s.status),
    ['loading', 'failed', 'loading', 'completed'],
    '重放得到相同的界面状态序列',
  );
  const report = replayReport(beforeReplay.state, afterReplay.state);
  c.equal(report.equal, true, '重放前后的界面状态序列逐项一致');
  c.equal(report.count, 4, '重放比对覆盖全部 4 个界面状态');
  c.equal(afterReplay.state.replays, 1, '真实引擎记录了这次从头重放');
  c.equal(afterReplay.state.clock, 25, '重放结束时时钟与重放前一致');

  // Pausing and refreshing the panel must not advance the clock or execute.
  c.equal(canAdvance(true), false, '暂停时禁止推进');
  c.equal(canAdvance(false), true, '未暂停时允许推进');
  c.equal(
    nextEventTime([], 25),
    25,
    '队列为空时“推进”只把时钟停在同一时刻，不会自动跃迁',
  );
  c.equal(
    nextEventTime([{time: 30}], 25),
    30,
    '“推进到下一事件”只到下一个已安排事件的时刻',
  );

  // The server-side pause and refresh actions are true no-ops.
  const [paused] = await runJobs([
    {
      kind: 'apply',
      session: 'pause-real',
      actions: [
        {op: 'retry', request: 'p1', events: [{time: 10, kind: 'chunk', request: 'p1', data: 'z'}]},
        {op: 'pause'},
        {op: 'refresh'},
        {op: 'state'},
      ],
    },
  ]);
  c.equal(paused.state.clock, 0, '暂停/刷新/读取状态不推进虚拟时钟');
  c.equal(paused.state.executed.length, 0, '暂停/刷新不执行任何事件');
  c.equal(paused.state.pending.length, 1, '暂停/刷新后事件仍在队列中');
}

export const checks = [
  {name: 'normal', run: runNormal},
  {name: 'counterexample', run: runCounterexample},
  {name: 'recovery', run: runRecovery},
];
