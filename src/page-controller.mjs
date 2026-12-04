// 页面侧代次守卫：纯逻辑，浏览器页面（public/page.js）与 Node 检查共用。
// 规则：只有当前代次的回复可以更新页面；旧端口的迟到消息只进 dropped 清单。

export function isLiveMessage(currentGeneration, msg) {
  if (msg.generation === undefined || msg.generation === null) return true;
  return msg.generation === currentGeneration;
}

export class PageState {
  constructor(pageId) {
    this.pageId = pageId;
    this.generation = 1;
    this.frozen = false;
    /** @type {Map<string, any>} hash -> 页面视图 */
    this.views = new Map();
    /** @type {Set<string>} 尚未确认的 requestId */
    this.unacked = new Set();
    this.applied = [];
    this.dropped = [];
    this.suspendedPending = [];
  }

  _view(hash) {
    if (!this.views.has(hash)) {
      this.views.set(hash, {
        hash,
        progress: 0,
        total: 0,
        done: false,
        fromCache: null,
        result: null,
        lastRunId: null,
      });
    }
    return this.views.get(hash);
  }

  // 处理一条 Worker 回复；代次不匹配时不触碰任何页面状态。
  handle(msg) {
    if (!isLiveMessage(this.generation, msg)) {
      this.dropped.push({
        type: msg.type,
        generation: msg.generation,
        requestId: msg.requestId,
        hash: msg.hash,
      });
      return { applied: false, reason: 'stale-generation' };
    }
    if (msg.requestId) this.unacked.add(msg.requestId);
    switch (msg.type) {
      case 'subscribed': {
        const v = this._view(msg.hash);
        v.lastRunId = msg.runId;
        v.total = msg.total;
        break;
      }
      case 'progress': {
        const v = this._view(msg.hash);
        v.lastRunId = msg.runId;
        v.progress = msg.progress;
        v.total = msg.total;
        break;
      }
      case 'done': {
        const v = this._view(msg.hash);
        v.lastRunId = msg.runId;
        v.done = true;
        v.fromCache = !!msg.fromCache;
        v.result = msg.result;
        break;
      }
      default:
        break;
    }
    this.applied.push({
      type: msg.type,
      generation: msg.generation,
      requestId: msg.requestId,
    });
    return { applied: true };
  }

  // 挂起前记录未确认请求，并清空本代次的待确认集合。
  freeze() {
    this.frozen = true;
    const pending = [...this.unacked];
    this.suspendedPending = pending;
    this.unacked = new Set();
    return { generation: this.generation, pending };
  }

  // 恢复必须建立严格递增的新代次。
  resume(newGeneration) {
    if (!(newGeneration > this.generation)) {
      return { accepted: false, reason: 'generation-must-advance', current: this.generation };
    }
    this.generation = newGeneration;
    this.frozen = false;
    return { accepted: true, generation: newGeneration };
  }

  ack(requestId) {
    return this.unacked.delete(requestId);
  }
}
