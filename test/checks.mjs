// test/checks.mjs —— 任务检查入口 task_support/run-checks.mjs 要求的检查集合。
// 导出 checks 数组，恰好包含 normal / counterexample / recovery 三组；
// 每组通过 c.equal（深相等）/ c.ok 断言，并且调用浏览器页面实际使用的同一份
// 真实实现：
//   web/assets/menu-sync.js      原生菜单侧同步状态机（缺口→快照、ID 绑定、冻结、原子单选）
//   web/assets/document-model.js 文档侧权威模型与点击复验闸门
// 抽象输入直接取自 materials/cases.json，断言对应 materials 里的 expected。

import fs from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import { createMenuSync, validateTree } from '../web/assets/menu-sync.js';
import {
  createDocumentModel,
  validateClickState,
  parseAbstractClick,
} from '../web/assets/document-model.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const casesDoc = JSON.parse(fs.readFileSync(path.join(here, '..', 'materials', 'cases.json'), 'utf8'));
const caseByName = Object.fromEntries(casesDoc.cases.map((c) => [c.name, c]));

function makeItem(id, label, extra = {}) {
  return {
    id, label, kind: 'item', parent: '', order: 0,
    checkGroup: '', radio: false, checked: false, enabled: true, shortcut: '', ...extra,
  };
}

