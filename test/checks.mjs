// test/checks.mjs —— 安装向导的公开行为检查。
//
// 三个检查组与 materials/cases.json 的三组案例一一对应，全部通过真实的
// Go 可执行文件（`installwizard cli` 行 JSON 协议，与浏览器 HTTP API 共用
// internal/wiz 引擎）执行真实文件操作：
//   normal        正常脚本 + 可控失败 → 反序回滚，字节/权限/原目录恢复
//   counterexample 新文件被外部改写 → 取消/撤销回滚列出冲突并保留 v2
//   recovery      step2 后真实进程崩溃（退出码 77）→ 新进程重放日志继续/回滚
//
// 运行入口：node task_support/run-checks.mjs
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const MATERIALS = path.join(REPO, 'materials');
const BUILD_DIR = path.join(os.tmpdir(), 'iw-checks-build');
const BIN = path.join(BUILD_DIR, process.platform === 'win32' ? 'installer.exe' : 'installer');
const KEEP_ROOTS = !!process.env.IW_KEEP_ROOTS;

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const sha256Text = (s) => crypto.createHash('sha256').update(String(s), 'utf8').digest('hex');

function findGo() {
  const candidates = [process.env.GO_BIN, '/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/lib/go/bin/go'].filter(Boolean);
  for (const c of candidates) {
    try { if (fs.statSync(c).isFile()) return c; } catch { /* next */ }
  }
  const which = spawnSync('which', ['go'], { encoding: 'utf8' });
  if (which.status === 0 && which.stdout.trim()) return which.stdout.trim();
  return 'go';
}

let buildPromise = null;
function ensureBinary() {
  if (buildPromise) return buildPromise;
  buildPromise = (async () => {
    fs.mkdirSync(BUILD_DIR, { recursive: true });
    const go = findGo();
    const baseEnv = { ...process.env, GOPROXY: 'off', GO111MODULE: 'on', GOTOOLCHAIN: 'local' };
    let r = spawnSync(go, ['build', '-o', BIN, '.'], { cwd: REPO, encoding: 'utf8', timeout: 150000, env: baseEnv });
    if (r.status !== 0 || !fs.existsSync(BIN)) {
      // Fallback: isolated caches if the inherited Go cache is unusable.
      const cache = path.join(os.tmpdir(), 'iw-go-cache');
      const mod = path.join(os.tmpdir(), 'iw-go-mod');
      fs.mkdirSync(cache, { recursive: true });
      fs.mkdirSync(mod, { recursive: true });
      r = spawnSync(go, ['build', '-o', BIN, '.'], {
        cwd: REPO, encoding: 'utf8', timeout: 170000,
        env: { ...baseEnv, GOCACHE: cache, GOMODCACHE: mod },
      });
    }
    if (r.status !== 0 || !fs.existsSync(BIN)) {
      throw new Error('Go 实现构建失败:\n' + (r.stdout || '') + '\n' + (r.stderr || ''));
    }
    return BIN;
  })();
  return buildPromise;
}

function mkRoot(tag) {
  return fs.mkdtempSync(path.join(os.tmpdir(), `iw-${tag}-`));
}
function rmRoot(root) {
  if (KEEP_ROOTS) { console.log('[keep-root]', root); return; }
  fs.rmSync(root, { recursive: true, force: true });
}
function walkFiles(dir) {
  const out = [];
  const rec = (d) => {
    let entries;
    try { entries = fs.readdirSync(d, { withFileTypes: true }); } catch { return; }
    for (const e of entries) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) rec(p);
      else out.push(p);
    }
  };
  rec(dir);
  return out;
}
function readJournal(root) {
  const p = path.join(root, 'state', 'journal.jsonl');
  if (!fs.existsSync(p)) return [];
  return fs.readFileSync(p, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l));
}
async function waitFor(fn, { timeout = 20000, interval = 30, label = 'condition' } = {}) {
  const t0 = Date.now();
  let lastErr = null;
  while (Date.now() - t0 < timeout) {
    try {
      const v = await fn();
      if (v) return v;
    } catch (e) { lastErr = e; }
    await sleep(interval);
  }
  throw new Error(`等待超时: ${label}${lastErr ? '（' + lastErr.message + '）' : ''}`);
}

