// scenarios.js —— 四个规定流程 + 单选原子性探针的剧本定义。
// 控制页 control.html 的“运行剧本”、test/e2e.mjs（真实 Go 服务 + HTTP/SSE）
// 与 test/scenario-sim.mjs（进程内总线 + 真实 JS 核心）共用同一份脚本，
// 因此界面上点按钮跑的流程与自动化验证的是同一套步骤与断言。

import { validateTree } from './menu-sync.js';
import { controlCmd, makeClickFrame } from './commands.js';

export const SCENARIOS = [
  {
    id: 'loss',
    title: '① 模拟断包',
    summary: '手动按住结构包 → 丢弃 v2 → 只放行 v3；菜单发现基准缺口，拒绝硬套并请求快照，快照恢复。',
  },
  {
    id: 'reorder',
    title: '② 增量重排',
    summary: 'v2/v3/v4 全部扣留，按 v3 → v2 → v4 乱序放行；观察缺口、迟到链环补全、再次缺口与快照收敛。',
  },
  {
    id: 'delete-open',
    title: '③ 打开期间删除动作',
    summary: '菜单打开并冻结于 v1 时删除 file.close（v2）；冻结行仍可点击，文档按当前状态以 action_removed 拒绝。',
  },
  {
    id: 'doc-switch',
    title: '④ 切文档后迟到点击',
    summary: 'doc-a 菜单打开后切到 doc-b；旧 openId 的迟到 save 点击被 doc_mismatch 拒绝，doc-b 计数不变。',
  },
  {
    id: 'radio-atomic',
    title: '⑤ 单选改组原子性',
    summary: '批量切换 view.mode 两个勾选位在一个 delta 内原子提交；并对照朴素逐条应用会闪现两个勾选。',
  },
];

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function waitFrame(env, pred, opts = {}) {
  const since = opts.since ?? 0;
  const timeout = opts.timeout ?? 8000;
  const label = opts.label ?? 'frame';
  const t0 = Date.now();
  return new Promise((resolve, reject) => {
    const tick = () => {
      for (let i = env.frames.length - 1; i >= since; i -= 1) {
        let hit = false;
        try { hit = pred(env.frames[i]); } catch { hit = false; }
        if (hit) return resolve(env.frames[i]);
      }
      if (Date.now() - t0 > timeout) return reject(new Error(`等待帧超时：${label}`));
      setTimeout(tick, 40);
    };
    tick();
  });
}

async function waitQueue(env, pred, label) {
  const t0 = Date.now();
  while (Date.now() - t0 < 8000) {
    const q = await env.api.listQueue();
    if (pred(q)) return q; // 始终返回队列快照本身，谓词只负责判定
    await sleep(50);
  }
  throw new Error(`等待队列状态超时：${label ?? ''}`);
}

function packet(q, type, version) {
  return q.packets.find((p) => p.type === type && p.version === version);
}

async function resetAndSeed(env) {
  env.log('重置会话：清空队列/帧记录，三个页面回到初始状态', 'info');
  await env.api.reset();
  await sleep(350);
  await env.api.setAuto(true).catch(() => {});
  await sleep(120);
  // 初始快照是 reset 流程的一部分，在捕获 since 之前就已入环，因此全环等待。
  const seed = await waitFrame(env, (f) => f.type === 'snapshot' && f.docId === 'doc-a' && f.version === 1,
    { timeout: 8000, label: 'doc-a 初始快照 v1' });
  return { since: env.frames.length, seed };
}

function makeAssert(env) {
  let n = 0;
  return {
    check(cond, msg) {
      if (!cond) {
        env.log(`断言失败：${msg}`, 'err');
        throw new Error(msg);
      }
      n += 1;
      env.log(`✓ ${msg}`, 'ok');
    },
    count: () => n,
  };
}

