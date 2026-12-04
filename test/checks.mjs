/*
 * test/checks.mjs —— 真实实现检查（Node 标准库，无第三方依赖）
 *
 * 被测对象就是 APK 内 WebView 加载的同一份 bridge-core.js，
 * 存储换成与 AndroidBridge 同形的内存适配器；路由、握手、
 * 待领取区、回执去重规则没有第二份实现。
 *
 * 分组对应 materials/cases.json：
 *   normal        结果归属发起草稿，切到另一草稿时只进待领取区
 *   counterexample 交付/确认/重载/重放，草稿只插入一次
 *   recovery      取消不清草稿、权限/失效报错无假完成、进程回收后接续
 */
import {createRequire} from 'node:module';

const require = createRequire(import.meta.url);
const BridgeCore = require('../app/src/main/assets/web/bridge-core.js');

const {CoreState, createMemoryStorage, newId} = BridgeCore;
const DRAFTS = ['A', 'B'];

function openWith(storage) {
  const state = CoreState.open(storage, DRAFTS);
  /* 与 app.js 启动路径一致：打开后立刻以新实例身份握手当前草稿 */
  state.handshake(newId('inst'), state.currentDraftId);
  return state;
}

function countOccurrences(haystack, needle) {
  let count = 0;
  let pos = 0;
  while ((pos = haystack.indexOf(needle, pos)) !== -1) {
    count += 1;
    pos += needle.length;
  }
  return count;
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const storage = createMemoryStorage();
      const state = openWith(storage);

      state.drafts.get('A').edit('aaa');
      state.drafts.get('B').edit('bbb');
      state.persist();
      const versionA = state.drafts.get('A').version;

      /* 点击选择前：请求身份与发起草稿版本先落盘 */
      const req = state.beginPick('A');
      c.ok(/^req_/.test(req.id), '请求生成了持久化身份 requestId');
      c.equal(req.draftId, 'A', '请求记录发起草稿');
      c.equal(req.draftVersion, versionA, '请求记录发起时的草稿版本');
      c.equal(req.status, 'awaiting', '请求初始为等待中');

      /* 用户在选择器期间切换到另一草稿并以新实例握手 */
      state.switchDraft('B');
      state.handshake(newId('inst'), 'B');
      c.equal(state.currentDraftId, 'B', '当前草稿已切到 B');

      /* 选择器返回：cases.json/normal 期望——进入 A 的待领取区，不插入 B */
      const routed = state.routeResult(req.id, {fileName: 'f.txt', text: 'TEXT'});
      c.equal(routed.kind, 'inbox', '草稿不匹配时结果进入待领取区而非直接交付');
      c.equal(state.drafts.get('B').content, 'bbb', '当前草稿 B 内容未被插入');
      c.equal(state.drafts.get('A').content, 'aaa', '发起草稿 A 在确认前内容也不变');
      c.ok((state.inbox.get('A') || []).includes(routed.result.id),
        '结果登记在 A 的待领取区');
      c.ok(!(state.inbox.get('B') || []).length, 'B 的待领取区保持为空');

      /* 回到 A：新页面实例握手后才能看到并领取该结果 */
      state.switchDraft('A');
      const hs = state.handshake(newId('inst'), 'A');
      c.equal(hs.inbox.length, 1, '握手只取回本草稿的待领取项');
      c.equal(hs.inbox[0].id, routed.result.id, '待领取项就是先前的结果');

      const claimed = state.claim(routed.result.id);
      c.equal(claimed.alreadyApplied, false, '首次领取不是重复项');
      const done = state.confirmInsert(routed.result.id);
      c.equal(done.ok, true, '网页确认插入成功');
      c.equal(state.drafts.get('A').content.includes('TEXT'), true, 'A 得到文件文本');
      c.equal(state.drafts.get('B').content, 'bbb', 'B 自始至终未被改动');

      /* 回执已持久化：模拟进程重建后仍然查得到 */
      const reloaded = CoreState.open(storage, DRAFTS);
      c.ok(reloaded.hasReceipt('A', routed.result.id), '插入回执在重建后仍持久存在');
      c.equal(reloaded.drafts.get('B').content, 'bbb', '重建后 B 内容依旧不变');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const storage = createMemoryStorage();
      const state = openWith(storage);
      state.drafts.get('A').edit('base');
      state.persist();

      /* deliver -> ack -> reload -> redeliver（cases.json/counterexample） */
      const req = state.beginPick('A');
      const first = state.routeResult(req.id, {fileName: 'r1.txt', text: 'R1_TEXT'});
      c.equal(first.kind, 'deliver', '同一草稿已握手实例直接交付');
      c.equal(first.result.status, 'ready', '交付后等待网页确认，尚无完成态');

      const ack = state.confirmInsert(first.result.id);
      c.equal(ack.ok, true, '首次确认写入回执并追加文本');
      const contentAfterAck = state.drafts.get('A').content;
      c.equal(countOccurrences(contentAfterAck, 'R1_TEXT'), 1, '文本只插入了一次');

      /* 重复确认（网页刷新后用户/回调再次触发）必须被回执拦截 */
      const again = state.confirmInsert(first.result.id);
      c.equal(again.duplicate, true, '同一 resultId 二次确认被判重复');
      c.equal(state.drafts.get('A').content, contentAfterAck, '重复确认不改动草稿');

      /* 网页重载 / 进程恢复：从持久化存储重新打开，活实例失效 */
      const reloaded = CoreState.open(storage, DRAFTS);
      c.equal(reloaded.instance, null, '重建后没有继承旧页面实例，必须重新握手');
      const replay = reloaded.redeliver(first.result.id);
      c.equal(replay.kind, 'already-applied', '重载后的重复结果回调被回执拦截');
      c.equal(countOccurrences(reloaded.drafts.get('A').content, 'R1_TEXT'), 1,
        '重放之后草稿仍然只插入一次');

      /* 再握手再确认一次，依旧不能二次插入 */
      reloaded.handshake(newId('inst'), 'A');
      const third = reloaded.confirmInsert(first.result.id);
      c.equal(third.duplicate, true, '重建后再次确认仍是重复');
      c.equal(reloaded.drafts.get('A').content, contentAfterAck,
        '任何重复路径都不会产生第二次插入');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      /* --- 1) 用户取消：草稿仍为 old，没有插入回执 --- */
      const storage = createMemoryStorage();
      const state = openWith(storage);
      state.drafts.get('A').edit('old');
      state.persist();

      const cancelReq = state.beginPick('A');
      state.routeCancel(cancelReq.id);
      c.equal(state.drafts.get('A').content, 'old', '取消选择不清空、不改动草稿');
      c.equal(cancelReq.status, 'cancelled', '请求被标记为已取消');
      c.equal((state.receipts.get('A') || []).length, 0, '取消不产生任何插入回执');

      /* --- 2) 拿不到读取权限/文件失效：明确报错且无虚假完成状态 --- */
      const errReq = state.beginPick('A');
      state.routeError(errReq.id, 'PERMISSION_DENIED', '无法取得读取权限');
      c.equal(errReq.status, 'error', '请求进入明确错误状态');
      c.equal(errReq.error.code, 'PERMISSION_DENIED', '保留可读错误码');
      c.equal(state.drafts.get('A').content, 'old', '读取失败时草稿保持原样');
      c.equal((state.receipts.get('A') || []).length, 0, '错误不产生插入回执');
      c.equal(errReq.resultId, null, '错误路径不生成结果记录，没有假完成态');

      const deadReq = state.beginPick('A');
      state.routeError(deadReq.id, 'DOCUMENT_UNAVAILABLE', '文件已失效');
      c.equal(deadReq.error.code, 'DOCUMENT_UNAVAILABLE', '文件失效同样是显式错误');
      c.equal(state.drafts.get('A').content, 'old', '连续失败后草稿仍为 old');

      /* --- 3) 进程被系统回收：请求已落盘，恢复后结果仍能找到发起者 --- */
      const storage2 = createMemoryStorage();
      const beforeKill = openWith(storage2);
      const liveReq = beforeKill.beginPick('A');
      const savedVersion = liveReq.draftVersion;
      /* 模拟进程死亡：丢弃内存对象，只从持久化存储恢复 */
      const restored = CoreState.open(storage2, DRAFTS);
      c.equal(restored.instance, null, '恢复后无活实例，结果不能绕过握手');
      const found = restored.requireRequest(liveReq.id);
      c.equal(found.draftId, 'A', '台账请求身份在恢复后仍可定位发起草稿');
      c.equal(found.draftVersion, savedVersion, '发起草稿版本一并恢复');

      const routedAfterDeath = restored.routeResult(liveReq.id,
        {fileName: 'after-death.txt', text: 'BACK_FROM_DEAD'});
      c.equal(routedAfterDeath.kind, 'inbox',
        '未握手期间返回的结果先入待领取区，绝不自动插入当前文档');
      c.equal(restored.drafts.get('A').content, '', '自动插入没有发生');

      const hs = restored.handshake(newId('inst'), 'A');
      c.equal(hs.inbox.length, 1, '新页面实例握手后取出待领取结果');
      restored.confirmInsert(hs.inbox[0].id);
      c.ok(restored.drafts.get('A').content.includes('BACK_FROM_DEAD'),
        '恢复并领取后文本才插入发起草稿');

      const restoredAgain = CoreState.open(storage2, DRAFTS);
      c.ok(restoredAgain.hasReceipt('A', routedAfterDeath.result.id),
        '确认后的回执再次重建依然存在');

      /* --- 4) 旋转重建但同草稿新实例：握手后可以正常直接交付 --- */
      const storage3 = createMemoryStorage();
      const s3 = openWith(storage3);
      const req3 = s3.beginPick('A');
      const rotated = CoreState.open(storage3, DRAFTS);
      rotated.handshake(newId('inst'), 'A');
      const routed3 = rotated.routeResult(req3.id, {fileName: 'rot.txt', text: 'ROT'});
      c.equal(routed3.kind, 'deliver', '同草稿新页面实例握手后结果直接交付');

      /* --- 5) 已交付但未确认的结果，在切走/重建后由握手收进待领取区 --- */
      const storage4 = createMemoryStorage();
      const s4 = openWith(storage4);
      const req4 = s4.beginPick('A');
      const delivered = s4.routeResult(req4.id, {fileName: 'pending.txt', text: 'PENDING'});
      c.equal(delivered.kind, 'deliver', '结果先交付给当前实例等待确认');
      /* 用户没确认就切到 B，随后进程重建，恢复时当前草稿是 B */
      s4.switchDraft('B');
      const restored4 = CoreState.open(storage4, DRAFTS);
      restored4.handshake(newId('inst'), 'B');
      c.equal((restored4.inbox.get('A') || []).length, 0,
        '握手 B 不会动 A 的数据');
      restored4.switchDraft('A');
      const hsA = restored4.handshake(newId('inst'), 'A');
      c.equal(hsA.inbox.length, 1, '回到 A 重新握手后未确认结果被收进待领取区');
      c.equal(hsA.inbox[0].id, delivered.result.id, '正是那条未确认结果');
      c.equal(restored4.drafts.get('A').content, '', '全过程没有发生自动插入');
    },
  },
];
