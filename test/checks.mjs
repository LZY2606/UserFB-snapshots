// 应用检查：normal / counterexample / recovery 三组，均驱动真实 ExtensionHost
// （真实 node:worker_threads 扩展实例），不使用 mock。
import {ExtensionHost} from '../server/host.mjs';
import {MSG, RES} from '../server/protocol.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// 直接向活动 worker 要一次状态导出（复用宿主的请求/应答通道）。
function exportSlotState(host, slot) {
  return host.waitFor(slot, 'onExport', 5000,
    () => slot.worker.postMessage({type: MSG.EXPORT_STATE}));
}

export const checks = [
  // ---------- normal：成功升级（连续两次）、状态迁移、旧定时器迟到 ----------
  {
    name: 'normal',
    async run(c) {
      const host = new ExtensionHost();
      try {
        await host.start('v1');
        let s = host.snapshot();
        c.equal(s.activeGeneration, 1, '初始活动代次为 1');
        c.equal(s.activeVersion, '1.0.0', '初始扩展版本为 1.0.0');
        c.equal(s.resources.timers.length, 1, 'v1 注册 1 个定时器');
        c.equal(s.resources.subscriptions.length, 1, 'v1 注册 1 个事件订阅');
        c.equal(s.resources.commands.map((x) => x.name), ['extension.ping'], 'v1 发布文档命令');
        c.ok(s.resources.timers.every((t) => t.generation === 1), 'v1 资源均带代次 1');

        // v1 整数变换 n -> n+1
        let call = host.invoke({value: 10});
        let r1 = await call.result;
        c.equal(r1.output, 11, 'v1 整数变换 10 -> 11');
        c.equal(r1.generation, 1, '调用由代次 1 完成');

        // 第一次升级 v1 -> v2
        const up1 = await host.upgrade('v2');
        c.ok(up1.ok, 'v1 -> v2 升级成功');
        c.equal(up1.fromGeneration, 1, '交接来源代次为 1');
        c.equal(up1.toGeneration, 2, '交接目标代次为 2');
        s = host.snapshot();
        c.equal(s.activeGeneration, 2, '活动代次推进到 2');
        c.equal(s.candidate, null, '交接后无候选残留');
        c.equal(s.slots.length, 1, '只存在一个活动 worker 槽位（无半激活实例）');
        c.ok(s.resources.timers.every((t) => t.generation === 2), '旧定时器已清除，新定时器归代次 2');
        c.ok(s.resources.subscriptions.every((t) => t.generation === 2), '事件订阅已交接给代次 2');
        c.equal(s.resources.commands, [{name: 'extension.ping', generation: 2}], '命令一次性交接给代次 2');

        // 迁移状态核对：v2 继承 v1 的计数，并记录来源版本
        const state2 = await exportSlotState(host, host.activeSlot);
        c.equal(state2.migratedFrom, '1.0.0', 'v2 状态由 v1 迁移而来');
        c.equal(state2.count, 1, 'v2 保留 v1 的调用计数');

        // v2 整数变换 n -> 2n+1
        call = host.invoke({value: 10});
        const r2 = await call.result;
        c.equal(r2.output, 21, 'v2 整数变换 10 -> 21');
        c.equal(r2.generation, 2, '调用由代次 2 完成');

        // 第二次升级 v2 -> v3（连续升级两次）
        const up2 = await host.upgrade('v3');
        c.ok(up2.ok, 'v2 -> v3 升级成功');
        c.equal(up2.toGeneration, 3, '活动代次推进到 3');
        s = host.snapshot();
        c.equal(s.activeVersion, '3.0.0', '活动版本为 3.0.0');
        c.ok(s.resources.timers.every((t) => t.generation === 3), '资源全部归代次 3');
        call = host.invoke({value: 10});
        const r3 = await call.result;
        c.equal(r3.output, 29, 'v3 整数变换 10 -> 29');
        c.equal(r3.generation, 3, '调用由代次 3 完成');

        // 旧定时器迟到：代次 1/2 的定时器已退役，再触发必须被守卫丢弃
        c.ok(s.retiredTimers.length >= 2, '台账保留已退役定时器记录用于迟到判定');
        const verdict = host.simulateLateTimer();
        c.equal(verdict, 'ignored-stale', '旧代次迟到定时器被忽略，不投递回调');
        const deliveredAfter = host.activeSlot.delivered.timers;
        host.simulateLateTimer();
        c.equal(host.activeSlot.delivered.timers, deliveredAfter, '迟到 tick 不会增加活动代次的定时器投递数');
      } finally {
        await host.close();
      }
    }
  },

  // ---------- counterexample：等待活动调用时取消/超时，旧调用不被杀 ----------
  {
    name: 'counterexample',
    async run(c) {
      const host = new ExtensionHost();
      try {
        await host.start('v1');

        // 发起一个保持活动的阻塞调用（界面“发起活动调用”的等价动作）
        const blocked = host.invoke({value: 5, holdMs: 30000});
        await sleep(30);
        c.equal(host.snapshot().activeCalls.length, 1, '存在 1 个活动调用');
        const callId = host.snapshot().activeCalls[0].callId;

        // 升级进入等待，随后手动取消：取消升级但不能杀掉仍在服务的旧调用
        const upgradePromise = host.upgrade('v2', {timeoutMs: 8000});
        await sleep(30);
        c.equal(host.snapshot().paused, true, '升级开始后暂停接新单');
        const cancel = host.cancelUpgrade();
        c.ok(cancel.ok, '取消请求被受理');
        const up = await upgradePromise;
        c.equal(up.ok, false, '升级未生效');
        c.equal(up.reason, 'cancelled', '升级结果标记为 cancelled');
        c.equal(up.activeGeneration, 1, '活动代次仍是 1（v1 恢复接单）');
        c.equal(host.snapshot().phase, 'idle', '宿主回到 idle');
        c.equal(host.snapshot().paused, false, '暂停状态解除');
        c.ok(host.snapshot().activeCalls.some((x) => x.callId === callId), '旧调用仍然存活，未被终止');

        // 恢复后可以继续接单
        const normal = await host.invoke({value: 3}).result;
        c.equal(normal.output, 4, 'v1 恢复后继续提供整数变换');

        // 再演示排空超时（不取消）：超时结束升级，旧调用依旧存活
        const upgrade2 = host.upgrade('v2', {timeoutMs: 200});
        const up2 = await upgrade2;
        c.equal(up2.reason, 'drain-timeout', '等待活动调用超时后升级取消');
        c.equal(up2.activeGeneration, 1, '超时后活动代次仍为 1');
        c.ok(host.snapshot().activeCalls.some((x) => x.callId === callId), '超时不会杀掉旧调用');

        // 界面手动释放：旧调用自然完成并返回真实结果
        const released = await host.releaseCall(callId);
        c.ok(released, '手动释放请求已送达持有调用的 worker');
        const result = await blocked.result;
        c.equal(result.output, 6, '被释放的旧调用完成 v1 变换 5 -> 6');
        c.equal(result.generation, 1, '完成调用的仍是代次 1');
        c.equal(host.snapshot().activeCalls.length, 0, '活动调用清零');
      } finally {
        await host.close();
      }
    }
  },

  // ---------- recovery：迁移失败回滚 + 旧代次迟到资源注册被拒 ----------
  {
    name: 'recovery',
    async run(c) {
      const host = new ExtensionHost();
      try {
        await host.start('v1');
        await host.upgrade('v2');
        await host.upgrade('v3');
        c.equal(host.snapshot().activeGeneration, 3, '前置：活动代次为 3');

        // 迁移失败回滚：v2 只接受 schema=1 的状态，吃不下 v3(schema=3)，必然失败
        const before = host.snapshot();
        const up = await host.upgrade('v2', {options: {forceMigrationFailure: true}});
        c.equal(up.ok, false, '迁移失败时升级返回失败');
        c.equal(up.reason, 'migration-failed', '失败原因为 migration-failed');
        c.equal(up.activeGeneration, 3, '回滚后活动代次恢复为 3');
        c.equal(up.activeVersion, '3.0.0', '回滚后仍是 v3 在接单');
        const after = host.snapshot();
        c.equal(after.candidate, null, '失败候选已被销毁，没有半激活新实例');
        c.equal(after.slots.length, 1, '只剩一个活动槽位');
        c.equal(after.phase, 'idle', '宿主恢复 idle 并继续接单');
        c.equal(after.resources.timers, before.resources.timers, '旧资源（定时器）原样保留');
        c.equal(after.resources.subscriptions, before.resources.subscriptions, '旧资源（订阅）原样保留');
        c.equal(after.resources.commands, before.resources.commands, '旧资源（命令）原样保留');
        const stillServing = await host.invoke({value: 4}).result;
        c.equal(stillServing.output, 11, '回滚后 v3 照常服务：3*4-1 = 11');

        // 旧代次回调迟到，尝试重新注册命令：直接走宿主裁决入口
        const stale1 = host.requestResource(1, RES.COMMAND_REGISTER, {name: 'evil.from.gen1'});
        c.equal(stale1, {ok: false, reason: 'stale-generation'}, '代次 1 的命令注册被拒绝');
        const stale2 = host.requestResource(2, RES.COMMAND_REGISTER, {name: 'evil.from.gen2'});
        c.equal(stale2.reason, 'stale-generation', '代次 2 的命令注册同样被拒绝');
        const staleTimer = host.requestResource(1, RES.TIMER_SET, {intervalMs: 100});
        c.equal(staleTimer.reason, 'stale-generation', '代次 1 的定时器申请被拒绝');
        c.ok(!host.snapshot().resources.commands.some((x) => x.name.startsWith('evil')), '被拒命令没有进入已发布资源表');

        // 同一条裁决也覆盖 worker 消息路径：构造旧 worker 迟到消息经 dispatch 处理
        const posted = [];
        const staleSlot = {generation: 1, worker: {postMessage: (m) => posted.push(m)}};
        host.dispatch(staleSlot, {
          type: MSG.RESOURCE_REQUEST, reqId: 'late-1', generation: 1,
          kind: RES.COMMAND_REGISTER, payload: {name: 'late.callback.cmd'}
        });
        c.equal(posted.length, 1, '宿主对迟到消息给出应答');
        c.equal(posted[0].ok, false, '迟到 worker 消息的资源申请被拒绝');
        c.equal(posted[0].reason, 'stale-generation', '拒绝理由为代次过期');
        c.ok(!host.snapshot().resources.commands.some((x) => x.name === 'late.callback.cmd'),
          '旧回调迟到也无法重新注册命令');

        // 旧定时器迟到同样被丢弃
        c.equal(host.simulateLateTimer(), 'ignored-stale', '旧定时器迟到被代次守卫丢弃');
      } finally {
        await host.close();
      }
    }
  }
];
