// 受控程序宿主：持有内置对象图，按"暂停 / 恢复"驱动检查会话。
//
// 这是一个纯 Node 模块：HTTP 服务（src/host/server.mjs）与命令行
// （src/host/cli.mjs）以及 test/checks.mjs 都调用它，因此浏览器里看到的
// 行为与自动检查走的是同一份实现。
//
// 安全边界：
//  * 对象只能来自 makeSamples()，没有上传、eval 或动态 require(FILE)；
//  * getter 只在 evaluate() 里调用，且每个请求恰好调用一次；
//  * 求值回复先进入待释放队列，applyReply 校验 pauseId 后才允许进入树。

import {CallMetrics} from '../core/metrics.js';
import {createPause} from '../core/model.js';
import {makeSamples} from './samples.mjs';

export class InspectionHost {
  constructor({metrics = new CallMetrics()} = {}) {
    this.metrics = metrics;
    this.samples = makeSamples(metrics);
    this.generation = 0;
    this.pause = null;
    this.retiredReplies = new Map(); // 旧代次回复：只用于给出准确的失效原因
    this.retiredPauses = new Set();  // 已恢复的暂停代次
    this.history = [];
    this.nextReplyId = 1;
  }

  /** 开始一次暂停：总是用新的对象身份重建整张图。 */
  beginPause() {
    if (this.pause && !this.pause.settled) this.resume();
    this.generation += 1;
    const pauseId = `pause-${this.generation}`;
    const roots = this.samples.map((sample) => ({
      id: sample.id,
      label: sample.label,
      hint: sample.hint,
      obj: sample.build(),
    }));
    this.pause = createPause(pauseId, roots, {metrics: this.metrics});
    this.history.push({event: 'pause', pauseId, at: this.history.length});
    return {
      ok: true,
      pauseId,
      generation: this.generation,
      roots: this.pause.rootList(),
      metrics: this.pause.counterSample(),
    };
  }

  /** 恢复运行：当前代次全部句柄与未释放回复失效。 */
  resume() {
    if (!this.pause || this.pause.settled) {
      return {ok: true, resumed: false, pauseId: null, generation: this.generation};
    }
    const pauseId = this.pause.pauseId;
    for (const entry of this.pause.replies.values()) {
      this.retiredReplies.set(entry.replyId, {...entry, pauseId});
    }
    // 教学演示会反复暂停/恢复；失效记录只保留最近一小段用于解释原因。
    while (this.retiredReplies.size > 100) {
      const oldest = this.retiredReplies.keys().next().value;
      this.retiredReplies.delete(oldest);
    }
    this.pause.settle();
    const paused = this.pause;
    this.retiredPauses.add(pauseId);
    this.pause = null;
    this.history.push({event: 'resume', pauseId, at: this.history.length});
    return {
      ok: true,
      resumed: true,
      pauseId,
      generation: this.generation,
      invalidated: {
        handles: paused.handles.byHandle.size,
        replies: [...this.retiredReplies.values()].filter((entry) => entry.pauseId === pauseId).length,
      },
    };
  }

  requirePause(suppliedPauseId = null) {
    if (!this.pause || this.pause.settled) {
      if (suppliedPauseId !== null && this.retiredPauses.has(suppliedPauseId)) {
        return {
          ok: false,
          stale: true,
          reason: 'stale-pause',
          suppliedPauseId,
          currentPauseId: null,
          discarded: true,
          note: `暂停 ${suppliedPauseId} 已恢复运行；它的句柄和未完成求值全部失效。`,
        };
      }
      return {ok: false, stale: true, reason: 'no-active-pause'};
    }
    if (suppliedPauseId !== null && suppliedPauseId !== this.pause.pauseId) {
      const retired = this.retiredPauses.has(suppliedPauseId);
      return {
        ok: false,
        stale: true,
        reason: 'stale-pause',
        suppliedPauseId,
        currentPauseId: this.pause.pauseId,
        discarded: true,
        note: retired
          ? `请求属于已恢复的暂停 ${suppliedPauseId}；该代次的所有句柄和未完成求值都已失效。`
          : '请求带有未知代次；应答已丢弃。',
      };
    }
    return null;
  }

  expand(handle, options = {}) {
    const stale = this.requirePause(options.pauseId ?? null);
    if (stale) return stale;
    return this.pause.expand(handle, options);
  }

  evaluate(handle, key, options = {}) {
    const stale = this.requirePause(options.pauseId ?? null);
    if (stale) return stale;
    const reply = this.pause.evaluate(handle, key, options);
    if (reply.ok) {
      const queueEntry = this.pause.queueReply(reply, this.nextReplyId++);
      if (queueEntry) {
        reply.replyId = queueEntry.replyId;
        reply.queued = true;
      }
    }
    this.history.push({event: 'evaluate', pauseId: this.pause.pauseId, handle, key, state: reply.state});
    return reply;
  }