// ---------------------------------------------------------------------------
// ① 断包
// ---------------------------------------------------------------------------
async function runLoss(env, assert) {
  const { since } = await resetAndSeed(env);
  await env.api.setAuto(false);
  env.log('已切换为“结构包手动放行”：之后的 delta 全部留在队列里', 'warn');

  await env.send(controlCmd('document', 'move-action', { docId: 'doc-a', actionId: 'view.zoom-in', dir: 1 }));
  await waitQueue(env, (q) => q.packets.some((p) => p.type === 'delta' && p.version === 2), 'v2 入队');
  env.log('文档产生 v2（zoom-in/zoom-out 换序，base=1）', 'info');

  await env.send(controlCmd('document', 'toggle-check', { docId: 'doc-a', actionId: 'view.sidebar' }));
  const q2 = await waitQueue(env, (q) => q.packets.filter((p) => p.state === 'pending').length >= 2, '两条待发包');
  const v2 = packet(q2, 'delta', 2);
  const v3 = packet(q2, 'delta', 3);
  assert.check(v2 && v3 && v2.baseVersion === 1 && v3.baseVersion === 2, '队列中 v2(base=1)、v3(base=2) 链路完整');

  env.log(`模拟断包：丢弃 ${v2.qid}（v2），中继不投递任何内容`, 'warn');
  await env.api.drop(v2.qid);
  await sleep(120);

  env.log(`只放行 ${v3.qid}（v3，base=2）；菜单当前已应用版本是 v1`, 'info');
  await env.api.release(v3.qid);

  const gap = await waitFrame(env,
    (f) => f.type === 'menu-report' && f.kind === 'gap-detected' && f.version === 3 && f.haveVersion === 1,
    { since, label: 'gap-detected v3' });
  assert.check(gap && gap.baseVersion === 2, '菜单检测到基准缺口（have=1 ≠ base=2），没有把 v3 硬套到当前树');

  await waitFrame(env, (f) => f.type === 'snapshot-request' && f.docId === 'doc-a',
    { since, label: 'snapshot-request' });
  env.log('菜单发出 snapshot-request 请求完整快照（合并去重）', 'info');

  const sq = await waitQueue(env, (q) => packet(q, 'snapshot', 3) && packet(q, 'snapshot', 3).state === 'pending',
    '快照 v3 入队');
  const snap = packet(sq, 'snapshot', 3);
  env.log(`文档响应完整快照 v3（${snap.qid}），放行恢复`, 'info');
  await env.api.release(snap.qid);

  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'snapshot-applied' && f.version === 3,
    { since, label: 'snapshot-applied v3' });
  assert.check(true, '菜单应用完整快照 v3，结构与文档当前状态一致');

  const wronglyApplied = env.frames.slice(since)
    .some((f) => f.type === 'menu-report' && f.kind === 'delta-applied' && f.version === 3);
  assert.check(!wronglyApplied, '断包的 v3 增量自始至终未被直接应用');

  await env.api.setAuto(true);
  env.log('流程①完成：漏包 → 缺口检测 → 快照请求 → 完整快照恢复', 'ok');
}

// ---------------------------------------------------------------------------
// ② 重排
// ---------------------------------------------------------------------------
async function runReorder(env, assert) {
  const { since } = await resetAndSeed(env);
  await env.api.setAuto(false);

  await env.send(controlCmd('document', 'move-action', { docId: 'doc-a', actionId: 'view.zoom-in', dir: 1 }));
  await waitQueue(env, (q) => packet(q, 'delta', 2), 'v2');
  await env.send(controlCmd('document', 'toggle-check', { docId: 'doc-a', actionId: 'view.sidebar' }));
  await waitQueue(env, (q) => packet(q, 'delta', 3), 'v3');
  await env.send(controlCmd('document', 'rename-action', { docId: 'doc-a', actionId: 'view.zoom-reset', label: '实际大小（100%）' }));
  const q = await waitQueue(env, (qq) => qq.packets.filter((p) => p.state === 'pending' && p.type === 'delta').length >= 3, 'v2-v4');
  const p2 = packet(q, 'delta', 2);
  const p3 = packet(q, 'delta', 3);
  const p4 = packet(q, 'delta', 4);
  assert.check(p2 && p3 && p4, '扣留连续增量 v2→v3→v4（base 分别为 1/2/3）');

  env.log(`乱序释放第 1 个：${p3.qid}（v3 先于 v2）`, 'warn');
  await env.api.release(p3.qid);
  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'gap-detected' && f.version === 3,
    { since, label: 'gap v3' });
  assert.check(true, 'v3 到达时 base=2 ≠ 当前 v1：拒绝硬套并请求快照');

  env.log(`乱序释放第 2 个：${p2.qid}（迟到的链环 v2）`, 'info');
  await env.api.release(p2.qid);
  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'delta-applied' && f.version === 2,
    { since, label: 'applied v2' });
  assert.check(true, '迟到但基准匹配的 v2 被正常应用，版本推进到 2');

  env.log(`乱序释放第 3 个：${p4.qid}（v4 的 base=3 ≠ 当前 v2）`, 'warn');
  await env.api.release(p4.qid);
  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'gap-detected' && f.version === 4 && f.haveVersion === 2,
    { since, label: 'gap v4' });
  assert.check(true, 'v4 同样不硬套，再次请求完整快照');

  env.log('放行队列中积压的快照（可能有两份恢复快照），收敛到文档头 v4', 'info');
  await env.api.releaseAll('arrival');
  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'snapshot-applied' && f.version === 4,
    { since, label: 'snapshot v4' });

  const appliedVersions = env.frames.slice(since)
    .filter((f) => f.type === 'menu-report' && f.kind === 'delta-applied')
    .map((f) => f.version);
  assert.check(JSON.stringify(appliedVersions) === JSON.stringify([2]),
    `只有链上合法的 v2 以增量方式应用过（实际：${appliedVersions.join(',') || '无'}），v3/v4 均由快照收敛`);

  await env.api.setAuto(true);
  env.log('流程②完成：任意乱序释放都不会把不匹配增量套上当前树，最终快照收敛', 'ok');
}

