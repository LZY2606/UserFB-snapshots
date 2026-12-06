// test/checks.mjs — public behavior checks for the DeviceFlow prototype.
//
// The runner task_support/run-checks.mjs imports this file and invokes each
// group's run(c). Every group drives the REAL Go implementation:
//   - when loopback binding is available, it spawns the compiled Go HTTP service
//     (the same server the browser uses);
//   - otherwise it drives the production server.Handler in-process via the
//     test/harness stdio bridge (same router/engine/store code).
//
// The three groups correspond one-to-one to materials/cases.json:
//   normal         : x=0; x=x+1; x=x+1; guard x==0
//                    -> guard true BEFORE the step; final x=2, order preserved.
//   counterexample : send:id1 -> confirm:id1 -> rewind -> replay
//                    -> only page/variables are rebuilt; collector has one id1.
//   recovery       : timeline a,b,c; rewind to a; new event d
//                    -> active branch is a,d; b,c never influence new state.

import assert from 'node:assert/strict';
import { pathToFileURL } from 'node:url';
import { createDriver } from './lib/driver.mjs';

const DEMO_FLOW_ID = 'flow_demo_device_setup';

/* ---------------- flow builders (equivalent actions for the abstract cases) ---------------- */

function normalFlow() {
  return {
    id: '',
    name: 'check-normal-guard',
    description: 'Abstract case normal: two ordered increments and a pre-action guard.',
    startPageId: 'p_start',
    version: 1,
    variables: [
      { id: 'x', name: 'x', type: 'int', initial: 0 },
    ],
    pages: [
      {
        id: 'p_start', title: '起点页', body: 'x = {{x}}',
        buttons: [{
          id: 'b_run', label: '执行两次 x=x+1 并判定 guard', style: 'primary',
          actions: [
            { id: 'a_inc1', kind: 'set', varId: 'x', expr: 'x+1' },
            { id: 'a_inc2', kind: 'set', varId: 'x', expr: 'x+1' },
            { id: 'g_guard', kind: 'goto', pageId: 'p_true', condition: 'x==0' },
          ],
        }],
      },
      { id: 'p_true', title: 'Guard 为真页', body: 'guard x==0 在动作前为真', buttons: [] },
      { id: 'p_false', title: 'Guard 为假页', body: '若 guard 用赋值后的值就会错误来到这里', buttons: [] },
    ],
  };
}

function counterexampleFlow() {
  return {
    id: '',
    name: 'check-counterexample-collector',
    description: 'Abstract case counterexample: send/confirm id1 then rewind/replay must not re-emit.',
    startPageId: 'p_a',
    version: 1,
    variables: [
      { id: 'k', name: '阶段标记', type: 'int', initial: 0 },
    ],
    pages: [
      {
        id: 'p_a', title: '页面 A（发送前）', body: 'k={{k}}',
        buttons: [{
          id: 'b_send', label: '发送 id1', style: 'primary',
          actions: [
            { id: 'a_send_id1', kind: 'request', command: 'demo.send', detail: 'id1', params: { seq: 1 } },
            { id: 'a_set_k', kind: 'set', varId: 'k', value: 1 },
            { id: 'a_goto_b', kind: 'goto', pageId: 'p_b' },
          ],
        }],
      },
      {
        id: 'p_b', title: '页面 B（发送后）', body: 'k={{k}}',
        buttons: [{
          id: 'b_pending', label: '再发一条未确认请求', style: 'secondary',
          actions: [
            { id: 'a_send_id2', kind: 'request', command: 'demo.ping', detail: 'id2-unconfirmed' },
          ],
        }],
      },
    ],
  };
}

