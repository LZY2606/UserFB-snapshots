// 应用检查：normal / counterexample / recovery 三组，均调用真实实现
// (src/session.js + src/printer.js + src/manager.js)。
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { PrinterSimulator } from '../src/printer.js';
import { SessionManager } from '../src/manager.js';

const sentOf = (s) => s.ledger.filter((e) => e.type === 'sent').map((e) => `${e.sheet}/${e.side}#${e.attempt}`);
const ackedOf = (s) => s.ledger.filter((e) => e.type === 'acked');

function setup(filePath = null) {
  const printer = new PrinterSimulator();
  const manager = new SessionManager({ printer, filePath });
  return { printer, manager };
}

export const checks = [
  {
    name: 'normal',
    // 手动双面：正面按纸张顺序、逐面确认后停在待翻纸；翻纸确认后背面按反序；
    // 发送与确认分开记账；重开页面（从持久化恢复）继续原会话；取消只丢未发送面。
    async run(c) {
      const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'printsess-'));
      const file = path.join(dir, 'sessions.json');
      const { manager } = setup(file);

      const s = manager.create(['s1', 's2']);
      s.start();
      c.equal(s.phase, 'await-flip', '全部正面确认后停在待翻纸阶段');
      c.equal(sentOf(s), ['s1/front#1', 's2/front#1'], '正面按纸张顺序逐面发送');
      c.ok(!sentOf(s).some((x) => x.includes('back')), '确认翻纸前不送背面');

      // 模拟重开页面：用同一持久化文件重建管理器，继续原会话
      const printer2 = new PrinterSimulator();
      const manager2 = new SessionManager({ printer: printer2, filePath: file });
      const restored = manager2.get(s.id);
      c.ok(restored, '重开页面能找回原会话');
      c.equal(restored.phase, 'await-flip', '恢复后仍停在待翻纸');

      restored.flip();
      c.equal(
        sentOf(restored).filter((x) => x.includes('back')),
        ['s2/back#1', 's1/back#1'],
        '翻纸确认后背面按纸张反序发送(s2、s1)'
      );
      c.equal(restored.phase, 'done', '全部背面确认后完成');
      c.equal(sentOf(restored).length, 4, '发送记账共4条');
      c.equal(ackedOf(restored).length, 4, '确认记账与发送分开且一一对应');

      // 取消只丢弃未发送面，已确认记录留存
      const s3 = manager2.create(['s9', 's8']);
      s3.start();
      c.equal(s3.phase, 'await-flip');
      s3.cancel();
      c.equal(s3.sides['s9/back'].status, 'discarded', '取消丢弃未发送面');
      c.equal(s3.sides['s8/back'].status, 'discarded', '取消丢弃未发送面');
      c.equal(s3.sides['s9/front'].status, 'confirmed', '已确认记录留存');
      c.ok(s3.ledger.some((e) => e.type === 'cancelled'), '取消事件入账');
    },
  },
  {
    name: 'counterexample',
    // 断连：已发出未确认的纸面标为不确定；重连不自动重发、不算成功；
    // 必须由用户选择“已打印”或“需要重印”；打印机纸面计数与会话账本独立。
    async run(c) {
      const { printer, manager } = setup();
      printer.setLoseAcks(true); // 打印机照打，但回执丢失

      const s = manager.create(['s1']);
      s.start();
      c.equal(s.sides['s1/front'].status, 'sent', '正面已发出未确认');
      c.equal(printer.printedCount, 1, '打印机计数显示纸面其实已打');

      printer.disconnect();
      c.equal(s.sides['s1/front'].status, 'uncertain', '断连时已发未确认标为不确定');

      printer.reconnect();
      c.equal(s.sides['s1/front'].status, 'uncertain', '重连不自动改状态');
      c.equal(sentOf(s).length, 1, '重连不自动重发');
      c.equal(ackedOf(s).length, 0, '重连不算成功');

      s.resolveUncertain('s1', 'front', 'reprint');
      c.equal(s.sides['s1/front'].attempts, 2, '用户选择重印 -> 新尝试号');
      c.equal(sentOf(s).length, 2, '重印重新发送');

      printer.disconnect();
      printer.reconnect();
      s.resolveUncertain('s1', 'front', 'printed');
      c.equal(s.sides['s1/front'].status, 'confirmed', '用户裁定已打印后才算确认');
      c.equal(sentOf(s).length, 2, '裁定已打印不再重发');
      c.equal(ackedOf(s).length, 0, '两张回执均丢失，账本无自动确认');
      c.equal(printer.printedCount, 2, '打印机计数2与会话确认0形成对照');
    },
  },
  {
    name: 'recovery',
    // 回执绑定会话/纸面/尝试：旧尝试迟到不确认新尝试、不推进队列；
    // 重复确认不能跳过下一面。
    async run(c) {
      const { printer, manager } = setup();
      printer.setHoldAcks(true); // 回执暂扣，稍后迟到送达

      const s = manager.create(['s1', 's2']);
      s.start();
      c.equal(s.sides['s1/front'].attempts, 1, '第1次尝试已发送');

      printer.disconnect(); // s1/front 标为不确定
      printer.reconnect();
      s.resolveUncertain('s1', 'front', 'reprint');
      c.equal(s.sides['s1/front'].attempts, 2, '重印后为第2次尝试');

      // 旧尝试(第1次)的回执迟到
      const stale = printer.pendingAcks.find((a) => a.attempt === 1);
      printer.emitAck(stale);
      c.equal(s.sides['s1/front'].status, 'sent', '旧回执不确认第2次尝试');
      c.equal(s.current, 's1/front', '旧回执不推进队列');
      c.ok(
        s.ledger.some((e) => e.type === 'ack-ignored' && e.reason === 'stale-attempt'),
        '旧回执被记为忽略(stale-attempt)'
      );

      // 当前尝试(第2次)的回执到达
      const current = printer.pendingAcks.find((a) => a.attempt === 2);
      printer.emitAck(current);
      c.equal(s.sides['s1/front'].status, 'confirmed', '当前尝试回执确认纸面');
      c.equal(s.current, 's2/front', '确认后只推进到下一面');

      // 重复确认不能跳过下一面
      printer.emitAck({ sessionId: s.id, sheet: 's1', side: 'front', attempt: 2 });
      c.equal(s.sides['s2/front'].status, 'sent', '重复确认不能确认/跳过下一面');
      c.equal(s.current, 's2/front', '在途纸面不变');
      c.ok(
        s.ledger.some((e) => e.type === 'ack-ignored' && e.reason === 'duplicate'),
        '重复回执被记为忽略(duplicate)'
      );

      // 其它会话的回执不影响本会话
      const other = manager.create(['x1']);
      printer.emitAck({ sessionId: other.id, sheet: 's1', side: 'front', attempt: 2 });
      c.equal(s.current, 's2/front', '跨会话回执不影响本会话');
      c.equal(s.sides['s2/front'].status, 'sent', '跨会话回执不确认任何纸面');
    },
  },
];
