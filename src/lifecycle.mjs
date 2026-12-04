// 生命周期核心状态机：纯 JavaScript，不依赖浏览器或 Node 专有 API。
// SharedWorker（public/shared-worker.js）与 Node 检查（test/checks.mjs）共用本文件，
// 保证测试驱动的就是浏览器里运行的同一份真实实现。

// FNV-1a 32 位内容哈希：确定性、同步、离线可算，浏览器 Worker 与 Node 行为一致。
export function contentHash(text) {
  let h = 0x811c9dc5;
  for (let i = 0; i < text.length; i++) {
    h ^= text.charCodeAt(i);
    h = Math.imul(h, 0x01000193) >>> 0;
  }
  return 'fnv1a-' + h.toString(16).padStart(8, '0');
}

// 每个自然段是一个可逐步释放的工作块。
export function splitChunks(content) {
  return content.split(/\n+/).map((s) => s.trim()).filter(Boolean);
}

// 章节索引的最小计算单元：拉丁词与单个汉字的词频。
const TOKEN_RE = /[A-Za-z0-9]+|[一-鿿]/g;

export function computeChunkIndex(chunkText) {
  const terms = {};
  const re = new RegExp(TOKEN_RE.source, 'g');
  let m;
  while ((m = re.exec(chunkText)) !== null) {
    const t = m[0];
    terms[t] = (terms[t] || 0) + 1;
  }
  return terms;
}

function mergeTerms(target, terms) {
  for (const [t, n] of Object.entries(terms)) {
    target[t] = (target[t] || 0) + n;
  }
}

// 任务状态：running -> done（缓存保留）；running -> cancelled（restartable=true）。
export class TaskRegistry {
  constructor({ emit = () => {} } = {}) {
    this.emit = emit;
    /** @type {Map<string, any>} hash -> 任务 */
    this.tasks = new Map();
    /** @type {Map<string, Set<string>>} 租约 -> 持有的任务 hash */
    this.leaseTasks = new Map();
    /** @type {Map<string, number>} 租约 -> 当前端口代次 */
    this.generation = new Map();
    /** @type {Map<string, Map<string, Set<string>>>} 租约 -> hash -> 未确认 requestId */
    this.unacked = new Map();
    /** @type {Map<string, any>} 租约 -> 挂起快照 */
    this.suspended = new Map();
    this.requestSeq = 0;
    this.runSeq = 0;
    this.suspendSeq = 0;
  }

  _unackedSet(leaseId, hash) {
    let byHash = this.unacked.get(leaseId);
    if (!byHash) {
      byHash = new Map();
      this.unacked.set(leaseId, byHash);
    }
    let set = byHash.get(hash);
    if (!set) {
      set = new Set();
      byHash.set(hash, set);
    }
    return set;
  }

  // 需要确认的投递：登记 requestId，消息携带租约当前代次。
  _deliver(leaseId, hash, payload) {
    const requestId = 'req-' + (++this.requestSeq);
    this._unackedSet(leaseId, hash).add(requestId);
    this.emit({
      leaseId,
      generation: this.generation.get(leaseId),
      requestId,
      hash,
      ...payload,
    });
  }

  // 端口接入（或恢复后以新代次重连）。
  hello(leaseId, generation) {
    const prev = this.generation.get(leaseId);
    if (prev !== undefined && generation <= prev) {
      return { accepted: false, reason: 'stale-generation', current: prev };
    }
    this.generation.set(leaseId, generation);
    return { accepted: true, generation };
  }