// CLI is a line-delimited JSON client over the real Go binary's stdio protocol.
class CLI {
  constructor(root, { delayMs = 0 } = {}) {
    this.root = root;
    this.pending = new Map();
    this.nextId = 0;
    this.buf = '';
    this.exited = false;
    this.stderr = '';
    this.proc = spawn(BIN, [
      'cli', '--root', root, '--package', MATERIALS,
      '--step-delayms', String(delayMs),
    ], { cwd: REPO, stdio: ['pipe', 'pipe', 'pipe'] });
    // A crashed child can make a later stdin write emit EPIPE; never let that
    // become an uncaught exception in the check worker.
    this.proc.stdin.on('error', () => {});
    this.proc.on('error', () => {});
    this.proc.stdout.on('data', (d) => this.onData(d));
    this.proc.stderr.on('data', (d) => { this.stderr += d.toString(); });
    this.exitPromise = new Promise((resolve) => {
      this.proc.on('exit', (code, signal) => {
        this.exited = true;
        this.exitCode = code;
        for (const p of this.pending.values()) p.reject(new Error(`Go CLI 进程退出 code=${code} signal=${signal}`));
        this.pending.clear();
        resolve({ code, signal });
      });
    });
  }
  onData(d) {
    this.buf += d.toString();
    let i;
    while ((i = this.buf.indexOf('\n')) >= 0) {
      const line = this.buf.slice(0, i);
      this.buf = this.buf.slice(i + 1);
      if (!line.trim()) continue;
      let msg;
      try { msg = JSON.parse(line); } catch { continue; }
      const p = this.pending.get(msg.id);
      if (!p) continue;
      this.pending.delete(msg.id);
      if (msg.ok) p.resolve(msg.data);
      else p.reject(new Error(msg.error || 'CLI 返回错误'));
    }
  }
  call(cmd, payload = {}, timeoutMs = 20000) {
    const id = 'r' + (++this.nextId);
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`CLI 调用超时: ${cmd}`));
      }, timeoutMs);
      this.pending.set(id, {
        resolve: (v) => { clearTimeout(timer); resolve(v); },
        reject: (e) => { clearTimeout(timer); reject(e); },
      });
      this.proc.stdin.write(JSON.stringify({ id, cmd, ...payload }) + '\n');
    });
  }
  waitExit() { return this.exitPromise; }
  async close() {
    try { await this.call('shutdown', {}, 3000); } catch { /* process may be gone */ }
    try { this.proc.kill('SIGTERM'); } catch { /* noop */ }
    await Promise.race([this.exitPromise, sleep(3000)]);
    if (!this.exited) { try { this.proc.kill('SIGKILL'); } catch { /* noop */ } }
  }
}

// Run the recovery scenario up to the step2 crash against a fresh root, then
// return the observed exit. This is a real OS process interruption.
async function crashAfterStep2(root) {
  const cli = new CLI(root);
  try {
    await cli.call('ping');
    try {
      await cli.call('start', { mode: 'scenario', scenario: 'recovery', seed: true, crashAfterStep: 'step2' }, 8000);
    } catch {
      // The crash may kill the process before the start response is read; that
      // is expected and asserted via the exit code below.
    }
    const exit = await Promise.race([cli.waitExit(), sleep(15000).then(() => ({ code: 'TIMEOUT' }))]);
    return { cli, exit };
  } catch (e) {
    await cli.close();
    throw e;
  }
}