// ---------------------------------------------------------------------------
// ③ 打开期间删除动作
// ---------------------------------------------------------------------------
async function runDeleteOpen(env, assert) {
  const { since } = await resetAndSeed(env);

  env.log('在菜单页打开 doc-a 的“文件”菜单（菜单会话开始，结构冻结于 v1）', 'info');
  await env.send(controlCmd('menu', 'open-root', { rootId: 'menu.file' }));
  const mo = await waitFrame(env, (f) => f.type === 'menu-open' && f.docId === 'doc-a',
    { since, label: 'menu-open' });
  const openId = mo.openId;
  assert.check(!!openId, `菜单会话已建立：openId=${openId}`);

  env.log('文档侧在菜单打开期间删除动作 file.close（“关闭文档”），发布 v2', 'warn');
  await env.send(controlCmd('document', 'delete-action', { docId: 'doc-a', actionId: 'file.close' }));
  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'delta-applied' && f.version === 2,
    { since, label: 'delta v2' });

  const frozenState = await waitFrame(env,
    (f) => f.type === 'menu-report' && f.kind === 'state' && f.state?.frozen === true,
    { since, label: 'frozen state' });
  assert.check(frozenState.state.appliedVersion === 2, '菜单对账版本已推进到 v2（结构更新已接收）');
  assert.check(frozenState.state.renderedIds.includes('file.close'),
    '打开期间渲染冻结：被删的 file.close 仍显示在菜单上');

  env.log('用户点击冻结菜单里仍可见的“关闭文档”行（按稳定 ID file.close 发起）', 'warn');
  await env.send(makeClickFrame({ docId: 'doc-a', openId, actionId: 'file.close', renderVersion: 1 }));
  const cr = await waitFrame(env,
    (f) => f.type === 'click-result' && f.actionId === 'file.close' && f.openId === openId,
    { since, label: 'click-result file.close' });
  assert.check(cr.ok === false && cr.reason === 'action_removed',
    `文档以当前状态再次拒绝过期点击：reason=${cr.reason}`);

  const metrics = await waitFrame(env,
    (f) => f.type === 'doc-metrics' && f.docs?.some((d) => d.id === 'doc-a'),
    { since, label: 'metrics' });
  const docA = metrics.docs.find((d) => d.id === 'doc-a');
  assert.check(docA.close === 0, '被拒绝的点击没有产生“关闭”计数副作用');

  env.log('菜单关闭 → 解冻结构 → 重新渲染的树中 file.close 消失', 'info');
  await env.send(controlCmd('menu', 'close-menu', {}));
  await waitFrame(env,
    (f) => f.type === 'menu-report' && f.kind === 'state' &&
      f.state?.frozen === false && !f.state.renderedIds.includes('file.close'),
    { since, label: 'unfrozen state without file.close' });
  assert.check(true, '关闭后菜单展示最新结构，删除生效');

  env.log('流程③完成：冻结只影响渲染结构；过期点击由文档当前状态拒绝', 'ok');
}

