// test/scenario-sim.mjs —— 不依赖网络端口的全流程模拟：
// 用与 Go relay 同语义的进程内队列 + 浏览器页面共用的 actors.js /
// scenarios.js / 真实核心，依次运行五个剧本并打印转录与结论。
// 用法：node test/scenario-sim.mjs
import { runScenario, SCENARIOS } from '../web/assets/scenarios.js';
import { createDocumentActor, createMenuActor } from '../web/assets/actors.js';

// 进程内队列：语义对齐 internal/relay/queue.go（auto/hold/drop/release 顺序）。
class SimQueue {
  constructor() {
    this.autoStruct = true;
    this.packets = [];
    this.seq = 0;
    this.releaseSeq = 0;
    this.deliver = null;
  }
  snapshot() {
    let pending = 0, delivered = 0, dropped = 0;
    const packets = this.packets.map((p) => ({ ...p }));
    for (const p of packets) {
      if (p.state === 'pending') pending += 1;
      else if (p.state === 'delivered') delivered += 1;
      else if (p.state === 'dropped') dropped += 1;
    }
    return { autoStruct: this.autoStruct, packets, pending, delivered, dropped, seq: this.seq };
  }
  enqueue(frame) {
    this.seq += 1;
    const p = {
      qid: `q${String(this.seq).padStart(3, '0')}`, seq: this.seq, type: frame.type,
      docId: frame.docId, version: frame.version ?? 0, baseVersion: frame.baseVersion ?? 0,
      summary: frame.type === 'delta' ? `v${frame.version} ← base v${frame.baseVersion}` : `snapshot v${frame.version}`,
      state: 'pending', arrivedAt: new Date(), releaseOrder: 0,
      _frame: frame,
    };
    this.packets.push(p);
    if (this.autoStruct) this.markDelivered(p);
    return p;
  }
  markDelivered(p) {
    p.state = 'delivered';
    this.releaseSeq += 1;
    p.releaseOrder = this.releaseSeq;
    if (this.deliver) this.deliver(p._frame);
  }
  release(qid) {
    const p = this.packets.find((x) => x.qid === qid);
    if (!p || p.state !== 'pending') return null;
    this.markDelivered(p);
    return p;
  }
  drop(qid) {
    const p = this.packets.find((x) => x.qid === qid);
    if (!p || p.state !== 'pending') return null;
    p.state = 'dropped';
    p.note = '人为丢包';
    return p;
  }
  releaseAll(order) {
    let pending = this.packets.filter((p) => p.state === 'pending');
    if (order === 'reverse') pending = pending.reverse();
    else if (order === 'shuffle') {
      for (let i = pending.length - 1; i > 0; i -= 1) {
        const j = Math.floor(Math.random() * (i + 1));
        [pending[i], pending[j]] = [pending[j], pending[i]];
      }
    } else {
      pending.sort((a, b) => a.seq - b.seq);
    }
    for (const p of pending) this.markDelivered(p);
    return pending;
  }
  setAuto(on) {
    this.autoStruct = on;
    if (on) this.releaseAll('arrival');
    return this.snapshot();
  }
  reset() { this.packets = []; this.seq = 0; this.releaseSeq = 0; }
}

const busFrames = [];
const queue = new SimQueue();

function post(frame) {
  if (!frame || typeof frame !== 'object') return;
  busFrames.push(frame);
  if (busFrames.length > 1000) busFrames.splice(0, busFrames.length - 1000);

  if ((frame.type === 'delta' || frame.type === 'snapshot') && frame.from === 'document') {
    queue.enqueue(frame); // 自动放行时队列会同步投递到菜单演员
    return;
  }
  if (frame.to === 'document') bus.doc.ingest(frame);
  else if (frame.to === 'menu') bus.menu.ingest(frame);
  // to=control 的报告帧仅进入镜像环。
}

const bus = { frames: busFrames, queue, post, doc: null, menu: null };
queue.deliver = (frame) => bus.menu.ingest(frame);
bus.menu = createMenuActor({ post, onEvent() {} });
bus.doc = createDocumentActor({ post });

const env = {
  frames: busFrames,
  log: (text, level = 'info') => console.log(`  ${level === 'head' || level === 'head-ok' || level === 'head-err' ? '\n' : ''}[${level}] ${text}`),
  api: {
    reset: () => {
      queue.reset();
      busFrames.length = 0;
      // 真实时序：菜单页先本地 reset，文档页 reset 后发布的快照随后到达菜单。
      bus.menu.sync.reset();
      bus.doc.model.reset();
      return Promise.resolve({ ok: true });
    },
    setAuto: (on) => Promise.resolve(queue.setAuto(on)),
    listQueue: () => Promise.resolve(queue.snapshot()),
    release: (qid) => Promise.resolve(queue.release(qid)),
    drop: (qid) => Promise.resolve(queue.drop(qid)),
    releaseAll: (order) => Promise.resolve(queue.releaseAll(order)),
  },
  send: (frame) => { post(frame); return Promise.resolve({ ok: true }); },
};

console.log('=== MenuSim 进程内剧本模拟（真实 JS 核心 + 剧本 + 队列语义）===');
let failed = 0;
for (const sc of SCENARIOS) {
  const result = await runScenario(sc.id, env);
  if (!result.ok) {
    failed += 1;
    console.error(`\nSIM_FAIL ${sc.id}: ${result.error}`);
  } else {
    console.log(`\nSIM_PASS ${sc.id} assertions=${result.assertions} ms=${result.ms}`);
  }
}
console.log(`\nscenario-sim: ${SCENARIOS.length - failed}/${SCENARIOS.length} 剧本通过`);
process.exit(failed === 0 ? 0 : 1);