/* ============================ normal ============================ */
const normal = {
  name: 'normal',
  async run(c) {
    await ensureBinary();
    const root = mkRoot('normal');
    const cli = new CLI(root);
    try {
      const ping = await cli.call('ping');
      c.ok(ping.pong === true && typeof ping.pid === 'number', 'normal: 真实 Go 进程（cli）响应');

      await cli.call('start', { mode: 'scenario', scenario: 'normal', seed: true });
      const state = await waitFor(async () => {
        const s = await cli.call('state');
        const r = s.current;
        if (r && (r.status === 'rolled-back' || r.status === 'rollback-conflict')) return s;
        return null;
      }, { label: 'normal 失败后自动回滚结束' });

      const cfgPath = path.join(root, 'target', 'cfg');
      c.equal(fs.readFileSync(cfgPath, 'utf8'), 'old', 'normal: 回滚后 cfg 原字节必须为 old');
      c.equal(fs.statSync(cfgPath).mode & 0o777, 0o640, 'normal: 覆盖前权限 0640 必须恢复');
      c.ok(fs.statSync(path.join(root, 'target', 'existing-app-dir')).isDirectory(), 'normal: 原本就存在的目录不能被当成新目录删掉');
      c.equal(fs.readFileSync(path.join(root, 'target', 'existing-app-dir', 'keep.txt'), 'utf8'), 'keep', 'normal: 原目录内文件保持不变');

      const run = state.current;
      c.equal(run.status, 'rolled-back', 'normal: 运行终态应为 rolled-back，实际 ' + run.status);
      c.equal(run.conflicts.length, 0, 'normal: 无外部修改时不应有冲突');
      const steps = Object.fromEntries(run.plan.steps.map((s) => [s.id, s]));
      c.equal(steps['write-cfg'].status, 'done', 'normal: write-cfg 执行过');
      c.equal(steps['write-cfg'].rollback, 'restored', 'normal: write-cfg 必须从备份恢复原字节与权限');
      c.equal(steps['backup-cfg'].rollback, 'backup-removed', 'normal: 显式 backup:cfg 步骤的备份制品随反序清理');
      c.equal(steps['fail-point'].status, 'failed', 'normal: fail 可控失败点记录为 failed');

      const evs = readJournal(root);
      c.ok(evs.some((e) => e.type === 'step-done' && e.stepId === 'write-cfg'), 'normal: 每完成一步保存日志');
      c.ok(evs.some((e) => e.type === 'step-rollback' && e.stepId === 'write-cfg'), 'normal: 日志含 write-cfg 反序恢复事件');
      c.ok(evs.some((e) => e.type === 'run-terminal' && JSON.stringify(e.data).includes('rolled-back')), 'normal: 日志含终态事件');
      const backupBins = walkFiles(path.join(root, 'state', 'backups')).filter((p) => p.endsWith('.bin'));
      c.ok(backupBins.some((p) => fs.readFileSync(p, 'utf8') === 'old'), 'normal: 备份中真实存在 cfg=old 的原字节副本');
    } finally {
      await cli.close();
      rmRoot(root);
    }

    // Extra: genuine cooperative cancel while a multi-step run is in flight.
    const root2 = mkRoot('cancel');
    const cli2 = new CLI(root2, { delayMs: 180 });
    try {
      await cli2.call('start', { mode: 'scenario', scenario: 'recovery', seed: true });
      await waitFor(async () => {
        const s = await cli2.call('state');
        const st = s.current && s.current.plan.steps.find((x) => x.id === 'step2');
        return st && st.status === 'done';
      }, { label: 'cancel 测试等待 step2 完成' });
      await cli2.call('cancel');
      const s2 = await waitFor(async () => {
        const s = await cli2.call('state');
        if (s.current && (s.current.status === 'rolled-back' || s.current.status === 'rollback-conflict')) return s;
        return null;
      }, { label: 'cancel 后反序回滚' });
      c.equal(s2.current.status, 'rolled-back', 'cancel: 取消后按反序恢复');
      c.equal(fs.readFileSync(path.join(root2, 'target', 'cfg'), 'utf8'), 'old-recovery', 'cancel: 已覆盖的 cfg 恢复原字节');
      c.ok(!fs.existsSync(path.join(root2, 'target', 'welcome.txt')), 'cancel: 本次新建的 welcome.txt 被删除');
      c.equal(s2.current.conflicts.length, 0, 'cancel: 取消路径无冲突');
    } finally {
      await cli2.close();
      rmRoot(root2);
    }
  },
};