  // 同内容（同哈希）共享一个任务；每个租约独立订阅。
  subscribe(leaseId, generation, content) {
    if (this.generation.get(leaseId) !== generation) {
      return { accepted: false, reason: 'stale-generation' };
    }
    const hash = contentHash(content);
    let task = this.tasks.get(hash);
    let started = false;
    let restarted = false;
    let fromCache = false;

    if (!task) {
      task = {
        hash,
        content,
        state: 'running',
        leases: new Set(),
        runId: ++this.runSeq,
        restartable: false,
        chunks: splitChunks(content),
        progress: 0,
        partial: [],
        terms: {},
        result: null,
      };
      this.tasks.set(hash, task);
      started = true;
    } else if (task.state === 'cancelled') {
      // 消费可重启标记：新 runId 使旧 run 的迟到结果全部失效。
      task.state = 'running';
      task.restartable = false;
      task.runId = ++this.runSeq;
      task.progress = 0;
      task.partial = [];
      task.terms = {};
      task.result = null;
      restarted = true;
    } else if (task.state === 'done') {
      fromCache = true;
    }

    task.leases.add(leaseId);
    if (!this.leaseTasks.has(leaseId)) this.leaseTasks.set(leaseId, new Set());
    this.leaseTasks.get(leaseId).add(hash);

    if (started) {
      this.emit({ broadcast: true, type: 'task-started', hash, runId: task.runId });
    }
    if (restarted) {
      this.emit({ broadcast: true, type: 'task-restarted', hash, runId: task.runId });
    }

    if (fromCache) {
      // 按内容哈希直接复用，不重做计算。
      this._deliver(leaseId, hash, {
        type: 'done',
        runId: task.runId,
        fromCache: true,
        result: task.result,
      });
    } else {
      this._deliver(leaseId, hash, {
        type: 'subscribed',
        runId: task.runId,
        progress: task.progress,
        total: task.chunks.length,
      });
    }

    return {
      accepted: true,
      hash,
      state: task.state,
      runId: task.runId,
      fromCache,
      restarted,
    };
  }

  ack(leaseId, generation, requestId) {
    if (this.generation.get(leaseId) !== generation) {
      return { accepted: false, reason: 'stale-generation' };
    }
    const byHash = this.unacked.get(leaseId);
    if (byHash) {
      for (const set of byHash.values()) set.delete(requestId);
    }
    return { accepted: true };
  }

  // 释放单个租约；仅当最后一个租约离开且任务仍在运行时才取消并留下重启标记。
  release(leaseId, hash) {
    const task = this.tasks.get(hash);
    if (!task || !task.leases.has(leaseId)) {
      return { released: false, reason: 'not-subscribed' };
    }
    task.leases.delete(leaseId);
    this.leaseTasks.get(leaseId)?.delete(hash);
    this.unacked.get(leaseId)?.delete(hash);

    let cancelled = false;
    if (task.leases.size === 0 && task.state === 'running') {
      task.state = 'cancelled';
      task.restartable = true;
      cancelled = true;
      this.emit({
        broadcast: true,
        type: 'task-cancelled',
        hash,
        runId: task.runId,
        restartable: true,
      });
    }
    return {
      released: true,
      cancelled,
      state: task.state,
      restartable: task.restartable,
      remainingLeases: task.leases.size,
    };
  }

  // 挂起：先记录未确认请求快照，再释放本租约持有的全部任务。
  suspend(leaseId) {
    const hashes = [...(this.leaseTasks.get(leaseId) ?? [])];
    const pending = [];
    const byHash = this.unacked.get(leaseId);
    if (byHash) {
      for (const [hash, set] of byHash.entries()) {
        for (const requestId of set) pending.push({ hash, requestId });
      }
    }
    const snapshot = {
      seq: ++this.suspendSeq,
      generation: this.generation.get(leaseId),
      at: this.suspendSeq,
      hashes: [...hashes],
      pending,
    };
    this.suspended.set(leaseId, snapshot);
    const results = hashes.map((hash) => this.release(leaseId, hash));
    return { suspended: true, ...snapshot, results };
  }

