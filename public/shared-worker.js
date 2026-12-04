// SharedWorker：多个标签共享同一个 TaskRegistry 实例。
// 职责：端口代次管理、心跳兜底回收（不依赖 unload）、把状态机事件投递到对应代次的端口。
import { TaskRegistry } from '../src/lifecycle.mjs';

const HEARTBEAT_TIMEOUT_MS = 5000; // 超过此时长没有心跳的租约视为失联
const SWEEP_INTERVAL_MS = 3000;

// leaseId -> [{port, generation, lastBeat}]，恢复会追加新一代次的新端口条目
const ports = new Map();
const metrics = { delivered: 0, droppedNoPort: 0, reapedLeases: [] };

function postTo(entry, msg) {
  try {
    entry.port.postMessage(msg);
    metrics.delivered += 1;
  } catch {
    metrics.droppedNoPort += 1;
  }
}

function broadcast(msg) {
  for (const list of ports.values()) {
    const top = list[list.length - 1];
    if (top) postTo(top, msg);
  }
}

function logEvent(event) {
  broadcast({ type: 'worker-event', at: Date.now(), event, metrics: { ...metrics } });
}

const registry = new TaskRegistry({
  emit(msg) {
    if (msg.broadcast) {
      broadcast(msg);
      return;
    }
    // 定向消息只投给消息产生时所属代次的端口；端口已消失则计入丢弃指标
    const list = ports.get(msg.leaseId);
    const entry = list && list.find((e) => e.generation === msg.generation);
    if (entry) postTo(entry, msg);
    else metrics.droppedNoPort += 1;
  },
});

function entryOf(port) {
  for (const [leaseId, list] of ports) {
    for (const entry of list) {
      if (entry.port === port) return { leaseId, entry };
    }
  }
  return null;
}

// 心跳清扫：标签被冻结/崩溃时 unload 不可靠，靠租约心跳超时兜底释放
function sweep(manual = false) {
  const now = Date.now();
  for (const [leaseId, list] of [...ports.entries()]) {
    const top = list[list.length - 1];
    if (top && now - top.lastBeat > HEARTBEAT_TIMEOUT_MS && registry.isLeaseActive(leaseId)) {
      const r = registry.suspend(leaseId);
      metrics.reapedLeases.push({ leaseId, at: now, hashes: r.hashes });
      logEvent({
        kind: 'heartbeat-reap',
        leaseId,
        manual,
        cancelled: r.results.some((x) => x.cancelled),
      });
    }
  }
}
setInterval(() => sweep(false), SWEEP_INTERVAL_MS);

self.onconnect = (event) => {
  const port = event.ports[0];
  port.onmessage = (ev) => handle(port, ev.data);
  port.start();
};

function handle(port, msg) {
  switch (msg.type) {
    case 'hello': {
      const r = registry.hello(msg.leaseId, msg.generation);
      if (!r.accepted) {
        port.postMessage({ type: 'hello-result', ...r });
        return;
      }
      let list = ports.get(msg.leaseId);
      if (!list) {
        list = [];
        ports.set(msg.leaseId, list);
      }
      list.push({ port, generation: msg.generation, lastBeat: Date.now() });
      port.postMessage({ type: 'hello-result', accepted: true, generation: msg.generation });
      logEvent({ kind: 'hello', leaseId: msg.leaseId, generation: msg.generation });
      break;
    }
    case 'heartbeat': {
      const found = entryOf(port);
      if (found) found.entry.lastBeat = Date.now();
      break;
    }
    case 'subscribe': {
      const r = registry.subscribe(msg.leaseId, msg.generation, msg.content);
      port.postMessage({ type: 'rpc-result', rpc: 'subscribe', ...r });
      break;
    }
    case 'ack':
      registry.ack(msg.leaseId, msg.generation, msg.requestId);
      break;
    case 'suspend': {
      const r = registry.suspend(msg.leaseId);
      port.postMessage({ type: 'suspend-result', ...r });
      logEvent({ kind: 'suspend', leaseId: msg.leaseId, hashes: r.hashes });
      break;
    }
    case 'resume': {
      const r = registry.resume(msg.leaseId, msg.generation, msg.contents);
      port.postMessage({ type: 'resume-result', ...r });
      logEvent({ kind: 'resume', leaseId: msg.leaseId, generation: msg.generation });
      break;
    }
    case 'step': {
      const r = registry.step(msg.hash);
      port.postMessage({ type: 'step-result', hash: msg.hash, ...r });
      break;
    }
    // 模拟底层计算线程迟到的完成消息：runId 守卫在状态机内拒绝
    case 'late-completion': {
      const r = registry.applyWorkerCompletion(msg.hash, msg.runId);
      port.postMessage({ type: 'late-run-rejected', hash: msg.hash, ...r });
      logEvent({ kind: 'late-completion', runId: msg.runId, ...r });
      break;
    }
    // 在旧代次的旧端口上重放一条合成的迟到完成消息，验证页面代次守卫
    case 'replay-late': {
      const list = ports.get(msg.leaseId);
      const entry = list && list.find((e) => e.generation === msg.generation);
      if (entry) {
        postTo(entry, {
          type: 'done',
          leaseId: msg.leaseId,
          generation: msg.generation,
          requestId: 'late-' + Date.now(),
          hash: msg.hash,
          runId: msg.runId,
          fromCache: false,
          note: 'synthetic-late-completion',
          result: { hash: msg.hash, chunks: 0, terms: {} },
        });
      } else {
        port.postMessage({ type: 'replay-late-unavailable', generation: msg.generation });
      }
      break;
    }
    case 'snapshot':
      port.postMessage({ type: 'snapshot', snapshot: registry.snapshot(), metrics: { ...metrics } });
      break;
    case 'sweep-now':
      sweep(true);
      break;
    default:
      break;
  }
}
