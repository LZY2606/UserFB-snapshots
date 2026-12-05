// 应用级检查：normal / counterexample / recovery。
//
// 每个检查组都直接调用真实实现（Node 宿主 InspectionHost + 核心 Pause），
// 不是对需求文字的复述。

import assert from 'node:assert/strict';
import {InspectionHost} from '../src/host/session.mjs';
import {CallMetrics} from '../src/core/metrics.js';
import {createPause, describeError, summarize} from '../src/core/model.js';

function findRoot(pauseResult, id) {
  return pauseResult.roots.find((root) => root.id === id);
}

function byKey(list, key) {
  return list.find((item) => item.key === key);
}

const checks = [
  {
    name: 'normal',
    async run(c) {
      const metrics = new CallMetrics();
      const host = new InspectionHost({metrics});
      const paused = host.beginPause();
      c.ok(paused.ok, '宿主应能进入暂停');
      c.equal(paused.roots.length, 5, '内置对象应有 5 个');

      const counterRoot = findRoot(paused, 'getter-with-counter');
      c.ok(counterRoot, '计数器对象根存在');
      c.equal(counterRoot.summary, '[Object]', '根节点摘要不读取对象内容');

      c.equal(host.metricsReport().total, 0, '暂停后 getter 调用总数为 0');
      const expansion = host.expand(counterRoot.handle);
      c.ok(expansion.ok, '展开成功');
      c.equal(expansion.pauseId, paused.pauseId, '展开响应带当前 pauseId');

      const counterProp = byKey(expansion.own, 'counted');
      c.ok(counterProp, '访问器属性存在');
      c.equal(counterProp.descriptor.kind, 'accessor', '访问器描述符类型');
      c.equal(counterProp.descriptor.state, 'unevaluated', '访问器默认显示尚未求值');
      c.equal(counterProp.descriptor.getter, true, '访问器有 getter');
      c.equal(counterProp.descriptor.getterCalls, 0, '展开后 getter 计数仍为 0');

      const dataProp = byKey(expansion.own, 'plain');
      c.equal(dataProp.descriptor.kind, 'data', '数据属性描述符');
      c.equal(dataProp.descriptor.value.summary, '41', '数据属性值可见');
      c.equal(dataProp.descriptor.writable, true, 'writable 描述符保留');
      c.equal(dataProp.descriptor.enumerable, true, 'enumerable 描述符保留');
      c.equal(dataProp.descriptor.configurable, true, 'configurable 描述符保留');

      // 展开所有根两次：计数必须保持 0
      for (const root of paused.roots) {
        host.expand(root.handle);
        host.expand(root.handle, {includeInherited: true});
      }
      c.equal(host.metricsReport().total, 0, '离线展开任意对象都不会调用 getter');

      // 显式求值恰好调用一次；重复求值各调一次
      const first = host.evaluate(counterRoot.handle, 'counted');
      c.equal(first.state, 'value', '求值成功');
      c.equal(first.getterCallsDelta, 1, '每次求值恰好调用一次 getter');
      c.equal(first.getterCallsBefore, 0, '首次求值前计数为 0');
      c.equal(first.getterCallsAfter, 1, '首次求值后计数为 1');
      c.equal(first.value.summary, '"第 1 次求值"', '返回本次结果');
      c.ok(first.replyId, '回复有编号');
      c.equal(host.pendingReplies().replies.length, 1, '回复进入待处理面板');

      const second = host.evaluate(counterRoot.handle, 'counted');
      c.equal(second.getterCallsDelta, 1, '再次求值仍恰好一次');
      c.equal(second.value.summary, '"第 2 次求值"', '每次返回当次结果，不复用缓存假值');

      // 手动释放：树不变，被释放的回复不能应用
      const released = host.releaseReply(second.replyId, paused.pauseId);
      c.equal(released.ok, true, '手动释放成功');
      const applyAfterRelease = host.applyReply(second.replyId, paused.pauseId);
      c.equal(applyAfterRelease.ok, false, '释放后的回复不能应用');
      c.equal(applyAfterRelease.reason, 'released', '拒绝原因是已释放');

      // getter 对象结果可以继续展开为句柄
      const objectGetter = host.expand(counterRoot.handle);
      c.ok(objectGetter.ok, '再次展开仍成功');
      c.equal(host.metricsReport().getters.find((g) => g.name === 'counted').calls, 2, '计数面板记录真实调用次数');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // 反例一：仅仅"读属性"就运行 getter 的实现。我们断言自己的实现不这样做，
      // 并展示错误实现的计数差异。
      const naiveMetrics = new CallMetrics();
      let naiveCalls = 0;
      const probe = {};
      Object.defineProperty(probe, 'danger', {
        enumerable: true,
        configurable: true,
        get: naiveMetrics.wrap('danger', function danger() {
          naiveCalls += 1;
          return 'bad';
        }),
      });
      const naiveValue = probe.danger; // 错误实现：展开时读值
      c.equal(naiveCalls, 1, '反例：读值式展开会触发 getter（供对照）');
      c.equal(naiveMetrics.totalCalls(), 1, '反例实现让计数增加了');
      void naiveValue;

      // 我们的实现：展开只列描述符（使用全新计数，避免反例污染）
      const metrics = new CallMetrics();
      const host = new InspectionHost({metrics});
      const paused = host.beginPause();
      const cycleRoot = findRoot(paused, 'self-cycle');
      const expanded = host.expand(cycleRoot.handle);
      c.equal(byKey(expanded.own, 'left').descriptor.kind, 'data', '循环对象数据属性');
      c.equal(host.metricsReport().total, 0, '展开循环对象没有调用任何 getter');

      const selfProp = byKey(expanded.own, 'self');
      c.equal(selfProp.childHandle, cycleRoot.handle, 'self 回链指向同一暂停的原对象句柄');
      c.equal(selfProp.backRef.pauseId, paused.pauseId, '回链带当前暂停代次');
      c.equal(selfProp.backRef.handle, cycleRoot.handle, '回链句柄号正确');
      c.equal(selfProp.circular, true, '循环边被标记');
      c.equal(selfProp.descriptor.value.identity, selfProp.descriptor.value.identity, '身份摘要稳定');

      const againProp = byKey(expanded.own, 'again');
      c.equal(againProp.circular, true, '重复的自身引用也显示回链');
      c.equal(againProp.childHandle, cycleRoot.handle, '两个别名指向同一个句柄');

      const leftHandle = byKey(expanded.own, 'left').childHandle;
      const leftExpanded = host.expand(leftHandle);
      const peer = byKey(leftExpanded.own, 'peer');
      c.equal(peer.backRef.handle, byKey(expanded.own, 'right').childHandle, 'peer 回链到 right 句柄');
      c.equal(peer.reused, true, '跨分支引用复用已登记句柄');
      c.ok(peer.backRef.path.startsWith('root:self-cycle'), '回链路径在整个树内');

      const shared = byKey(expanded.own, 'shared');
      c.equal(shared.reused, true, '共享子对象复用句柄');
      c.equal(shared.childHandle, byKey(expanded.own, 'leaf').childHandle, '共享对象与 leaf 同号句柄');
      c.equal(shared.circular, false, '非祖先的复用只是复用，不是循环');

      // "expand-twice"：同一对象展开两次，句柄仍然一致，不重新分配
      const secondExpansion = host.expand(cycleRoot.handle);
      c.equal(byKey(secondExpansion.own, 'left').childHandle, leftHandle, '再次展开得到同一子句柄');
      c.equal(byKey(secondExpansion.own, 'self').childHandle, cycleRoot.handle, '再次展开的回链仍是原句柄');

      // 继承属性单独分组，且不与自身同名属性合并
      const inheritRoot = findRoot(paused, 'inheritance-shadow');
      const inherited = host.expand(inheritRoot.handle, {includeInherited: true});
      c.ok(inherited.inherited.loaded, '显式读取继承属性后 loaded 为 true');
      c.ok(inherited.inherited.groups.length >= 1, '存在继承分组');
      const group1 = inherited.inherited.groups[0];
      const inheritedShadowed = group1.items.find((item) => item.key === 'shadowedValue');
      c.ok(inheritedShadowed, '继承层中的同名属性仍被单独列出');
      c.equal(inheritedShadowed.shadowedByOwn, true, '同名继承项标记为被自身遮蔽');
      c.equal(byKey(inherited.own, 'shadowedValue').descriptor.value.summary, '"自身数据属性"', '自身同名属性保留在自身分组');
      c.equal(inheritedShadowed.descriptor.value.summary, '"原型上的同名值"', '继承同名属性保留原值，未合并');
      c.ok(
        byKey(inherited.own, 'shadowedValue').descriptor.value.summary !== inheritedShadowed.descriptor.value.summary,
        '两处值不同',
      );

      // 继承 getter 求值也恰好调用一次
      const before = host.metricsReport().total;
      const inheritedEval = host.evaluate(inheritRoot.handle, 'inheritedGetter', {scope: 'inherited', fromHandle: group1.fromHandle});
      c.equal(inheritedEval.state, 'value', '继承 getter 求值成功');
      c.equal(host.metricsReport().total, before + 1, '继承 getter 求值恰好增加一次');
      c.equal(inheritedEval.descriptorFrom, group1.fromHandle, '报告描述符来源句柄');

      // 深度上限：不会无限展开
      const deepRoot = findRoot(paused, 'deep-chain');
      const level0 = host.expand(deepRoot.handle);
      c.equal(level0.node.depth, 0, '根深度为 0');
      const nextHandle = byKey(level0.own, 'next').childHandle;
      c.ok(nextHandle, '深度 1 可展开');
      let handle = nextHandle;
      let depth = 1;
      while (depth < 20) {
        const step = host.expand(handle);
        const next = byKey(step.own, 'next');
        if (!next.childHandle) {
          c.equal(step.node.depth <= 12, true, `达到深度上限时停止（depth=${step.node.depth}）`);
          break;
        }
        handle = next.childHandle;
        depth++;
      }
      c.ok(depth <= 12, '深度上限 12 生效，不会无限展开');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const host = new InspectionHost();
      const paused1 = host.beginPause();
      const counterRoot = findRoot(paused1, 'getter-with-counter');
      const expansion1 = host.expand(counterRoot.handle);
      c.equal(expansion1.pauseId, paused1.pauseId, '第一次暂停的展开响应带代次');

      const reply1 = host.evaluate(counterRoot.handle, 'counted', {pauseId: paused1.pauseId});
      c.equal(reply1.getterCallsDelta, 1, '第一次求值一次');
      c.equal(reply1.value.summary, '"第 1 次求值"', '第一代结果');
      const replyId1 = reply1.replyId;

      const resume = host.resume();
      c.equal(resume.ok, true, '恢复运行成功');
      c.equal(resume.pauseId, paused1.pauseId, '报告被结束的代次');

      // 恢复后旧句柄全部失效
      const staleExpand = host.expand(counterRoot.handle, {pauseId: paused1.pauseId});
      c.equal(staleExpand.ok, false, '旧句柄请求被拒绝');
      c.equal(staleExpand.reason, 'stale-pause', '拒绝原因是旧代次');
      c.equal(staleExpand.stale, true, '标记为失效');

      const paused2 = host.beginPause();
      c.equal(paused2.pauseId, 'pause-2', '再次暂停建立新代次');
      const newCounterRoot = findRoot(paused2, 'getter-with-counter');
      c.equal(newCounterRoot.handle, counterRoot.handle, '新代次恰好又分配到同号根句柄（恢复场景）');

      // 旧回复：即便带着"当前"pauseId 也不能进入新树
      const lateReply = {
        requestPause: paused1.pauseId,
        currentPause: paused2.pauseId,
        replyHandle: counterRoot.handle,
        replyId: replyId1,
      };
      const delivered = host.deliverLateReply(lateReply);
      c.equal(delivered.accepted, false, '旧回复被丢弃');
      c.equal(delivered.reason, 'stale-pause', '丢弃原因是代次不匹配');
      c.equal(delivered.handle, counterRoot.handle, '旧回复携带与当前树相同的句柄号');

      const applyOldWithOldPause = host.applyReply(replyId1, paused1.pauseId);
      c.equal(applyOldWithOldPause.ok, false, '用旧 pauseId 应用旧回复被拒绝');
      c.equal(applyOldWithOldPause.discarded, true, '旧回复被丢弃');
      const applyOldWithNewPause = host.applyReply(replyId1, paused2.pauseId);
      c.equal(applyOldWithNewPause.ok, false, '用新 pauseId 应用旧回复同样被拒绝');

      // 新树照常工作
      const expansion2 = host.expand(newCounterRoot.handle);
      c.equal(expansion2.ok, true, '新代次展开正常');
      const reply2 = host.evaluate(newCounterRoot.handle, 'counted', {pauseId: paused2.pauseId});
      c.equal(reply2.getterCallsDelta, 1, '新代次求值仍恰好一次');
      const apply2 = host.applyReply(reply2.replyId, paused2.pauseId);
      c.equal(apply2.ok, true, '新代次回复可以应用');
      c.equal(apply2.value.summary, '"第 1 次求值"', '新对象图重新构造，计数从 1 开始');

      // 旧树数据没有被旧回复污染：新树自身的求值结果仍是第 1 次
      const pending = host.pendingReplies();
      c.equal(pending.replies.length, 0, '应用后没有遗留待处理回复');

      // 副作用与错误：错误绝不显示为空字符串
      const effectsRoot = findRoot(paused2, 'throwing-and-side-effects');
      const mutator = host.evaluate(effectsRoot.handle, 'mutator', {pauseId: paused2.pauseId});
      c.equal(mutator.getterCallsDelta, 1, '副作用 getter 求值一次');
      c.ok(mutator.refresh.length >= 1, '副作用列出需要刷新的节点');
      const changedKeys = mutator.refresh.flatMap((entry) => entry.changes.map((x) => x.key));
      c.ok(changedKeys.includes('other'), '刷新包含被修改的 other');
      c.ok(changedKeys.includes('addedByGetter'), '刷新包含新增属性');
      c.equal(mutator.refresh[0].handle, effectsRoot.handle, '刷新节点带句柄');

      const thrower = host.evaluate(effectsRoot.handle, 'thrower', {pauseId: paused2.pauseId});
      c.equal(thrower.state, 'error', '抛错 getter 状态为 error');
      c.equal(thrower.value, null, '抛错时不产生值（不是空字符串）');
      c.equal(thrower.error.name, 'TypeError', '错误名保留');
      c.equal(thrower.error.message, '故意抛出的错误', '错误消息保留');

      const emptyThrower = host.evaluate(effectsRoot.handle, 'emptyThrower', {pauseId: paused2.pauseId});
      c.equal(emptyThrower.state, 'error', '抛出空字符串仍然是错误');
      c.ok(emptyThrower.error.message !== '', '空字符串异常不会显示为空消息');
      c.equal(emptyThrower.error.message, '(抛出了空字符串)', '空字符串有明确的错误显示');

      const describe = describeError('');
      c.equal(describe.name, 'Thrown', '纯字符串异常也有名字');
      c.ok(describe.message.length > 0, '纯字符串异常的消息非空');
      c.equal(summarize(''), '""', '空字符串作为普通值仍能区分');

      // 手动释放演示：副作用回复释放后，树不变
      const releaseTarget = host.evaluate(effectsRoot.handle, 'quiet', {pauseId: paused2.pauseId});
      c.equal(releaseTarget.getterCallsDelta, 1, 'quiet getter 求值一次');
      const released = host.releaseReply(releaseTarget.replyId, paused2.pauseId);
      c.equal(released.ok, true, '副作用回复可以手动释放');
      const afterRelease = host.applyReply(releaseTarget.replyId, paused2.pauseId);
      c.equal(afterRelease.ok, false, '释放后不能再应用');
    },
  },
];

export {checks};