  pendingReplies(pauseId = null) {
    const stale = this.requirePause(pauseId);
    if (stale) return {ok: false, stale: true, replies: []};
    return {ok: true, pauseId: this.pause.pauseId, replies: this.pause.pendingReplies()};
  }

  /**
   * 应用回复。pauseId 是必须显式携带的代次证明：即使新树恰好又分配了
   * 同号句柄，旧回复的 pauseId 不匹配也不能进入树。
   */
  applyReply(replyId, pauseId = null) {
    if (!this.pause || this.pause.settled) {
      return this.staleVerdict(replyId, pauseId, 'no-active-pause');
    }
    if (pauseId !== null && pauseId !== this.pause.pauseId) {
      return this.staleVerdict(replyId, pauseId, 'stale-pause');
    }
    if (!this.pause.replies.has(replyId) && this.retiredReplies.has(replyId)) {
      // 旧代次的回复即使编号与新树中的某个回复"看起来"相同，也绝不应用。
      return this.staleVerdict(replyId, pauseId, 'stale-pause');
    }
    const result = this.pause.applyReply(replyId, {pauseId});
    if (result.ok) {
      this.history.push({event: 'apply', pauseId: this.pause.pauseId, replyId, handle: result.handle, key: result.key});
    }
    return result;
  }

  releaseReply(replyId, pauseId = null) {
    if (!this.pause || this.pause.settled) {
      return this.staleVerdict(replyId, pauseId, 'no-active-pause');
    }
    if (pauseId !== null && pauseId !== this.pause.pauseId) {
      return this.staleVerdict(replyId, pauseId, 'stale-pause');
    }
    const result = this.pause.releaseReply(replyId);
    if (result.ok) this.history.push({event: 'release', pauseId: this.pause.pauseId, replyId, handle: result.handle, key: result.key});
    return result;
  }

  staleVerdict(replyId, pauseId, reason) {
    const retired = this.retiredReplies.get(replyId);
    return {
      ok: false,
      applied: false,
      reason,
      replyId,
      replyPauseId: retired ? retired.pauseId : null,
      replyHandle: retired ? retired.handle : null,
      currentPauseId: this.pause ? this.pause.pauseId : null,
      requestedPauseId: pauseId,
      discarded: true,
      note: '旧代次的求值回复已丢弃；不会修改当前对象树。',
    };
  }

  /**
   * 模拟"晚到的回复"：一条在 requestPause 代次生成、直到 currentPause
   * 才被递送的回复。返回值只说明是否允许进入当前树；测试和教学演示
   * 用它验证句柄号相同也不会串树。
   */
  deliverLateReply({requestPause, currentPause = null, handle = null, replyId = null, replyHandle = null}) {
    const replyHandleValue = handle ?? replyHandle;
    if (requestPause === (currentPause ?? (this.pause ? this.pause.pauseId : null))) {
      return {ok: true, accepted: true, reason: 'same-pause', handle: replyHandleValue, replyId};
    }
    return {
      ok: false,
      accepted: false,
      reason: 'stale-pause',
      requestPause,
      currentPause: currentPause ?? (this.pause ? this.pause.pauseId : null),
      handle: replyHandleValue,
      replyId,
      discarded: true,
      applied: false,
      note: '旧代次的求值回复不能进入新树，即使句柄号碰巧相同。',
    };
  }

  metricsReport() {
    return {
      ok: true,
      pauseId: this.pause ? this.pause.pauseId : null,
      generation: this.generation,
      total: this.metrics.totalCalls(),
      getters: this.metrics.list(),
    };
  }

  /** 供 UI 与测试使用的简易分发器；所有响应都带 pauseId（若有）。 */
  request(method, params = {}) {
    switch (method) {
      case 'pause': return this.beginPause();
      case 'resume': return this.resume();
      case 'roots': {
        const stale = this.requirePause();
        if (stale) return stale;
        return {ok: true, pauseId: this.pause.pauseId, roots: this.pause.rootList()};
      }
      case 'expand': return this.expand(params.handle, params);
      case 'evaluate': return this.evaluate(params.handle, params.key, params);
      case 'pending': return this.pendingReplies(params.pauseId ?? null);
      case 'apply': return this.applyReply(params.replyId, params.pauseId ?? null);
      case 'release': return this.releaseReply(params.replyId, params.pauseId ?? null);
      case 'metrics': return this.metricsReport();
      case 'history': return {ok: true, history: this.history};
      default: return {ok: false, error: 'unknown-method', method};
    }
  }
}

export function createHost(options) {
  return new InspectionHost(options);
}