  // 恢复：代次必须不小于当前代次（新端口 hello 时已完成严格递增校验，
  // 这里允许相等以便 hello 之后复用同一连接完成重新订阅）；
  // 已完成的任务按哈希走缓存，取消的任务消费重启标记。
  resume(leaseId, newGeneration, contents) {
    const prev = this.generation.get(leaseId) ?? 0;
    if (newGeneration < prev) {
      return { accepted: false, reason: 'stale-generation', current: prev };
    }
    this.generation.set(leaseId, newGeneration);
    this.suspended.delete(leaseId);
    const subscriptions = [];
    for (const content of contents) {
      const hash = contentHash(content);
      const before = this.tasks.get(hash);
      const reusedCache = before?.state === 'done';
      const r = this.subscribe(leaseId, newGeneration, content);
      subscriptions.push({ ...r, reusedCache });
    }
    return { accepted: true, generation: newGeneration, subscriptions };
  }

  // 手动步进：释放一个工作块的结果。任务取消后步进是空操作（工作已停止）。
  step(hash) {
    const task = this.tasks.get(hash);
    if (!task) return { advanced: false, reason: 'unknown-task' };
    if (task.state !== 'running') {
      return { advanced: false, reason: 'not-running', state: task.state };
    }
    const idx = task.progress;
    const terms = computeChunkIndex(task.chunks[idx]);
    task.partial.push({ index: idx, terms });
    mergeTerms(task.terms, terms);
    task.progress += 1;
    const finished = task.progress >= task.chunks.length;

    if (finished) {
      task.state = 'done';
      task.restartable = false;
      task.result = {
        hash: task.hash,
        chunks: task.chunks.length,
        terms: { ...task.terms },
      };
    }

    for (const leaseId of task.leases) {
      this._deliver(leaseId, hash, finished
        ? { type: 'done', runId: task.runId, fromCache: false, result: task.result }
        : {
            type: 'progress',
            runId: task.runId,
            chunkIndex: idx,
            terms,
            progress: task.progress,
            total: task.chunks.length,
          });
    }
    this.emit({ broadcast: true, type: 'task-update', hash, state: task.state });
    return { advanced: true, finished, progress: task.progress, total: task.chunks.length };
  }

  // 模拟底层计算迟到的完成消息：runId 不匹配（或任务已取消）时一律丢弃，
  // 绝不把 cancelled 状态复活。
  applyWorkerCompletion(hash, runId) {
    const task = this.tasks.get(hash);
    if (!task) return { accepted: false, reason: 'unknown-task' };
    if (runId !== task.runId) {
      return { accepted: false, reason: 'stale-run', state: task.state, runId: task.runId };
    }
    if (task.state === 'cancelled') {
      return { accepted: false, reason: 'cancelled', restartable: true };
    }
    if (task.state === 'done') {
      return { accepted: false, reason: 'already-done' };
    }
    for (let i = task.progress; i < task.chunks.length; i++) {
      mergeTerms(task.terms, computeChunkIndex(task.chunks[i]));
      task.progress += 1;
    }
    task.state = 'done';
    task.restartable = false;
    task.result = {
      hash: task.hash,
      chunks: task.chunks.length,
      terms: { ...task.terms },
    };
    for (const leaseId of task.leases) {
      this._deliver(leaseId, hash, {
        type: 'done',
        runId: task.runId,
        fromCache: false,
        result: task.result,
      });
    }
    this.emit({ broadcast: true, type: 'task-update', hash, state: 'done' });
    return { accepted: true };
  }

  // Worker 侧判定某个租约是否已经失联（心跳兜底用）。
  isLeaseActive(leaseId) {
    return (this.leaseTasks.get(leaseId)?.size ?? 0) > 0;
  }

  snapshot() {
    return {
      tasks: [...this.tasks.values()].map((t) => ({
        hash: t.hash,
        state: t.state,
        runId: t.runId,
        restartable: t.restartable,
        progress: t.progress,
        total: t.chunks.length,
        leases: [...t.leases],
        cached: t.state === 'done',
      })),
    };
  }
}
