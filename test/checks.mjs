// 三组生命周期检查：normal / counterexample / recovery。
// 全部驱动 src/ 下的真实实现；PortRouter 镜像 public/shared-worker.js 的端口代次路由，
// 在 Node 内复现 SharedWorker“定向消息只进对应代次端口”的行为。
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { TaskRegistry, contentHash } from '../src/lifecycle.mjs';
import { PageState } from '../src/page-controller.mjs';

const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const chapters = JSON.parse(
  fs.readFileSync(path.join(root, 'public', 'data', 'chapters.json'), 'utf8'),
).chapters;
const TEXT_A = chapters[0].content;
const TEXT_B = chapters[1].content;

// 镜像 SharedWorker 的端口表：leaseId -> generation -> 收件箱，广播进所有最新端口。
class PortRouter {
  constructor() {
    this.inboxes = new Map(); // leaseId -> Map(gen -> [])
    this.broadcasts = [];
    this.registry = new TaskRegistry({ emit: (msg) => this.route(msg) });
  }
  route(msg) {
    if (msg.broadcast) {
      this.broadcasts.push(msg);
      return;
    }
    const byGen = this.inboxes.get(msg.leaseId);
    const box = byGen && byGen.get(msg.generation);
    if (box) box.push(msg);
  }
  open(leaseId, generation) {
    if (!this.inboxes.has(leaseId)) this.inboxes.set(leaseId, new Map());
    this.inboxes.get(leaseId).set(generation, []);
    return this.registry.hello(leaseId, generation);
  }
  inbox(leaseId, generation) {
    return this.inboxes.get(leaseId).get(generation);
  }
}

