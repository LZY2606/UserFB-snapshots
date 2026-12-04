// 任务要求的检查入口数据：node task_support/run-checks.mjs 会导入本文件。
// 三组检查分别对应 materials/cases.json 的 normal / counterexample / recovery，
// 全部调用浏览器实际使用的同一份实现 web/engine.mjs（有限状态表运行时 + 校验器）。
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import {
  LAYERS,
  createSeedLayout,
  createSession,
  validateLayout,
} from '../web/engine.mjs';

const here = fileURLToPath(new URL('.', import.meta.url));
const casesDoc = JSON.parse(await readFile(new URL('../materials/cases.json', import.meta.url), 'utf8'));
const cases = Object.fromEntries(casesDoc.cases.map((c) => [c.name, c]));

export const checks = [
  {
    // 材料 normal：acute 前缀 fallback=´，未匹配键 x → 输出 ´x 并回根状态。
    name: 'normal',
    async run(c) {
      const tc = cases.normal;
      c.ok(tc && tc.input.prefix === 'acute', '材料 normal 用例存在且指定 acute 前缀');

      const seed = createSeedLayout();
      const seedReport = validateLayout(seed);
      c.ok(seedReport.valid, '材料示例布局通过状态表校验（无重复边 / 无死环 / 状态可达）');
      c.equal(seedReport.findings.filter((f) => f.severity === 'error').length, 0, '示例布局没有 error 级发现');

      const session = createSession(seed);

      // 等价于浏览器里点击默认层的 ' 死键（Quote）。
      const enter = session.press({ code: 'Quote' });
      c.equal(enter.type, 'prefix', '根状态 Quote 是前缀边');
      c.equal(session.stateId, tc.input.prefix, '死键进入 acute 前缀状态');
      c.equal(session.currentState().fallback, tc.input.fallback, 'acute 状态声明的回退文本是 ´ (U+00B4)');
      c.equal(session.doc, '', '前缀未完成时正文不写入任何回退文本，页面只显示候选预览');

      // 等价于在候选预览下点击 x（acute 状态没有 KeyX 边）。
      const miss = session.press({ code: 'KeyX' });
      c.equal(miss.type, 'fallback-reprocess', '未匹配普通键触发“回退文本 + 根状态重处理”');
      c.equal(miss.fallback, tc.input.fallback, '先取当前前缀的回退文本 ´');
      c.equal(session.doc, tc.input.fallback + tc.input.next, '输出顺序为 ´ 然后 x，即 “´x”');
      c.equal(session.stateId, 'root', '回退并在根状态处理该键后回到根状态');
      c.equal(miss.inner.type, 'literal', '根状态无 KeyX 边时按普通键恒等输出');
      c.equal(miss.inner.text, tc.input.root_x, '根状态处理 x 的结果是 x');

      // Shift 层必须被模拟键盘覆盖：Shift+' 走 shift 层边进入分音前缀，Shift+A 提交大写 Ä。
      const shifted = createSession(createSeedLayout());
      const shEnter = shifted.press({ code: 'Quote', shift: true });
      c.equal(shEnter.layer, 'shift', '带 Shift 修饰的按键解析到 shift 层');
      c.equal(shifted.stateId, 'diaeresis', 'Shift 层 Quote（"）是分音死键，进入 diaeresis');
      shifted.press({ code: 'KeyA', shift: true });
      c.equal(shifted.doc, 'Ä', 'Shift 层在 diaeresis 下按 A 提交 Ä');
      c.equal(shifted.stateId, 'root', '提交后回到根状态');

      // 根状态下 Shift+X 没有定义边，走键表恒等输出大写 X。
      const rootShift = createSession(createSeedLayout());
      rootShift.press({ code: 'KeyX', shift: true });
      c.equal(rootShift.doc, 'X', '根状态 Shift+X 直接输出 X（覆盖 Shift 层普通键）');
    },
  },

  {
    // 材料 counterexample：状态路径 root→acute→double，按 Backspace 回 acute，正文不变。
    name: 'counterexample',
    async run(c) {
      const tc = cases.counterexample;
      c.ok(Array.isArray(tc.input.state_path) && tc.input.key === 'Backspace', '材料 counterexample 给出 state_path 与 Backspace');

      const session = createSession(createSeedLayout());

      // 先提交一段正文，证明后续前缀回退不删它。
      session.press({ code: 'KeyA' });
      session.press({ code: 'KeyB' });
      c.equal(session.doc, 'ab', '先在根状态提交正文 ab');

      // 沿材料路径操作真实边：root --'--> acute；acute --Shift+'--> double（双前缀）。
      session.press({ code: 'Quote' });
      c.equal(session.stateId, tc.input.state_path[1], '第一步到达 acute');
      session.press({ code: 'Quote', shift: true });
      c.equal(session.stateId, tc.input.state_path[2], '第二步经 acute 的 Shift 层边到达 double');
      c.equal(session.stack.join('>'), tc.input.state_path.join('>'), '前缀栈与材料 state_path 完全一致');
      c.ok(session.isPrefixActive(), '当前处于双层前缀中，候选预览可见');

      const bodyBeforeBackspace = session.doc;
      const bs = session.backspace(); // 材料中的 Backspace 动作
      c.equal(bs.type, 'backspace');
      c.equal(bs.mode, 'prefix-pop', 'Backspace 的语义是回退一级前缀');
      c.equal(session.stateId, 'acute', 'Backspace 从 double 回退到 acute');
      c.equal(session.doc, bodyBeforeBackspace, '回退一级不删除已经提交的正文');
      c.equal(session.doc, 'ab', '正文仍是 ab，没有被 Backspace 吃掉');

      // 再回退一级到根，正文依然不变。
      session.backspace();
      c.equal(session.stateId, 'root', '再次 Backspace 回到根状态');
      c.equal(session.doc, 'ab', '全部前缀回退后正文保持 ab');

      // —— 编辑器校验：相同状态同键两条边必须被检出并拒绝保存 ——
      const duplicate = createSeedLayout();
      duplicate.edges.push({
        id: 'ed-duplicate-quote',
        from: 'root',
        layer: 'default',
        code: 'Quote',
        kind: 'prefix',
        to: 'acute',
        output: '',
      });
      const dupReport = validateLayout(duplicate);
      c.equal(dupReport.valid, false, '同状态同键存在两条边时校验不通过（拒绝保存）');
      c.ok(
        dupReport.findings.some((f) => f.code === 'duplicate-edge' && f.stateId === 'root' && f.keyCode === 'Quote'),
        '报告包含 duplicate-edge 且定位到 root/default/Quote',
      );

      // —— 不可达状态检测 ——
      const unreachable = createSeedLayout();
      unreachable.states.push({ id: 'ghost-state', name: '永远到不了的状态', root: false, fallback: '' });
      const unrReport = validateLayout(unreachable);
      c.ok(
        unrReport.findings.some((f) => f.code === 'unreachable-state' && f.stateId === 'ghost-state'),
        '检测到从根不可达的状态 ghost-state',
      );

      // —— 无任何提交出口的环检测 ——
      const deadCycleLayout = {
        format: 'deadkey-layout/1',
        name: '死环反例',
        layers: LAYERS.map((l) => ({ ...l })),
        states: [
          { id: 'root', name: '根', root: true, fallback: '' },
          { id: 'a', name: '前缀 A', root: false, fallback: 'a?' },
          { id: 'b', name: '前缀 B', root: false, fallback: 'b?' },
        ],
        edges: [
          { id: 'e-r-a', from: 'root', layer: 'default', code: 'Quote', kind: 'prefix', to: 'a', output: '' },
          { id: 'e-a-b', from: 'a', layer: 'default', code: 'KeyA', kind: 'prefix', to: 'b', output: '' },
          { id: 'e-b-a', from: 'b', layer: 'default', code: 'KeyB', kind: 'prefix', to: 'a', output: '' },
        ],
      };
      const deadReport = validateLayout(deadCycleLayout);
      c.equal(deadReport.valid, false, '无提交出口的环使校验不通过');
      c.ok(deadReport.findings.some((f) => f.code === 'dead-cycle'), '报告包含 dead-cycle');

      // 对照：同一个环只要存在一条可达的 commit 边，就不是死环。
      const liveCycle = JSON.parse(JSON.stringify(deadCycleLayout));
      liveCycle.edges.push({ id: 'e-b-c', from: 'b', layer: 'default', code: 'KeyC', kind: 'commit', to: 'root', output: 'c' });
      const liveReport = validateLayout(liveCycle);
      c.ok(!liveReport.findings.some((f) => f.code === 'dead-cycle'), '环上有提交出口时不误报 dead-cycle');
      c.equal(liveReport.valid, true, '带提交出口的环布局合法');
    },
  },

  {
    // 材料 recovery：acute 前缀下执行 switch-layer → 取消前缀，无 ´ 输出。
    name: 'recovery',
    async run(c) {
      const tc = cases.recovery;
      c.equal(tc.input.state, 'acute', '材料 recovery 起点是 acute 状态');
      c.equal(tc.input.action, 'switch-layer', '材料 recovery 动作为 switch-layer');

      const session = createSession(createSeedLayout());
      session.press({ code: 'Quote' }); // 进入 acute（fallback ´）
      c.equal(session.stateId, 'acute', '前置条件：当前在 acute 前缀');
      c.equal(session.doc, '', '切换前正文为空');

      const switched = session.switchLayer('shift'); // 界面层切换控件的等价动作
      c.equal(switched.type, 'layer-switch', 'switchLayer 返回层切换事件');
      c.equal(switched.cancelled, true, '切换层确实取消了未完成前缀');
      c.equal(session.stateId, 'root', '取消前缀后状态身份回到根 root（不新建状态）');
      c.equal(session.doc, '', '切换布局层不输出回退文本，正文没有 ´');
      c.equal(session.layer, 'shift', '当前模拟器层变为 shift');

      // 切换后在 shift 层按 Shift 修饰键仍可正常走 Shift 层边，且不会冒出旧前缀。
      session.press({ code: 'Quote', shift: true });
      c.equal(session.stateId, 'diaeresis', '层切换后 Shift+Quote 正常进入分音前缀');
      session.press({ code: 'KeyA', shift: true });
      c.equal(session.doc, 'Ä', '新层序列正常提交 Ä');

      // Escape 同样是丢弃前缀且不输出回退（界面 Esc 按钮 / 物理 Esc）。
      const escSession = createSession(createSeedLayout());
      escSession.press({ code: 'Quote' });
      c.equal(escSession.stateId, 'acute', 'Esc 场景前置：acute');
      const esc = escSession.escape();
      c.equal(esc.cancelled, true, 'Escape 丢弃前缀');
      c.equal(escSession.stateId, 'root', 'Escape 后回根');
      c.equal(escSession.doc, '', 'Escape 不输出 ´');
      escSession.press({ code: 'KeyX' });
      c.equal(escSession.doc, 'x', 'Escape 后按 x 只得到普通 x，无残留回退');

      // 保存重开不变状态身份：序列化后重建会话，状态 id 与栈行为保持一致。
      const saved = JSON.parse(JSON.stringify(createSeedLayout()));
      const reopened = createSession(saved);
      reopened.press({ code: 'Quote' });
      c.equal(reopened.stateId, 'acute', '“保存重开”后仍解析到同一个状态身份 acute');
      c.ok(saved.states.some((s) => s.id === 'double'), '保存的 JSON 保留 double 等稳定状态 id');
    },
  },
];
