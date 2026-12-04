// test/checks.mjs — 任务要求的三组真实实现检查。
//
// 每组都通过 test/lib.mjs 构建并驱动 Go 实现（`wizard engine` stdio 协议，
// 与浏览器 `wizard serve` 共用 internal/wizard 引擎），在 $TMPDIR 下的独立
// 临时目录中执行真实文件操作，并对应 materials/cases.json 的三个公开样例：
//   normal         -> backup:cfg / write:cfg=new / fail，反序恢复原字节与权限
//   counterexample  -> write:newfile=v1 / external:newfile=v2 / cancel，保留 v2 并报告冲突
//   recovery        -> journal step2-complete + 进程中断重启，不重做 step2，可继续/补偿
//
// 运行入口：node task_support/run-checks.mjs
import fs from 'node:fs';
import path from 'node:path';
import { buildWizard, EngineClient, startEngine, tmpRoot, sha256 } from './lib.mjs';

const sha = (s) => sha256(Buffer.from(s));

export const checks = [
  // ---------------------------------------------------------------- normal
  {
    name: 'normal',
    async run(c) {
      const root = tmpRoot('wiz-normal');
      // 材料样例 preexisting: { cfg: "old" }，权限显式设为 0600 以验证权限恢复。
      fs.writeFileSync(path.join(root, 'cfg'), 'old');
      fs.chmodSync(path.join(root, 'cfg'), 0o600);
      // 一个安装前就存在的目录（含哨兵文件），验证它不会被当成新目录删掉。
      fs.mkdirSync(path.join(root, 'keepdir'), { recursive: true });
      fs.writeFileSync(path.join(root, 'keepdir', 'sentinel.txt'), 'keep-me');

      const { eng } = await startEngine(root, [
        { id: 'step-mkdir-keep', kind: 'mkdir', rel: 'keepdir' },
        { id: 'step-backup-cfg', kind: 'backup', rel: 'cfg' },
        { id: 'step-write-cfg', kind: 'write', rel: 'cfg', content: 'new' },
        { id: 'step-fail', kind: 'fault', faultMessage: 'materials/cases.json normal：受控 fail 点' },
      ]);

      // 文件对照视图（真实 Go diff 实现）：计划 new vs 当前 old。
      const cmp = await eng.request('compare', { rel: 'cfg', mode: 'plan' });
      c.equal(cmp.compare.equal, false, '对照视图应判定 cfg 计划内容(new)与当前(old)不同');
      c.ok(cmp.compare.rows.some((r) => r.type === 'add' || r.type === 'del'), '对照视图应输出差异行');

      const finished = eng.waitFor((ev) => ev.type === 'finished', 60000);
      await eng.request('start', {});
      const fin = await finished;
      c.equal(fin.status, 'rolled_back', '故障步骤失败后终态应为 rolled_back');

      const j = await eng.journal();
      c.equal(j.status, 'rolled_back', 'journal 持久化终态 rolled_back');
      c.equal(fs.readFileSync(path.join(root, 'cfg'), 'utf8'), 'old', '回滚后 cfg 字节必须恢复为 old');
      c.equal(fs.statSync(path.join(root, 'cfg')).mode & 0o777, 0o600, '回滚后 cfg 权限必须恢复为 0600');
      c.ok(fs.existsSync(path.join(root, 'keepdir', 'sentinel.txt')), '预先存在目录中的哨兵文件仍在');
      c.ok(fs.statSync(path.join(root, 'keepdir')).isDirectory(), '原本就存在的目录不能被删掉');
      c.equal(j.conflicts.length, 0, '无外部修改时回滚不应产生冲突');

      const writeStep = j.steps.find((s) => s.id === 'step-write-cfg');
      c.ok(!!writeStep.result, 'write 步骤保存了恢复所需结果');
      c.equal(writeStep.result.restoreAction, 'restored-original', 'write 步骤记录为“恢复原始字节与权限”');
      c.equal(writeStep.result.restoredSha256, sha('old'), '恢复后的字节哈希等于原始 old');
      const backupStep = j.steps.find((s) => s.id === 'step-backup-cfg');
      c.equal(backupStep.status, 'done', 'backup 步骤已完成并逐步入日志');

      // 反序补偿后备份产物应被清理（write 先从备份恢复，backup 再删备份）。
      const bakDir = path.join(root, '.wizard-state', 'backups');
      const remaining = fs.existsSync(bakDir) ? fs.readdirSync(bakDir) : [];
      c.equal(remaining.length, 0, '反序恢复后备份文件与元数据已清理');

      // 可恢复日志确实是落盘的 JSON，而不是打印成功。
      const journalOnDisk = JSON.parse(fs.readFileSync(path.join(root, '.wizard-state', 'journal.json'), 'utf8'));
      c.equal(journalOnDisk.steps.length, 4, 'journal.json 记录全部 4 个步骤');
      c.ok(fs.existsSync(path.join(root, '.wizard-state', 'events.ndjson')), '追加事件日志存在');

      await eng.close();
    },
  },

  // ------------------------------------------------------- counterexample
  {
    name: 'counterexample',
    async run(c) {
      const root = tmpRoot('wiz-counter');
      const { eng } = await startEngine(root, [
        { id: 'step-write-newfile', kind: 'write', rel: 'newfile', content: 'v1' },
        { id: 'gate-after-write', kind: 'gate', gateName: 'external-edit-barrier' },
        { id: 'step-write-next', kind: 'write', rel: 'next.txt', content: 'next' },
      ]);

      const finished = eng.waitFor((ev) => ev.type === 'finished', 60000);
      await eng.request('start', {});
      // 等第一步写入落盘、屏障挂起（此时 step2 尚未执行，时序确定）。
      await eng.waitFor((ev) => ev.type === 'gate-waiting' && ev.stepId === 'gate-after-write', 30000);

      // 模拟“别的程序”在安装过程中修改目标文件：直接用 Node 写盘，
      // 不经过引擎，等价于外部进程。
      fs.writeFileSync(path.join(root, 'newfile'), 'v2');
      c.equal(fs.readFileSync(path.join(root, 'newfile'), 'utf8'), 'v2', '外部程序修改已真实落盘为 v2');

      await eng.cancel();
      const fin = await finished;
      c.equal(fin.status, 'rollback_conflict', '取消触发反序回滚并检出冲突 → rollback_conflict');

      const j = await eng.journal();
      c.equal(j.conflicts.length, 1, '回滚必须列出恰好 1 个冲突');
      const cf = j.conflicts[0];
      c.equal(cf.path, 'newfile', '冲突路径为 newfile');
      c.equal(cf.type, 'external-modified', '冲突类型为 external-modified');
      c.equal(cf.expectedSha256, sha('v1'), '冲突记录本次安装留下的哈希 v1');
      c.equal(cf.currentSha256, sha('v2'), '冲突记录回滚时观察到的当前哈希 v2');

      // 核心断言：外部修改必须保留，备份/安装内容不得压回去。
      c.equal(fs.readFileSync(path.join(root, 'newfile'), 'utf8'), 'v2', '关键行为：v2 被保留，未被备份直接覆盖');
      c.ok(!fs.existsSync(path.join(root, 'next.txt')), '屏障之后的步骤未执行，next.txt 不存在');

      // 对照视图：安装写入内容 vs 当前保留内容。
      const cmp = await eng.request('compare', { rel: 'newfile', mode: 'installed' });
      c.equal(cmp.compare.equal, false, '对照视图显示 v1(安装) 与 v2(当前) 不一致');
      c.ok(cmp.compare.rows.some((r) => r.type === 'add' || r.type === 'del'), '对照视图包含差异行');

      await eng.close();
    },
  },

  // ------------------------------------------------------------- recovery
  {
    name: 'recovery',
    async run(c) {
      const bin = await buildWizard();

      // ---- 阶段 A：step2 完成后在屏障处 SIGKILL，模拟进程中断再启动 ----
      const root = tmpRoot('wiz-recovery');
      fs.mkdirSync(path.join(root, 'app'), { recursive: true });
      fs.writeFileSync(path.join(root, 'app', 'cfg'), 'old2');
      fs.chmodSync(path.join(root, 'app', 'cfg'), 0o600);

      const eng1 = new EngineClient(bin);
      await eng1.init(root, [
        { id: 'step1', kind: 'mkdir', rel: 'app' },
        { id: 'step2', kind: 'write', rel: 'app/cfg', content: 'new2' },
        { id: 'gate-crash', kind: 'gate', gateName: 'crash-point' },
        { id: 'step3', kind: 'write', rel: 'app/keep.txt', content: 'keep' },
      ]);
      await eng1.request('start', {});
      await eng1.waitFor((ev) => ev.type === 'step-done' && ev.stepId === 'step2', 30000);
      await eng1.waitFor((ev) => ev.type === 'gate-waiting' && ev.stepId === 'gate-crash', 30000);

      eng1.kill('SIGKILL');
      const exit = await eng1.exitPromise;
      c.equal(exit.signal, 'SIGKILL', '第一进程被 SIGKILL 模拟中断');

      // 磁盘上的可恢复日志：step1/step2 已执行，step3 未执行。
      const j1 = JSON.parse(fs.readFileSync(path.join(root, '.wizard-state', 'journal.json'), 'utf8'));
      c.equal(j1.status, 'running', '硬中断后 journal 停留在 running（可恢复状态）');
      c.equal(j1.steps.find((s) => s.id === 'step1').status, 'done', 'step1 标记已执行');
      c.equal(j1.steps.find((s) => s.id === 'step2').status, 'done', 'step2-complete 已逐步入日志');
      c.equal(j1.steps.find((s) => s.id === 'step3').status, 'pending', 'step3 标记未执行');
      c.equal(fs.readFileSync(path.join(root, 'app', 'cfg'), 'utf8'), 'new2', 'step2 的文件写入真实生效');
      const r2 = j1.steps.find((s) => s.id === 'step2').result;
      c.equal(r2.origSha256, sha('old2'), 'step2 记录覆盖前原字节哈希');
      c.equal(fs.readFileSync(r2.backupFile, 'utf8'), 'old2', '备份中保留原字节 old2');
      c.equal(JSON.parse(fs.readFileSync(r2.backupFile + '.meta.json', 'utf8')).mode, 0o600, '备份元数据保留原权限 0600');

      // ---- 新进程启动，识别日志并继续 ----
      const eng2 = new EngineClient(bin);
      const init2 = await eng2.init(root);
      c.equal(init2.resumed, true, '重启后的新进程识别到既有 journal');
      c.equal(init2.summary.doneIds, ['step1', 'step2'], '恢复视图列出已执行动作 step1/step2');
      c.equal(init2.summary.pendingIds, ['gate-crash', 'step3'], '恢复视图列出未执行动作 gate-crash/step3');

      const resumedFinished = eng2.waitFor((ev) => ev.type === 'finished', 60000);
      await eng2.request('start', { resume: true, delayMs: 0 });
      await eng2.waitFor((ev) => ev.type === 'gate-waiting' && ev.stepId === 'gate-crash', 30000);
      await eng2.release('gate-crash');
      const fin2 = await resumedFinished;
      c.equal(fin2.status, 'completed', '按日志继续后安装到达 completed');

      const starts = eng2.events.filter((e) => e.type === 'step-start').map((e) => e.stepId);
      c.ok(!starts.includes('step1'), '恢复时不重新执行 step1');
      c.ok(!starts.includes('step2'), '恢复时不重做 step2（不重复覆盖）');
      c.ok(starts.includes('step3'), '恢复时只执行未完成的 step3');
      const skips = eng2.events.filter((e) => e.type === 'step-skip').map((e) => e.stepId);
      c.ok(skips.includes('step2'), '引擎对 step2 发出 step-skip 审计事件');

      const j2 = await eng2.journal();
      c.equal(j2.status, 'completed', '恢复后 journal 终态 completed');
      c.equal(j2.steps.find((s) => s.id === 'step2').executions, 1, 'step2 实际执行计数仍为 1');
      c.equal(fs.readFileSync(path.join(root, 'app', 'cfg'), 'utf8'), 'new2', 'cfg 保持 step2 结果 new2');
      c.equal(fs.readFileSync(path.join(root, 'app', 'keep.txt'), 'utf8'), 'keep', 'step3 真实写入 keep');
      await eng2.close();

      // ---- 阶段 B：中断后选择“按日志全部回滚”（可补偿状态）----
      const root2 = tmpRoot('wiz-recovery-rollback');
      fs.mkdirSync(path.join(root2, 'app'), { recursive: true });
      fs.writeFileSync(path.join(root2, 'app', 'cfg'), 'old3');
      fs.chmodSync(path.join(root2, 'app', 'cfg'), 0o644);

      const eng3 = new EngineClient(bin);
      await eng3.init(root2, [
        { id: 'step1', kind: 'write', rel: 'app/cfg', content: 'new3' },
        { id: 'gate-crash', kind: 'gate', gateName: 'crash-point' },
        { id: 'step2', kind: 'write', rel: 'app/other.txt', content: 'x' },
      ]);
      await eng3.request('start', {});
      await eng3.waitFor((ev) => ev.type === 'gate-waiting', 30000);
      eng3.kill('SIGKILL');
      await eng3.exitPromise;

      const eng4 = new EngineClient(bin);
      const init4 = await eng4.init(root2);
      c.equal(init4.resumed, true, '第二现场重启同样识别日志');
      const rbFinished = eng4.waitFor((ev) => ev.type === 'finished', 60000);
      await eng4.request('rollback', { reason: 'recovery-check-manual' });
      const rbFin = await rbFinished;
      c.equal(rbFin.status, 'rolled_back', '重启后依据日志反序补偿到达 rolled_back');
      const j4 = await eng4.journal();
      c.equal(j4.conflicts.length, 0, '干净现场回滚无冲突');
      c.equal(fs.readFileSync(path.join(root2, 'app', 'cfg'), 'utf8'), 'old3', '重启补偿后 cfg 恢复为 old3');
      c.equal(fs.statSync(path.join(root2, 'app', 'cfg')).mode & 0o777, 0o644, '重启补偿后权限恢复 0644');
      c.ok(!fs.existsSync(path.join(root2, 'app', 'other.txt')), '从未执行的 step2 目标不存在');
      await eng4.close();
    },
  },
];