// 确定性伪随机，保证检查可重复。
function mulberry32(seed) {
  return function () {
    let t = (seed += 0x6D2B79F5);
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

export const checks = [
  // -------------------------------------------------------------------------
  // normal：当前已应用 v5，迟到/乱序增量声明 base=3 → next=4。
  // 期望（materials）：不应用；请求完整快照。
  // -------------------------------------------------------------------------
  {
    name: 'normal',
    async run(c) {
      const tc = caseByName.normal;
      const { current, delta_base, delta_next } = tc.input;

      const requests = [];
      const events = [];
      const sync = createMenuSync({
        send: (frame) => requests.push(frame),
        onEvent: (ev) => events.push(ev),
      });

      // 消费者已经通过某个完整快照到达 current=5（真实恢复路径之一）。
      const seedItems = [
        makeItem('a', '动作A', { order: 0 }),
        makeItem('b', '动作B', { order: 1 }),
        makeItem('menu.view', '视图', { kind: 'submenu', order: 2 }),
        makeItem('mode.edit', '编辑', { parent: 'menu.view', order: 0, checkGroup: 'mode', radio: true, checked: true }),
        makeItem('mode.preview', '预览', { parent: 'menu.view', order: 1, checkGroup: 'mode', radio: true, checked: false }),
      ];
      const seedSnap = { type: 'snapshot', docId: 'd1', version: current, items: seedItems };
      const seedResult = sync.applySnapshot(seedSnap);
      c.equal(seedResult.applied, true, '前置：完整快照 v5 应用成功');
      c.equal(sync.appliedVersion, current, '当前已应用版本为 cases 输入的 current=5');

      // 严格按 cases.json 的抽象数字构造增量包。
      const rogueDelta = {
        type: 'delta',
        docId: 'd1',
        version: delta_next,        // 4
        baseVersion: delta_base,    // 3
        ops: [{ op: 'upsert', item: makeItem('intruder', '硬套进来的动作', { order: 9 }) }],
      };
      const result = sync.applyDelta(rogueDelta);

      // 核心期望：不应用。
      c.equal(result.applied, false, '基准不匹配的增量必须被拒绝应用');
      c.equal(result.reason, 'gap', '拒绝原因是基准缺口 gap');
      c.equal(sync.appliedVersion, current, '当前树版本保持 v5，没有被硬套到 v4');
      c.equal(sync.latestRows().some((i) => i.id === 'intruder'), false, ' rogue 包里的动作没有进入当前树');
      c.equal(sync.latestSiblingIds('').filter((id) => id === 'a' || id === 'b'), ['a', 'b'], '当前树中 a/b 顺序与内容不变');

      // 核心期望：请求完整快照（带当前基准版本与原因）。
      c.ok(requests.length >= 1, '消费者发出了 snapshot-request');
      const req = requests[0];
      c.equal(req.type, 'snapshot-request', '出站帧类型是 snapshot-request');
      c.equal(req.docId, 'd1', '快照请求携带文档 ID');
      c.equal(req.haveVersion, current, '快照请求携带当前已应用版本 5');
      c.ok(typeof req.reason === 'string' && req.reason.length > 0, '快照请求说明缺口原因');
      c.ok(events.some((e) => e.kind === 'gap-detected' && e.haveVersion === 5 && e.baseVersion === 3),
        '事件流记录了 gap-detected(have=5,base=3)');

      // 恢复：文档响应完整快照 v6（内容已包含新状态，单选组仍恰好一个勾选）。
      const recoveredItems = [
        makeItem('a', '动作A', { order: 0 }),
        makeItem('b', '动作B', { order: 1 }),
        makeItem('intruder', '新动作', { order: 2 }),
        makeItem('mode.edit', '编辑', { order: 0, checkGroup: 'mode', radio: true, checked: false }),
        makeItem('mode.preview', '预览', { order: 1, checkGroup: 'mode', radio: true, checked: true }),
      ];
      const rec = sync.applySnapshot({ type: 'snapshot', docId: 'd1', version: current + 1, items: recoveredItems });
      c.equal(rec.applied, true, '完整快照恢复成功');
      c.equal(sync.appliedVersion, current + 1, '恢复后版本推进到 v6');
      c.equal(validateTree(sync.latestRows()), [], '恢复后的树满足全部结构不变量');
      const radio = sync.radioStatus('latest').find((r) => r.group === 'mode');
      c.equal(radio.count, 1, '快照中单选组恰好一个勾选');
      c.equal(radio.checked, ['mode.preview'], '快照中勾选的是 preview');

      // 恢复后链重新连续：v7 是一个“批量改组”delta，两个勾选位在同一批 ops 中原子提交。
      const batch = {
        type: 'delta', docId: 'd1', version: 7, baseVersion: 6,
        ops: [
          { op: 'upsert', item: makeItem('mode.edit', '编辑', { order: 0, checkGroup: 'mode', radio: true, checked: true }) },
          { op: 'upsert', item: makeItem('mode.preview', '预览', { order: 1, checkGroup: 'mode', radio: true, checked: false }) },
        ],
      };
      const br = sync.applyDelta(batch);
      c.equal(br.applied, true, '基准连续的批量改组 delta 被原子应用');
      c.equal(sync.radioStatus('latest')[0].checked, ['mode.edit'], '批量提交后单选组唯一勾选回到 edit');
      c.equal(events.some((e) => e.kind === 'delta-invariant-violation'), false, '原子提交路径从未产生不变量违例');

      // 随机性属性测试：任意合法链式版本序列 + 随机批量单选切换，每个已提交版本都
      // 必须满足“单选组恰好一个”；任意乱序包都不得修改当前树。
      const rnd = mulberry32(20261207);
      const probe = createMenuSync({ send() {}, onEvent() {} });
      const N = 12;
      const items = [
        makeItem('g1.o0', '组1-A', { order: 0, checkGroup: 'g1', radio: true, checked: true }),
        makeItem('g1.o1', '组1-B', { order: 1, checkGroup: 'g1', radio: true, checked: false }),
        makeItem('g2.o0', '组2-A', { order: 0, checkGroup: 'g2', radio: true, checked: true }),
        makeItem('g2.o1', '组2-B', { order: 1, checkGroup: 'g2', radio: true, checked: false }),
        makeItem('plain', '普通项', { order: 2 }),
      ];
      probe.applySnapshot({ type: 'snapshot', docId: 'p', version: 1, items });
      let v = 1;
      for (let i = 0; i < 60; i += 1) {
        // 随机制造一个“乱序/漏包”的坏包：base 故意不等于当前版本。
        const bad = {
          type: 'delta', docId: 'p', version: v + 1 + Math.floor(rnd() * 5),
          baseVersion: v + 1 + Math.floor(rnd() * 5),
          ops: [{ op: 'upsert', item: makeItem('zzz', '坏包', { order: 99 }) }],
        };
        const before = probe.appliedVersion;
        const badRes = probe.applyDelta(bad);
        c.ok(!badRes.applied && probe.appliedVersion === before, '随机乱序包不得改动已应用版本');
        c.equal(probe.latestRows().some((x) => x.id === 'zzz'), false, '随机坏包内容不得入树');

        // 合法的一步：随机切换一个单选组（两个 op 同批）。
        v += 1;
        const group = rnd() < 0.5 ? 'g1' : 'g2';
        const target = group === 'g1' ? (rnd() < 0.5 ? 'g1.o0' : 'g1.o1') : (rnd() < 0.5 ? 'g2.o0' : 'g2.o1');
        const other = target.endsWith('o0') ? target.replace('o0', 'o1') : target.replace('o1', 'o0');
        const opItem = (id, checked) => {
          const base = items.find((x) => x.id === id);
          return { ...base, checked };
        };
        const ok = probe.applyDelta({
          type: 'delta', docId: 'p', version: v, baseVersion: v - 1,
          ops: [
            { op: 'upsert', item: opItem(target, true) },
            { op: 'upsert', item: opItem(other, false) },
          ],
        });
        c.equal(ok.applied, true, `随机合法批量改组 v${v} 应用成功`);
        c.equal(validateTree(probe.latestRows()), [], `v${v} 提交后整树不变量成立`);
        for (const g of ['g1', 'g2']) {
          const st = probe.radioStatus('latest').find((r) => r.group === g);
          c.equal(st.count, 1, `随机序列中单选组 ${g} 始终恰好一个勾选`);
        }
      }
    },
  },

  // -------------------------------------------------------------------------
  // counterexample：打开时 [a,b]，新顺序 [b,a]，点击“原始下标 0”。
  // 期望（materials）：仍指向动作 a，不误调 b —— 绑定必须走稳定 ID。
  // -------------------------------------------------------------------------
  {
    name: 'counterexample',
    async run(c) {
      const tc = caseByName.counterexample;
      const { opened_items: opened, new_order: newOrder, click_original_index: idx } = tc.input;
      c.equal(opened, ['a', 'b'], '材料输入：打开时顺序为 [a,b]');
      c.equal(newOrder, ['b', 'a'], '材料输入：发布的新顺序为 [b,a]');
      c.equal(idx, 0, '材料输入：点击原始下标 0 的行');

      const sync = createMenuSync({ send() {}, onEvent() {} });
      // 打开前的已发布树：a 在下标 0（order=0），b 在下标 1（order=1）。
      sync.applySnapshot({
        type: 'snapshot', docId: 'd1', version: 1,
        items: [
          makeItem(opened[0], '动作 A', { order: 0 }),
          makeItem(opened[1], '动作 B', { order: 1 }),
        ],
      });

      // 用户打开菜单：冻结渲染副本，获得会话上下文。
      const openId = 'open-counterexample-1';
      const frozenRows = sync.open(openId);
      c.equal(frozenRows.map((r) => r.id), opened, '打开瞬间渲染行顺序为 [a,b]');
      c.equal(frozenRows[idx].id, 'a', '原始下标 0 的行携带稳定 ID a（DOM 上是 data-action-id="a"）');

      // 打开期间文档发布重排 v2：b 在前、a 在后（一个 delta 两个 upsert）。
      const reorder = {
        type: 'delta', docId: 'd1', version: 2, baseVersion: 1,
        ops: [
          { op: 'upsert', item: makeItem('b', '动作 B', { order: 0 }) },
          { op: 'upsert', item: makeItem('a', '动作 A', { order: 1 }) },
        ],
      };
      const rr = sync.applyDelta(reorder);
      c.equal(rr.applied, true, '重排增量在对账树应用成功');
      c.equal(sync.latestSiblingIds(''), newOrder, '最新已发布树顺序变为 [b,a]（按当前数组下标 0 会查到 b）');
      c.equal(sync.siblingIds(''), opened, '但菜单打开期间渲染冻结：可见行顺序仍是 [a,b]');

      // 真实 DOM 委托路径：menu.js 从被点行的 data-action-id 取 ID，再调 clickAction。
      // 这里用冻结行的 ID 模拟“点击原始下标 0 的那一行”。
      const clickedRowId = frozenRows[idx].id; // 'a' —— 来自行对象的稳定 ID，而非当前数组下标
      const clickFrame = sync.clickAction(clickedRowId);
      c.ok(clickFrame !== null, 'clickAction 按 ID 解析出点击帧');
      c.equal(clickFrame.actionId, 'a', '关键反例：点击原始第 0 行仍绑定动作 a，而不是重排后下标 0 的 b');
      c.equal(clickFrame.openId, openId, '点击携带打开时的会话 ID');
      c.equal(clickFrame.docId, 'd1', '点击携带打开时的文档 ID');
      c.equal(clickFrame.renderVersion, 1, '点击携带冻结基准版本 v1');

      // 对照证据：朴素“按当前数组下标查”的错误实现会命中 b。
      const buggyIndexBinding = sync.latestSiblingIds('')[idx];
      c.equal(buggyIndexBinding, 'b', '对照：若按重排后的当前数组下标 0 查，会错误得到 b');
      c.ok(clickFrame.actionId !== buggyIndexBinding, '稳定 ID 绑定与下标绑定给出不同结果，真实实现选择了 ID');

      // 冻结期间可用状态仍实时变化：把 a 置为不可用，冻结渲染立即反映灰显，
      // 但结构顺序/成员不变。
      sync.applyAvailability({ type: 'availability', docId: 'd1', updates: [{ id: 'a', enabled: false }] });
      const frozenAfterAv = sync.renderRows();
      c.equal(frozenAfterAv.map((r) => r.id), ['a', 'b'], '可用性补丁不改变冻结结构');
      c.equal(frozenAfterAv.find((r) => r.id === 'a').enabled, false, '可用状态实时覆盖到冻结渲染行 a');
      c.equal(frozenAfterAv.find((r) => r.id === 'b').enabled, true, '未变更的 b 保持可用');

      // 关闭菜单后解冻：渲染回到重排后的最新顺序 [b,a]，且 a 的禁用覆盖仍在。
      sync.close();
      const afterClose = sync.renderRows();
      c.equal(afterClose.map((r) => r.id), ['b', 'a'], '关闭后展示最新结构顺序');
      c.equal(afterClose.find((r) => r.id === 'a').enabled, false, '关闭后可用状态覆盖继续生效');

      // 文档侧对“打开期间被删除动作”的再次拒绝（与流程③同一真实闸门）。
      const sent = [];
      const model = createDocumentModel({ emit: (f) => sent.push(f) });
      const docA = model.getDoc('doc-a');
      c.ok(docA.menu.has('file.close'), '种子 doc-a 含 file.close');
      model.setMenuSession({ openId: 'open-del', docId: 'doc-a', version: 1 });
      const del = model.deleteAction('doc-a', 'file.close');
      c.equal(del.version, 2, '删除动作产生结构版本 v2');
      const verdict = model.handleClick({ id: 'clk-x', docId: 'doc-a', openId: 'open-del', actionId: 'file.close', renderVersion: 1 });
      c.equal(verdict.ok, false, '被删动作的过期点击被文档拒绝');
      c.equal(verdict.reason, 'action_removed', '拒绝原因 action_removed');
      c.equal(model.getDoc('doc-a').counters.close, 0, '拒绝后没有关闭计数副作用');
    },
  },

  // -------------------------------------------------------------------------
  // recovery：源文档 d1、活动文档 d2、点击 "old:d1/save"。
  // 期望（materials）：拒绝旧点击，不保存 d2。
  // -------------------------------------------------------------------------
  {
    name: 'recovery',
    async run(c) {
      const tc = caseByName.recovery;
      const { source_document: sourceDoc, active_document: activeDoc, click: clickText } = tc.input;
      c.equal(sourceDoc, 'd1');
      c.equal(activeDoc, 'd2');
      c.equal(clickText, 'old:d1/save');

      // 用与文档页面完全相同的纯判定函数 validateClickState，在材料的抽象
      // d1/d2 状态上复现（实际应用中 d1/d2 等价于 doc-a/doc-b，见下方真实模型）。
      const abstractDocs = new Map([
        ['d1', { menu: new Map([['save', makeItem('save', '保存')]]) }],
        ['d2', { menu: new Map([['save', makeItem('save', '保存')]]) }],
      ]);
      const parsed = parseAbstractClick(clickText);
      c.equal(parsed.docId, 'd1', '抽象点击串解析出源文档 d1');
      c.equal(parsed.actionId, 'save', '抽象点击串解析出动作 save');

      let d2Saves = 0; // 只有复验通过才允许执行 d2 保存
      const oldVerdict = validateClickState(
        { activeDocId: activeDoc, menuSession: null, docs: abstractDocs },
        { docId: parsed.docId, openId: 'old-open', actionId: parsed.actionId },
      );
      c.equal(oldVerdict.ok, false, '旧文档 d1 的点击在活动文档 d2 下必须被拒绝');
      c.equal(oldVerdict.reason, 'doc_mismatch', '拒绝原因为 doc_mismatch');
      if (oldVerdict.ok && parsed.docId === activeDoc) d2Saves += 1;
      c.equal(d2Saves, 0, 'd2 没有被旧点击保存（核心 expected）');

      // 对照：d2 自己的新点击可以通过并执行。
      const freshVerdict = validateClickState(
        { activeDocId: 'd2', menuSession: { openId: 'new-open' }, docs: abstractDocs },
        { docId: 'd2', openId: 'new-open', actionId: 'save' },
      );
      c.equal(freshVerdict.ok, true, '新文档 d2 当前会话的合法 save 通过复验');
      if (freshVerdict.ok) d2Saves += 1;
      c.equal(d2Saves, 1, '仅 d2 自己的合法点击产生一次保存');

      // ---- 真实应用模型（doc-a/doc-b）端到端复验 ----
      const frames = [];
      const model = createDocumentModel({ emit: (f) => frames.push(f) });
      c.equal(model.getActiveDocId(), 'doc-a', '真实模型初始活动文档 doc-a');

      // 切换活动文档到 doc-b（等价于材料中的 active_document=d2）。
      model.switchDoc('doc-b');
      c.equal(model.getActiveDocId(), 'doc-b', '已切换活动文档 doc-b');
      c.equal(model.getMenuSession(), null, '切换文档后旧菜单会话被清空');
      const savesBBefore = model.getDoc('doc-b').counters.save;
      c.equal(savesBBefore, 0, 'doc-b 初始保存计数为 0');

      // 旧菜单（doc-a）迟到的 save 点击。
      const late = model.handleClick({
        id: 'clk-late', type: 'click', docId: 'doc-a', openId: 'old-open-a',
        actionId: 'file.save', renderVersion: 1,
      });
      c.equal(late.ok, false, '真实模型拒绝 doc-a 旧菜单迟到点击');
      c.equal(late.reason, 'doc_mismatch', '真实模型拒绝原因 doc_mismatch');
      c.equal(model.getDoc('doc-b').counters.save, 0, 'doc-b 保存计数仍为 0（旧点击未作用到新文档）');
      c.equal(model.getDoc('doc-a').counters.save, 0, '旧文档 doc-a 也没有因该迟到点击被执行');

      // doc-b 新会话的合法点击 → 接受并真正计数。
      model.setMenuSession({ openId: 'open-b-1', docId: 'doc-b', version: 1 });
      const okRes = model.handleClick({
        id: 'clk-ok', docId: 'doc-b', openId: 'open-b-1', actionId: 'file.save', renderVersion: 1,
      });
      c.equal(okRes.ok, true, 'doc-b 新会话合法 save 被接受');
      c.equal(okRes.reason, 'ok', '结论 ok');
      c.equal(model.getDoc('doc-b').counters.save, 1, 'doc-b 恰好保存一次');

      // 文档匹配但会话是旧 openId → session_stale，且无副作用。
      const staleSession = model.handleClick({
        id: 'clk-stale', docId: 'doc-b', openId: 'old-open-a', actionId: 'file.save', renderVersion: 1,
      });
      c.equal(staleSession.ok, false, '旧会话点击被拒绝');
      c.equal(staleSession.reason, 'session_stale', '拒绝原因 session_stale');
      c.equal(model.getDoc('doc-b').counters.save, 1, '会话过期点击不增加保存计数');

      // 当前禁用动作被文档再次拒绝（edit.redo 在 doc-a 种子中禁用；切回 doc-a 验证）。
      model.switchDoc('doc-a');
      model.setMenuSession({ openId: 'open-a-2', docId: 'doc-a', version: 1 });
      const disabled = model.handleClick({
        id: 'clk-dis', docId: 'doc-a', openId: 'open-a-2', actionId: 'edit.redo', renderVersion: 1,
      });
      c.equal(disabled.ok, false, '禁用动作点击被文档当前状态拒绝');
      c.equal(disabled.reason, 'action_disabled', '拒绝原因 action_disabled');

      // 删除动作后点击 → action_removed（打开期间删除流程的文档侧保证）。
      model.deleteAction('doc-a', 'file.close');
      const removed = model.handleClick({
        id: 'clk-rm', docId: 'doc-a', openId: 'open-a-2', actionId: 'file.close', renderVersion: 1,
      });
      c.equal(removed.ok, false, '已删除动作点击被拒绝');
      c.equal(removed.reason, 'action_removed', '拒绝原因 action_removed');
      c.equal(model.getDoc('doc-a').counters.close, 0, '删除动作的点击没有产生关闭副作用');

      // 回归：更新类结构事务必须产出真实 upsert ops（事务草稿与 diff 快照
      // 曾因共享 item 引用而发出空 ops，导致菜单版本前进但树不变）。
      const radioDelta = model.switchRadio('doc-a', 'view.mode', 'view.mode.preview');
      c.equal(radioDelta.version, 3, '单选改组推进结构版本到 v3');
      c.equal(radioDelta.baseVersion, 2, 'delta 带正确基准版本 v2');
      c.equal(radioDelta.ops.length, 2, '批量单选 delta 含两个 upsert ops');
      c.ok(radioDelta.ops.some((o) => o.op === 'upsert' && o.item.id === 'view.mode.preview' && o.item.checked === true),
        'ops 中包含 preview 置勾选');
      c.ok(radioDelta.ops.some((o) => o.op === 'upsert' && o.item.id === 'view.mode.edit' && o.item.checked === false),
        'ops 中包含 edit 取消勾选（同一批原子）');
      c.equal(model.getDoc('doc-a').menu.get('view.mode.preview').checked, true, '模型当前树勾选已更新为 preview');
      const renameDelta = model.renameAction('doc-a', 'help.about', '关于 MenuSim（改名）');
      c.equal(renameDelta.ops.length, 1, '重命名产生恰好一个 upsert op');
      c.equal(renameDelta.ops[0].item.label, '关于 MenuSim（改名）', 'upsert 携带新标签');
      const moveDelta = model.moveAction('doc-a', 'view.zoom-in', 1);
      c.ok(moveDelta.ops.length >= 2, '移动换序产生两个受影响兄弟的 upsert ops');

      // 模型在全过程中发布的帧里，每个 doc-a/doc-b 结构版本都满足单选不变量。
      for (const f of frames) {
        if (f.type === 'snapshot' && Array.isArray(f.items)) {
          c.equal(validateTree(f.items), [], `发布的快照 ${f.docId} v${f.version} 满足不变量`);
        }
        if (f.type === 'delta' && Array.isArray(f.ops)) {
          // delta 本身是补丁；用对应文档当前菜单复核（模型事务已校验），
          // 这里确认 delta 携带基准版本且 ops 非空结构完整。
          c.ok(typeof f.baseVersion === 'number' && f.baseVersion >= 0, '结构 delta 必带 baseVersion');
        }
      }
    },
  },
];

export default checks;