function drainTo(page, messages) {
  const results = [];
  for (const m of messages) results.push(page.handle(m));
  messages.length = 0;
  return results;
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const w = new PortRouter();
      c.equal(w.open('a', 1).accepted, true, '租约 a 以代次 1 接入');
      c.equal(w.open('b', 1).accepted, true, '租约 b 以代次 1 接入');

      const subA = w.registry.subscribe('a', 1, TEXT_A);
      const subB = w.registry.subscribe('b', 1, TEXT_A);
      c.equal(subA.hash, subB.hash, '同内容任务按内容哈希共享同一个任务');
      c.equal(subA.runId, subB.runId, '两个租约挂在同一运行代次 runId 上');
      c.equal(w.registry.snapshot().tasks.length, 1, '共享后 Worker 内只有一个任务');
      const task = () => w.registry.snapshot().tasks[0];
      c.equal(task().leases.length, 2, '任务持有两个独立租约');

      // 逐步释放一个工作块，两个租约都应收到带各自代次的进度消息
      const step1 = w.registry.step(subA.hash);
      c.equal(step1.advanced, true, '单步释放成功');
      c.equal(w.inbox('a', 1).some((m) => m.type === 'progress'), true, 'a 收到进度');
      c.equal(w.inbox('b', 1).some((m) => m.type === 'progress'), true, 'b 收到进度');
      c.equal(w.inbox('a', 1)[0].generation, 1, '投递携带租约当前代次');

      // 挂起 a：先留痕未确认请求，再释放租约；b 仍在，任务不得取消
      const suspended = w.registry.suspend('a');
      c.ok(suspended.pending.length > 0, '挂起前记录了未确认请求');
      c.equal(suspended.results[0].cancelled, false, '还有其他租约，任务不取消');
      c.equal(suspended.results[0].remainingLeases, 1, '剩余租约数为 1（b）');
      c.equal(task().state, 'running', '挂起 a 后共享任务继续运行');

      // 把任务逐步跑到完成，确认只有 b 收到 done，a 的旧代次收件箱没有新消息
      const aInboxSize = w.inbox('a', 1).length;
      let last;
      do {
        last = w.registry.step(subA.hash);
      } while (!last.finished);
      c.equal(task().state, 'done', '任务在 b 订阅期间正常完成并缓存');
      c.ok(w.inbox('b', 1).some((m) => m.type === 'done'), 'b 仍收到最终结果');
      c.equal(w.inbox('a', 1).length, aInboxSize, '挂起后 a 不再收到任何任务消息');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const w = new PortRouter();
      w.open('a', 1);
      const sub = w.registry.subscribe('a', 1, TEXT_B);
      w.registry.step(sub.hash);
      const runIdBefore = w.registry.snapshot().tasks[0].runId;

      // 唯一租约挂起 => 最后一个租约释放，取消并留下可重启标记
      const suspended = w.registry.suspend('a');
      c.equal(suspended.results[0].cancelled, true, '最后一个租约释放触发取消');
      const cancelledTask = w.registry.snapshot().tasks[0];
      c.equal(cancelledTask.state, 'cancelled', '任务状态为已取消');
      c.equal(cancelledTask.restartable, true, '留下可重启标记');
      c.ok(w.broadcasts.some((m) => m.type === 'task-cancelled' && m.restartable),
        '取消通过广播通知所有端口');

      // 底层计算线程迟到的同 runId 完成消息不得复活已取消状态
      const lateSameRun = w.registry.applyWorkerCompletion(sub.hash, runIdBefore);
      c.equal(lateSameRun.accepted, false, '迟到完成消息被拒绝');
      c.equal(lateSameRun.reason, 'cancelled', '拒绝原因：任务已取消');
      c.equal(w.registry.snapshot().tasks[0].state, 'cancelled', '取消状态未被迟到消息复活');

      // 恢复：新代次接入，消费重启标记，新 runId 使旧 run 的一切迟到结果失效
      c.equal(w.open('a', 1).accepted, false, '旧代次重新接入被拒绝');
      c.equal(w.open('a', 2).accepted, true, '恢复以严格递增的新代次接入');
      const resume = w.registry.resume('a', 2, [TEXT_B]);
      c.equal(resume.accepted, true, '恢复被接受');
      const sub2 = resume.subscriptions[0];
      c.equal(sub2.restarted, true, '可重启标记被消费，任务重新运行');
      c.equal(sub2.fromCache, false, '取消过的任务没有缓存可复用');
      c.ok(sub2.runId > runIdBefore, '重启后 runId 严格递增');
      c.equal(w.registry.snapshot().tasks[0].restartable, false, '重启标记已清除');

      const staleRun = w.registry.applyWorkerCompletion(sub.hash, runIdBefore);
      c.equal(staleRun.accepted, false, '旧 runId 的迟到完成仍被拒绝');
      c.equal(staleRun.reason, 'stale-run', '拒绝原因：runId 不匹配');
      c.equal(w.registry.snapshot().tasks[0].state, 'running', '旧 run 消息不能改变新 run 状态');

      let last;
      do {
        last = w.registry.step(sub.hash);
      } while (!last.finished);
      c.equal(w.registry.snapshot().tasks[0].state, 'done', '重启后的任务可以正常完成');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const w = new PortRouter();
      w.open('a', 1);
      w.open('b', 1);
      const subA = w.registry.subscribe('a', 1, TEXT_A);
      w.registry.subscribe('b', 1, TEXT_A);
      w.registry.step(subA.hash);

      // 页面侧：代次 1 期间应用一条进度
      const page = new PageState('a');
      drainTo(page, w.inbox('a', 1));
      const progressAfterGen1 = page.views.get(subA.hash).progress;
      c.ok(progressAfterGen1 >= 1, '代次 1 的回复正常更新了页面');

      // 挂起留痕并恢复到代次 2（新端口代次）
      const frozen = page.freeze();
      c.ok(frozen.pending.length > 0, '页面冻结时记录未确认请求');
      c.equal(page.resume(2).accepted, true, '页面恢复到新代次 2');
      c.equal(page.resume(2).accepted, false, '代次不严格递增时恢复被拒绝');
      w.registry.suspend('a');
      c.equal(w.open('a', 2).accepted, true, 'Worker 接受代次 2 的新端口');

      // 场景 1：旧端口（代次 1）迟到的完成消息——路由仍投到旧收件箱，页面守卫丢弃
      const oldLate = {
        type: 'done', generation: 1, requestId: 'late-old', hash: subA.hash,
        runId: subA.runId, fromCache: false, result: { hash: subA.hash, chunks: 0, terms: {} },
      };
      w.inbox('a', 1).push(oldLate);
      const appliedBefore = page.applied.length;
      const r1 = page.handle(oldLate);
      c.equal(r1.applied, false, '旧代次回复不应用到页面');
      c.equal(page.applied.length, appliedBefore, '页面应用计数不变');
      c.equal(page.dropped[0].generation, 1, '迟到消息进入丢弃清单且保留旧代次痕迹');
      c.equal(page.views.get(subA.hash).done, false, '已取消/未完成视图未被旧消息改写');

      // 场景 2：挂起期间 b 已把任务做完并缓存；a 恢复时按内容哈希复用，不重做计算
      let last;
      do {
        last = w.registry.step(subA.hash);
      } while (!last.finished);
      const runIdBeforeResume = w.registry.snapshot().tasks[0].runId;
      const resume = w.registry.resume('a', 2, [TEXT_A]);
      c.equal(resume.subscriptions[0].fromCache, true, '恢复者按内容哈希命中缓存');
      c.equal(resume.subscriptions[0].reusedCache, true, '订阅路径识别为缓存复用');
      c.equal(w.registry.snapshot().tasks[0].runId, runIdBeforeResume, '没有重启计算，runId 不变');
      c.equal(w.registry.snapshot().tasks[0].state, 'done', '任务保持已完成缓存状态');

      // 缓存命中的 done 走新代次端口投递，页面允许应用
      const gen2Messages = w.inbox('a', 2);
      c.equal(gen2Messages[0].type, 'done', '缓存结果通过新代次端口回复');
      c.equal(gen2Messages[0].generation, 2, '回复携带新代次');
      c.equal(gen2Messages[0].fromCache, true, '回复标明来自哈希缓存');
      drainTo(page, gen2Messages);
      c.equal(page.views.get(subA.hash).done, true, '只有新代次回复更新了当前页面');
      c.equal(page.views.get(subA.hash).fromCache, true, '页面记录为缓存复用而非重算');

      // 内容哈希确定性：相同文本同哈希，不同文本不同哈希
      c.equal(contentHash(TEXT_A), subA.hash, '内容哈希可离线复算');
      c.ok(contentHash(TEXT_B) !== contentHash(TEXT_A), '不同内容哈希不同');
    },
  },
];