function recoveryFlow() {
  return {
    id: '',
    name: 'check-recovery-branch',
    description: 'Abstract case recovery: a,b,c then fork d from a; active path is a,d.',
    startPageId: 'p_a',
    version: 1,
    variables: [
      { id: 'stage', name: '阶段', type: 'int', initial: 0 },
      { id: 'z', name: '旧分支标记', type: 'int', initial: 0 },
    ],
    pages: [
      {
        id: 'p_a', title: 'A 页', body: 'stage={{stage}} z={{z}}',
        buttons: [{
          id: 'b_a', label: '事件 a', style: 'primary',
          actions: [
            { id: 'a_a_stage', kind: 'set', varId: 'stage', value: 1 },
            { id: 'a_a_goto', kind: 'goto', pageId: 'p_b' },
          ],
        }],
      },
      {
        id: 'p_b', title: 'B 页（a 之后）', body: 'stage={{stage}} z={{z}}',
        buttons: [
          {
            id: 'b_b', label: '事件 b', style: 'primary',
            actions: [
              { id: 'a_b_stage', kind: 'set', varId: 'stage', value: 2 },
              { id: 'a_b_z', kind: 'set', varId: 'z', value: 20 },
              { id: 'a_b_goto', kind: 'goto', pageId: 'p_c' },
            ],
          },
          {
            id: 'b_d', label: '新事件 d（从 a 的历史点继续）', style: 'danger',
            actions: [
              { id: 'a_d_stage', kind: 'set', varId: 'stage', value: 4 },
              { id: 'a_d_goto', kind: 'goto', pageId: 'p_d' },
            ],
          },
        ],
      },
      {
        id: 'p_c', title: 'C 页（b 之后）', body: 'stage={{stage}} z={{z}}',
        buttons: [{
          id: 'b_c', label: '事件 c', style: 'primary',
          actions: [
            { id: 'a_c_stage', kind: 'set', varId: 'stage', value: 3 },
            { id: 'a_c_z', kind: 'set', varId: 'z', value: 30 },
            { id: 'a_c_goto', kind: 'goto', pageId: 'p_end' },
          ],
        }],
      },
      { id: 'p_end', title: 'C 分支终点', body: 'stage={{stage}} z={{z}}', buttons: [] },
      { id: 'p_d', title: 'D 新分支页', body: 'stage={{stage}} z={{z}}', buttons: [] },
    ],
  };
}

/* ---------------- groups ---------------- */

const normal = {
  name: 'normal',
  async run(c) {
    const driver = await createDriver();
    try {
      // The browser app shell and assets must be served by the real Go service.
      const home = await driver.request('GET', '/');
      c.equal(home.status, 200, 'normal: 首页 GET / 返回 200');
      c.ok((home.text || '').includes('DeviceFlow'), 'normal: 首页包含 DeviceFlow 界面');
      const appjs = await driver.request('GET', '/app.js');
      c.equal(appjs.status, 200, 'normal: /app.js 可访问');
      c.ok((appjs.text || '').includes('device-button'), 'normal: 前端播放器包含设备按钮渲染逻辑');

      const flow = await driver.api('POST', '/api/flows', normalFlow());
      const sess = await driver.api('POST', '/api/sessions', { flowId: flow.id, name: 'check-normal' });
      const sid = sess.session.id;
      c.equal(sess.session.steps.length, 1, 'normal: 新会话只有 root 初始步');

      const res = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_run', nonce: 'normal-click-1' });
      const step = res.step;

      c.equal(step.varsBefore.x, 0, 'normal: 条件求值前变量 x=0');
      c.equal(step.assignments.length, 2, 'normal: 同一步按钮包含两个赋值动作');
      c.equal(step.assignments[0].expression, 'x+1', 'normal: 第一个赋值是 x=x+1');
      c.equal(step.assignments[0].before, 0, 'normal: 第一个赋值前 x=0');
      c.equal(step.assignments[0].after, 1, 'normal: 第一个赋值按声明顺序执行后 x=1');
      c.equal(step.assignments[1].before, 1, 'normal: 第二个赋值观察到前一个赋值的结果（顺序执行）');
      c.equal(step.assignments[1].after, 2, 'normal: 第二个 x=x+1 后 x=2');
      c.equal(step.varsAfter.x, 2, 'normal: 完成后 x=2（与 expected 一致）');

      const guard = step.conditions.find(t => t.actionId === 'g_guard');
      c.ok(!!guard, 'normal: 记录了 guard 的条件判定轨迹');
      c.equal(guard.expr, 'x==0', 'normal: guard 为 x==0');
      c.equal(guard.result, true, 'normal: 进入动作前 guard 为真');
      c.equal(guard.snapshot.x, 0, 'normal: guard 基于动作发生前快照 x=0 求值');
      c.equal(guard.matched, true, 'normal: guard 被选中作为跳转');
      c.equal(step.pageAfterId, 'p_true', 'normal: guard 为真跳转到 p_true，而不是赋值后才会命中的 p_false');

      const reopened = await driver.api('GET', `/api/sessions/${sid}`);
      const saved = reopened.session.steps.find(s => s.id === step.id);
      c.equal(saved.varsAfter.x, 2, 'normal: 重新打开播放后结果 x=2 已持久化');
      c.ok(reopened.branches.some(b => b.id === step.branchId), 'normal: 会话视图包含当前分支');

      // Idempotent nonce: a double submit with the same nonce returns the same step.
      const again = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_run', nonce: 'normal-click-1' });
      c.equal(again.duplicate, true, 'normal: 相同 nonce 的重复提交被幂等去重');
      c.equal(again.step.id, step.id, 'normal: 重复提交返回同一步骤，不产生第二次执行');
    } finally {
      await driver.close();
    }
  },
};