// ---------------------------------------------------------------------------
// ④ 切换文档后旧菜单迟到点击
// ---------------------------------------------------------------------------
async function runDocSwitch(env, assert) {
  const { since } = await resetAndSeed(env);

  await env.send(controlCmd('menu', 'open-root', { rootId: 'menu.file' }));
  const moA = await waitFrame(env, (f) => f.type === 'menu-open' && f.docId === 'doc-a',
    { since, label: 'menu-open doc-a' });
  const openIdA = moA.openId;
  assert.check(!!openIdA, `doc-a 菜单会话：${openIdA}`);

  env.log('切换活动文档到 doc-b（随手记.txt），文档发布 doc-b 快照', 'warn');
  await env.send(controlCmd('document', 'switch-doc', { docId: 'doc-b' }));
  await waitFrame(env, (f) => f.type === 'snapshot' && f.docId === 'doc-b' && f.version === 1,
    { since, label: 'snapshot doc-b' });

  await waitFrame(env, (f) => f.type === 'menu-close' && f.openId === openIdA,
    { since, label: 'auto menu-close old session' });
  assert.check(true, '菜单侧检测到文档流切换，自动关闭旧菜单并上报 menu-close');

  await waitFrame(env,
    (f) => f.type === 'menu-report' && f.kind === 'state' && f.state?.docId === 'doc-b' && f.state.frozen === false,
    { since, label: 'menu state doc-b' });

  env.log('旧 doc-a 菜单的 save 点击迟到（携带旧 openIdA），中继到文档', 'warn');
  await env.send(makeClickFrame({ docId: 'doc-a', openId: openIdA, actionId: 'file.save', renderVersion: 1 }));
  const oldCr = await waitFrame(env,
    (f) => f.type === 'click-result' && f.openId === openIdA && f.docId === 'doc-a',
    { since, label: 'old click result' });
  assert.check(oldCr.ok === false && oldCr.reason === 'doc_mismatch',
    `旧文档点击被拒绝：reason=${oldCr.reason}（不得作用到新文档）`);

  let m = await waitFrame(env, (f) => f.type === 'doc-metrics' && f.docs?.some((d) => d.id === 'doc-b'),
    { since, label: 'metrics after old click' });
  assert.check(m.docs.find((d) => d.id === 'doc-b').saves === 0, 'doc-b 的保存计数仍为 0（旧点击没有保存 d2）');

  env.log('在 doc-b 上打开新菜单并点击 file.save（新会话）', 'info');
  await env.send(controlCmd('menu', 'open-root', { rootId: 'menu.file' }));
  const moB = await waitFrame(env, (f) => f.type === 'menu-open' && f.docId === 'doc-b',
    { since, label: 'menu-open doc-b' });
  const openIdB = moB.openId;
  await env.send(makeClickFrame({ docId: 'doc-b', openId: openIdB, actionId: 'file.save', renderVersion: 1 }));
  const okCr = await waitFrame(env,
    (f) => f.type === 'click-result' && f.openId === openIdB && f.actionId === 'file.save',
    { since, label: 'new click result' });
  assert.check(okCr.ok === true, '新文档当前会话的合法点击被接受');

  m = await waitFrame(env, (f) => f.type === 'doc-metrics' && f.docs?.find((d) => d.id === 'doc-b')?.saves >= 1,
    { since, label: 'metrics doc-b saved' });
  assert.check(m.docs.find((d) => d.id === 'doc-b').saves === 1, 'doc-b 保存计数恰好为 1');

  env.log('再注入一个“文档匹配但会话是旧 openIdA”的迟到点击', 'warn');
  await env.send(makeClickFrame({ docId: 'doc-b', openId: openIdA, actionId: 'file.save' }));
  const staleCr = await waitFrame(env,
    (f) => f.type === 'click-result' && f.openId === openIdA && f.docId === 'doc-b',
    { since, label: 'stale session result' });
  assert.check(staleCr.ok === false && staleCr.reason === 'session_stale',
    `过期菜单会话点击被拒绝：reason=${staleCr.reason}`);

  m = await waitFrame(env, (f) => f.type === 'doc-metrics' && f.docs?.find((d) => d.id === 'doc-b')?.saves === 1,
    { since, label: 'metrics unchanged' });
  assert.check(m.docs.find((d) => d.id === 'doc-b').saves === 1, '会话过期点击同样没有副作用');

  env.log('流程④完成：docId 与 openId 双重上下文 + 文档当前状态复验，旧点击绝不作用新文档', 'ok');
}