/* ========================== counterexample ========================== */
const counterexample = {
  name: 'counterexample',
  async run(c) {
    await ensureBinary();
    const root = mkRoot('counterexample');
    const cli = new CLI(root);
    try {
      await cli.call('start', { mode: 'scenario', scenario: 'counterexample', seed: true });
      await waitFor(async () => {
        const s = await cli.call('state');
        const st = s.current && s.current.plan.steps.find((x) => x.id === 'write-newfile');
        return st && st.status === 'done';
      }, { label: 'counterexample v1 写入完成' });

      const target = path.join(root, 'target', 'newfile');
      c.equal(fs.readFileSync(target, 'utf8'), 'v1', 'counterexample: Go 真实写入 newfile=v1（不以打印代替操作）');

      const ext = await cli.call('external-modify', { stepId: 'write-newfile', relPath: 'newfile', content: 'v2' });
      c.equal(ext.sha256, sha256Text('v2'), 'counterexample: 外部修改真实落盘且哈希为 v2');
      c.equal(ext.stepId, 'write-newfile', 'counterexample: 外部修改事件关联到 write-newfile 步骤');
      c.equal(fs.readFileSync(target, 'utf8'), 'v2', 'counterexample: 目标文件已被别的程序改为 v2');

      // Abstract action "cancel" after the tamper -> compensate the last run.
      await cli.call('resume', { action: 'rollback' });
      const state = await waitFor(async () => {
        const s = await cli.call('state');
        if (s.current && (s.current.status === 'rollback-conflict' || s.current.status === 'rolled-back')) return s;
        return null;
      }, { label: 'counterexample 冲突回滚结束' });

      c.equal(state.current.status, 'rollback-conflict', 'counterexample: 终态必须是 rollback-conflict');
      c.equal(fs.readFileSync(target, 'utf8'), 'v2', 'counterexample: 必须保留外部修改 v2，不可用备份直接压回');
      c.equal(state.current.conflicts.length, 1, 'counterexample: 恰好报告一个冲突');
      const cf = state.current.conflicts[0];
      c.equal(cf.path, 'newfile', 'counterexample: 冲突路径为 newfile');
      c.ok(cf.preserved === true, 'counterexample: 冲突记录 preserved=true');
      c.equal(cf.currentSha256, sha256Text('v2'), 'counterexample: 冲突当前哈希=sha256(v2)');
      c.equal(cf.installedSha256, sha256Text('v1'), 'counterexample: 冲突安装哈希=sha256(v1)');

      const cv = await cli.call('compare', { stepId: 'write-newfile' });
      c.equal(cv.current.text, 'v2', 'counterexample: 文件对照视图当前侧显示 v2');
      c.equal(cv.installed.text, 'v1', 'counterexample: 文件对照视图安装侧显示 v1');
      c.ok(cv.conflict && cv.conflict.preserved === true, 'counterexample: 对照视图附带冲突');

      const evs = readJournal(root);
      c.ok(evs.some((e) => e.type === 'external-modify' && e.stepId === 'write-newfile'), 'counterexample: 日志记录外部修改');
      c.ok(evs.some((e) => e.type === 'conflict' && e.stepId === 'write-newfile'), 'counterexample: 日志列出冲突');
      const rbEv = evs.find((e) => e.type === 'step-rollback' && e.stepId === 'write-newfile');
      c.ok(rbEv && rbEv.data && rbEv.data.rollback === 'kept-conflict', 'counterexample: 回滚动作结果为 kept-conflict 而非删除/覆盖');
    } finally {
      await cli.close();
      rmRoot(root);
    }
  },
};