const counterexample = {
  name: 'counterexample',
  async run(c) {
    const driver = await createDriver();
    try {
      const flow = await driver.api('POST', '/api/flows', counterexampleFlow());
      const sess = await driver.api('POST', '/api/sessions', { flowId: flow.id, name: 'check-counterexample' });
      const sid = sess.session.id;
      const rootId = sess.session.steps[0].id;

      // events: send:id1
      const send = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_send', nonce: 'ce-send' });
      const sendStep = send.step;
      const id1 = send.createdRequests[0].id;
      c.equal(send.createdRequests.length, 1, 'counterexample: 发送动作产生恰好一条带唯一 ID 的请求');
      c.ok(id1 && id1.length > 8, 'counterexample: 请求拥有唯一 ID（' + id1 + '）');
      c.equal(sendStep.pageAfterId, 'p_b', 'counterexample: 发送步完成后页面为 p_b');
      c.equal(sendStep.varsAfter.k, 1, 'counterexample: 发送步变量 k=1');

      // event: confirm:id1
      const confirmed = await driver.api('POST', `/api/collector/requests/${encodeURIComponent(id1)}/confirm`, { note: 'device ack' });
      c.equal(confirmed.request.status, 'confirmed', 'counterexample: id1 经收集器确认为 confirmed');

      // action: rewind — reconstruct the step BEFORE the send (root / page A).
      const rootView = await driver.api('GET', `/api/sessions/${sid}/steps/${rootId}`);
      c.equal(rootView.pageAfterId, 'p_a', 'counterexample: 回退到起点只重建页面为 p_a');
      c.equal(rootView.vars.k, 0, 'counterexample: 回退重建变量 k=0');

      // action: replay — rebuild the recorded send step (read-only reconstruction).
      const replayView = await driver.api('GET', `/api/sessions/${sid}/steps/${sendStep.id}`);
      c.equal(replayView.pageAfterId, 'p_b', 'counterexample: replay 重建发送步页面 p_b');
      c.equal(replayView.vars.k, 1, 'counterexample: replay 重建当时变量 k=1');

      const collAfterRewind = await driver.api('GET', `/api/collector/requests?sessionId=${sid}`);
      c.equal(collAfterRewind.requests.length, 1, 'counterexample: 回退/重建后收集器仍只有一次 id1');
      c.equal(collAfterRewind.requests.find(r => r.id === id1).status, 'confirmed', 'counterexample: id1 仍为已确认');

      // Reopen the same playback (fresh GET, as the UI does on open).
      const reopened = await driver.api('GET', `/api/sessions/${sid}`);
      c.equal(reopened.requests.length, 1, 'counterexample: 重复打开同一次播放不重复发请求');
      c.equal(reopened.requests.find(r => r.id === id1).status, 'confirmed', 'counterexample: 重开后已确认请求状态不变');

      // Restart the real backend against the same data directory (process reopen).
      await driver.restart();
      const afterRestart = await driver.api('GET', `/api/sessions/${sid}`);
      c.equal(afterRestart.requests.length, 1, 'counterexample: 服务重启后收集器仍只有一条 id1 记录');
      c.equal(afterRestart.requests.find(r => r.id === id1).status, 'confirmed', 'counterexample: 重启后 id1 保持已确认（持久化，未重发）');

      // An unconfirmed request is shown separately and never masquerades as done.
      const pendingSend = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_pending', nonce: 'ce-pending' });
      const id2 = pendingSend.createdRequests[0].id;
      c.equal(pendingSend.createdRequests.length, 1, 'counterexample: 新动作产生新的唯一请求 id2');
      const coll = await driver.api('GET', `/api/collector/requests?sessionId=${sid}`);
      const r2 = coll.requests.find(r => r.id === id2);
      c.ok(!!r2, 'counterexample: 未确认请求在收集器中单独显示');
      c.equal(r2.status, 'pending', 'counterexample: 未确认请求状态为 pending，不能伪装成已完成');
      const reopened2 = await driver.api('GET', `/api/sessions/${sid}`);
      c.equal(reopened2.requests.find(r => r.id === id2).status, 'pending', 'counterexample: 重开后未确认请求仍是 pending');
      c.equal(reopened2.requests.filter(r => r.id === id1).length, 1, 'counterexample: id1 自始至终只有一条，回退/重开/重启均未重复发送');

      // The demo flow id is reserved and the seeded demo session is optional;
      // assert the health endpoint is part of the real service.
      const health = await driver.api('GET', '/api/health');
      c.equal(health.ok, true, 'counterexample: 真实服务健康检查正常');
    } finally {
      await driver.close();
    }
  },
};