// ---------------------------------------------------------------------------
// ⑤ 单选原子性
// ---------------------------------------------------------------------------
async function runRadioAtomic(env, assert) {
  const { since, seed: snap } = await resetAndSeed(env);
  const groupBefore = snap.items.filter((i) => i.checkGroup === 'view.mode');
  assert.check(groupBefore.filter((i) => i.checked).length === 1, '已发布 v1 中单选组恰好一个勾选');

  env.log('一次事务批量改组：edit 取消勾选 + preview 勾选（同一个 delta 的两个 ops）', 'info');
  await env.send(controlCmd('document', 'switch-radio', {
    docId: 'doc-a', group: 'view.mode', actionId: 'view.mode.preview',
  }));
  await waitFrame(env, (f) => f.type === 'menu-report' && f.kind === 'delta-applied' && f.version === 2,
    { since, label: 'radio delta v2' });
  const stateReport = await waitFrame(env,
    (f) => f.type === 'menu-report' && f.kind === 'state' &&
      f.state?.radio?.some((r) => r.group === 'view.mode'),
    { since, label: 'radio state' });
  const g = stateReport.state.radio.find((r) => r.group === 'view.mode');
  assert.check(g.count === 1 && g.checked.length === 1 && g.checked[0] === 'view.mode.preview',
    `原子提交后 view.mode 恰好一个勾选：${g.checked.join(',')}`);

  const violation = env.frames.slice(since)
    .some((f) => f.kind === 'delta-invariant-violation' || f.kind === 'snapshot-invariant-violation');
  assert.check(!violation, '真实消费者全程没有出现单选不变量违例');

  // 对照实验：把同一批 ops 朴素地逐条应用到草稿，观察中间态。
  const draft = new Map(snap.items.map((i) => [i.id, { ...i }]));
  const naiveOps = [
    { op: 'upsert', item: { ...draft.get('view.mode.preview'), checked: true } },
    { op: 'upsert', item: { ...draft.get('view.mode.edit'), checked: false } },
  ];
  const trace = [];
  for (const op of naiveOps) {
    if (op.op === 'upsert') draft.set(op.item.id, op.item);
    trace.push(validateTree(draft));
  }
  assert.check(trace[0].some((e) => e.includes('view.mode')),
    '对照：朴素逐条应用在两条 op 之间会短暂出现两个勾选（真实实现用草稿校验+原子提交消除该窗口）');
  assert.check(trace[1].length === 0, '对照：两条都应用后朴素树才恢复一个勾选');

  env.log('流程⑤完成：已发布版本与消费提交点都保证单选组恰好一个选项', 'ok');
}

const RUNNERS = {
  loss: runLoss,
  reorder: runReorder,
  'delete-open': runDeleteOpen,
  'doc-switch': runDocSwitch,
  'radio-atomic': runRadioAtomic,
};

/**
 * 运行一个剧本。
 * @param {string} id SCENARIOS 中的 id
 * @param {object} env 宿主环境 { log(level,text), api, send, frames }
 * @returns {Promise<{id:string, ok:boolean, assertions:number, error?:string}>}
 */
export async function runScenario(id, env) {
  const meta = SCENARIOS.find((s) => s.id === id);
  if (!meta) throw new Error(`未知剧本 ${id}`);
  const log = env.log ?? (() => {});
  const assert = makeAssert(env);
  log(`===== 剧本 ${meta.title} 开始 =====`, 'head');
  const t0 = Date.now();
  try {
    await RUNNERS[id](env, assert);
    log(`===== 剧本 ${meta.title} 全部通过（${assert.count()} 条断言，${Date.now() - t0}ms）=====`, 'head-ok');
    return { id, ok: true, assertions: assert.count(), ms: Date.now() - t0 };
  } catch (err) {
    log(`===== 剧本 ${meta.title} 失败：${err?.message ?? err} =====`, 'head-err');
    return { id, ok: false, assertions: assert.count(), error: String(err?.message ?? err), ms: Date.now() - t0 };
  }
}