/* ============================ recovery ============================ */
const recovery = {
  name: 'recovery',
  async run(c) {
    await ensureBinary();

    // ---- Branch A: real process crash after step2, then a fresh process
    //      continues from the journal (the cases.json recovery expectation).
    const rootA = mkRoot('recovery-continue');
    const crashed = await crashAfterStep2(rootA);
    try {
      c.equal(crashed.exit.code, 77, 'recovery: 模拟中断的 Go 进程以退出码 77 结束（真实进程重启）');
      c.ok(crashed.cli.stderr.length === 0 || !/panic|fatal/i.test(crashed.cli.stderr), 'recovery: 崩溃为受控退出而非 panic');
    } finally {
      await crashed.cli.close();
    }

    c.equal(fs.readFileSync(path.join(rootA, 'target', 'cfg'), 'utf8'), 'step2-new', 'recovery: 崩溃前 step2 已真实写入');
    const step2Bins = walkFiles(path.join(rootA, 'state', 'backups')).filter((p) => path.basename(p).startsWith('step2-'));
    c.ok(step2Bins.some((p) => fs.readFileSync(p, 'utf8') === 'old-recovery'), 'recovery: step2 覆盖前备份保存的是 old-recovery');

    const cliA = new CLI(rootA); // brand-new process on the same root
    try {
      await cliA.call('ping');
      const s0 = await cliA.call('state');
      c.ok(!!s0.recovered, 'recovery: 新进程重放日志后识别出未完成运行');
      c.equal(s0.recovered.status, 'interrupted', 'recovery: 恢复状态为 interrupted');
      const doneIds = s0.recovered.plan.steps.filter((s) => s.status === 'done').map((s) => s.id);
      c.equal(doneIds, ['step1', 'step2'], 'recovery: 日志识别已执行动作为 step1/step2');
      c.equal(s0.recovered.plan.steps.find((s) => s.id === 'step2').replayed, true, 'recovery: step2 标记为日志恢复');

      await cliA.call('resume', { action: 'continue' });
      const state = await waitFor(async () => {
        const s = await cliA.call('state');
        if (s.current && s.current.status === 'completed') return s;
        return null;
      }, { label: 'recovery 继续安装完成' });
      c.equal(state.current.status, 'completed', 'recovery: 按日志继续后全部完成');
      const steps = Object.fromEntries(state.current.plan.steps.map((s) => [s.id, s]));
      c.ok(steps.step1.replayed && steps.step2.replayed, 'recovery: step1/step2 未被重新执行');
      c.equal(fs.readFileSync(path.join(rootA, 'target', 'cfg'), 'utf8'), 'step2-new', 'recovery: 不重复覆盖，cfg 保持 step2 内容');
      c.ok(step2Bins.some((p) => fs.readFileSync(p, 'utf8') === 'old-recovery'), 'recovery: 备份未被二次覆盖（仍为 old-recovery）');
      c.ok(fs.statSync(path.join(rootA, 'target', 'modules')).isDirectory(), 'recovery: 未完成的 step3 继续执行并建目录');
      const genCfg = JSON.parse(fs.readFileSync(path.join(rootA, 'target', 'config', 'app.json'), 'utf8'));
      c.equal(genCfg.scenario, 'recovery-demo', 'recovery: step4 生成配置内容正确');

      const evs = readJournal(rootA);
      c.equal(evs.filter((e) => e.type === 'step-done' && e.stepId === 'step2').length, 1, 'recovery: step2 的 step-done 日志仅有一条（不重复执行）');
      c.ok(evs.some((e) => e.type === 'resume-skip' && e.stepId === 'step1'), 'recovery: 日志记录 step1 跳过');
      c.ok(evs.some((e) => e.type === 'resume-skip' && e.stepId === 'step2'), 'recovery: 日志记录 step2 跳过');
      c.ok(evs.some((e) => e.type === 'run-terminal' && e.data && e.data.status === 'completed'), 'recovery: 日志终态 completed');
    } finally {
      await cliA.close();
      rmRoot(rootA);
    }

    // ---- Branch B: same crash, but after restart choose journal-driven rollback.
    const rootB = mkRoot('recovery-rollback');
    const crashedB = await crashAfterStep2(rootB);
    await crashedB.cli.close();
    c.equal(crashedB.exit.code, 77, 'recovery-rollback: 第二场崩溃同样受控退出 77');

    const cliB = new CLI(rootB);
    try {
      const s0 = await cliB.call('state');
      c.ok(!!s0.recovered, 'recovery-rollback: 新进程识别中断运行');
      await cliB.call('resume', { action: 'rollback' });
      const state = await waitFor(async () => {
        const s = await cliB.call('state');
        if (s.current && (s.current.status === 'rolled-back' || s.current.status === 'rollback-conflict')) return s;
        return null;
      }, { label: 'recovery 日志回滚结束' });
      c.equal(state.current.status, 'rolled-back', 'recovery-rollback: 按日志反序补偿成功');
      const cfg = path.join(rootB, 'target', 'cfg');
      c.equal(fs.readFileSync(cfg, 'utf8'), 'old-recovery', 'recovery-rollback: cfg 恢复为覆盖前字节');
      c.equal(fs.statSync(cfg).mode & 0o777, 0o644, 'recovery-rollback: cfg 权限恢复 0644');
      c.ok(!fs.existsSync(path.join(rootB, 'target', 'welcome.txt')), 'recovery-rollback: step1 新建文件已补偿删除');
      c.ok(!fs.existsSync(path.join(rootB, 'target', 'modules')), 'recovery-rollback: 未执行的 step3 目录不存在');
      c.equal(state.current.conflicts.length, 0, 'recovery-rollback: 无冲突');
      const evs = readJournal(rootB);
      c.ok(evs.some((e) => e.type === 'step-rollback' && e.stepId === 'step2' && e.data && e.data.rollback === 'restored'), 'recovery-rollback: step2 恢复事件');
      c.ok(evs.some((e) => e.type === 'step-rollback' && e.stepId === 'step1' && e.data && e.data.rollback === 'removed'), 'recovery-rollback: step1 删除事件');
    } finally {
      await cliB.close();
      rmRoot(rootB);
    }
  },
};

export const checks = [normal, counterexample, recovery];