const recovery = {
  name: 'recovery',
  async run(c) {
    const driver = await createDriver();
    try {
      const flow = await driver.api('POST', '/api/flows', recoveryFlow());
      const sess = await driver.api('POST', '/api/sessions', { flowId: flow.id, name: 'check-recovery' });
      const sid = sess.session.id;
      const rootId = sess.session.steps[0].id;

      // timeline a -> b -> c on the main branch
      const playA = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_a', nonce: 'rc-a' });
      const stepA = playA.step;
      const playB = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_b', nonce: 'rc-b' });
      const stepB = playB.step;
      const playC = await driver.api('POST', `/api/sessions/${sid}/play`, { buttonId: 'b_c', nonce: 'rc-c' });
      const stepC = playC.step;

      c.equal(stepA.varsAfter.stage, 1, 'recovery: 事件 a 后 stage=1');
      c.equal(stepB.varsAfter.stage, 2, 'recovery: 事件 b 后 stage=2');
      c.equal(stepC.varsAfter.stage, 3, 'recovery: 事件 c 后 stage=3');
      c.equal(stepC.varsAfter.z, 30, 'recovery: 旧分支 c 写入 z=30');
      c.equal(stepC.pageAfterId, 'p_end', 'recovery: c 到达终点页');

      // rewind_to a: reconstruct step A's page/variables (read-only).
      const rewindA = await driver.api('GET', `/api/sessions/${sid}/steps/${stepA.id}`);
      c.equal(rewindA.pageAfterId, 'p_b', 'recovery: 回到 a 查看当时页面（a 后落在 B 页）');
      c.equal(rewindA.vars.stage, 1, 'recovery: a 当时 stage=1');
      c.equal(rewindA.vars.z, 0, 'recovery: a 当时 z 仍为初始 0（b/c 的影响尚未发生）');

      // new_event d continued FROM a (explicit fromStepId) -> must fork.
      const d = await driver.api('POST', `/api/sessions/${sid}/play`, {
        buttonId: 'b_d',
        fromStepId: stepA.id,
        nonce: 'rc-d-from-a',
      });
      const stepD = d.step;
      c.equal(stepD.parentId, stepA.id, 'recovery: d 的父步骤是 a');
      c.ok(stepD.branchId !== stepA.branchId, 'recovery: 从已有未来的 a 继续操作生成新分支');
      c.equal(d.view.session.activeBranchId, stepD.branchId, 'recovery: 新分支成为活动分支');
      c.equal(stepD.varsBefore.stage, 1, 'recovery: d 的前置变量来自 a 的快照 stage=1');
      c.equal(stepD.varsBefore.z, 0, 'recovery: d 的前置 z=0，没有混入 b/c 的状态');
      c.equal(stepD.varsAfter.stage, 4, 'recovery: 新事件 d 把 stage 置为 4');
      c.equal(stepD.varsAfter.z, 0, 'recovery: 新分支上 z 保持 0，b,c 的 z=20/30 不影响当前变量');
      c.equal(stepD.pageAfterId, 'p_d', 'recovery: d 跳转到 D 新分支页');

      // Branch list describes main (a,b,c) and the fork (a,d).
      c.equal(d.view.branches.length, 2, 'recovery: 会话共有两个分支链');
      const fork = d.view.branches.find(x => x.id === stepD.branchId);
      c.ok(!!fork, 'recovery: 分支列表包含新分支');
      c.equal(fork.originStepId, stepA.id, 'recovery: 新分支的分叉点是 a');
      c.equal(fork.headStepId, stepD.id, 'recovery: 新分支头部是 d');

      // Old branch future is intact and still switchable; its state is untouched.
      const switchedMain = await driver.api('POST', `/api/sessions/${sid}/branch`, { branchId: 'main' });
      const mainHead = switchedMain.session.steps.find(s => s.id === switchedMain.branches.find(x => x.isMain).headStepId);
      c.equal(mainHead.id, stepC.id, 'recovery: 切回主线后头部仍是 c');
      c.equal(mainHead.varsAfter.stage, 3, 'recovery: 旧分支 c 的 stage=3 完好');
      c.equal(mainHead.varsAfter.z, 30, 'recovery: 旧分支 c 的 z=30 完好，未被新分支改写');

      const switchedFork = await driver.api('POST', `/api/sessions/${sid}/branch`, { branchId: stepD.branchId });
      const forkHead = switchedFork.session.steps.find(s => s.id === stepD.id);
      c.equal(forkHead.varsAfter.stage, 4, 'recovery: 切到新分支活动状态为 a,d 的 stage=4');
      c.equal(forkHead.varsAfter.z, 0, 'recovery: 活动分支 a,d 的变量不含 b,c 痕迹');

      // Parent-chain check: active new path is exactly root -> a -> d.
      const byId = new Map(switchedFork.session.steps.map(s => [s.id, s]));
      const chain = [];
      let cur = stepD;
      while (cur) { chain.unshift(cur); cur = cur.parentId ? byId.get(cur.parentId) : null; }
      c.equal(chain.map(s => s.kind === 'root' ? 'root' : s.buttonId).join('>'), 'root>b_a>b_d', 'recovery: 新分支链为 root→a→d');

      const mainChain = [];
      cur = stepC;
      while (cur) { mainChain.unshift(cur); cur = cur.parentId ? byId.get(cur.parentId) : null; }
      c.equal(mainChain.map(s => s.kind === 'root' ? 'root' : s.buttonId).join('>'), 'root>b_a>b_b>b_c', 'recovery: 旧分支链 root→a→b→c 完整保留');

      // All four steps still exist in the append-only tree (no state mixing).
      const ids = new Set(switchedFork.session.steps.map(s => s.id));
      c.ok(ids.has(stepA.id) && ids.has(stepB.id) && ids.has(stepC.id) && ids.has(stepD.id), 'recovery: a,b,c,d 四个步骤都保留在步骤树中');
    } finally {
      await driver.close();
    }
  },
};

export const checks = [normal, counterexample, recovery];

// Allow direct execution for local debugging: node test/checks.mjs
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const c = {
    equal(a, b, msg) {
      assert.deepEqual(a, b, msg);
      console.log('  ✓', msg);
    },
    ok(v, msg) {
      assert.ok(v, msg);
      console.log('  ✓', msg);
    },
  };
  for (const group of checks) {
    console.log('\n== group:', group.name);
    await group.run(c);
  }
  console.log('\nALL_CHECK_GROUPS_PASSED');
}
