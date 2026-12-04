// 应用检查：normal / counterexample / recovery 三组，调用真实实现。
// 核心逻辑直接 import web/core.js（与浏览器页面同一份代码）；
// Go 存储优先通过真实 HTTP 服务验证，沙箱无法绑定端口时回退到
// 驱动同一 store 包的 cmd/clictl。
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  mapCurve, validateCurve, validateThresholds, createContactTracker,
  PenEngine, ConfigStore, DEFAULT_PROFILES,
} from '../web/core.js';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const cases = JSON.parse(fs.readFileSync(path.join(repoRoot, 'materials/cases.json'), 'utf8'));
const caseByName = Object.fromEntries(cases.cases.map(x => [x.name, x]));

const goEnv = {
  ...process.env,
  GOCACHE: process.env.GOCACHE ?? path.join(os.tmpdir(), 'penapp-gocache'),
  GOTELEMETRY: 'off',
};

function startServer() {
  return new Promise((resolve, reject) => {
    let settled = false;
    const proc = spawn('go', ['run', './cmd/server', '-addr', '127.0.0.1:0', '-dir', 'web'],
      { cwd: repoRoot, env: goEnv });
    const fail = err => { if (!settled) { settled = true; clearTimeout(timer); proc.kill(); reject(err); } };
    const timer = setTimeout(() => fail(new Error('server start timeout')), 90000);
    let buf = '';
    proc.stdout.on('data', d => {
      buf += d;
      const m = buf.match(/SERVER_READY (\S+)/);
      if (m && !settled) { settled = true; clearTimeout(timer); resolve({ proc, base: m[1] }); }
    });
    proc.stderr.on('data', () => {});
    proc.on('exit', code => fail(new Error('server exited early, code=' + code)));
    proc.on('error', fail);
  });
}

async function httpScenario() {
  const { proc, base } = await startServer();
  try {
    const out = {};
    out.devices = await (await fetch(base + '/api/devices')).json();
    const v1 = await (await fetch(base + '/api/devices/pen-a/config')).json();
    out.penAVersionBefore = v1.version;
    const post = async (id, body) => {
      const res = await fetch(`${base}/api/devices/${id}/config`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(body),
      });
      return { status: res.status, body: await res.json() };
    };
    const ok = await post('pen-a', { curve: [[0, 0], [0.5, 0.6], [1, 1]], press: 0.25, release: 0.12 });
    out.penAVersionAfterValid = ok.body.version;
    const badCurve = await post('pen-a', { curve: [[0, 0], [0.5, 0.6], [0.4, 0.7], [1, 1]], press: 0.3, release: 0.1 });
    out.invalidCurveRejected = badCurve.status === 400 && badCurve.body.errors.length > 0;
    const badThr = await post('pen-a', { curve: [[0, 0], [1, 1]], press: 0.1, release: 0.2 });
    out.invalidThresholdsRejected = badThr.status === 400;
    const unknown = await post('pen-z', { curve: [[0, 0], [1, 1]], press: 0.2, release: 0.1 });
    out.unknownDeviceRejected = unknown.status === 400 || unknown.status === 404;
    const fin = await (await fetch(base + '/api/devices/pen-a/config')).json();
    out.penAVersionFinal = fin.version;
    return out;
  } finally {
    proc.kill();
  }
}

function cliScenario() {
  const r = spawnSync('go', ['run', './cmd/clictl'], { cwd: repoRoot, env: goEnv, encoding: 'utf8', timeout: 120000 });
  if (r.status !== 0) throw new Error('clictl failed: ' + (r.stderr || r.error?.message));
  return JSON.parse(r.stdout);
}

async function runGoStoreScenario() {
  try {
    return await httpScenario();
  } catch {
    // 当前沙箱禁止绑定端口时，用同一 store 包的非网络入口验证
    return cliScenario();
  }
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const { curve, input } = caseByName.normal.input;
      // 样例：曲线 [[0,0],[0.5,0.2],[1,1]] 在 0.5 处映射为 0.2
      c.equal(mapCurve(curve, input), 0.2, '样例曲线在0.5处应映射为0.2');
      c.equal(mapCurve(curve, 0.25), 0.1, '段内线性插值');
      c.ok(Math.abs(mapCurve(curve, 0.75) - 0.6) < 1e-9, '第二段线性插值');
      c.equal(mapCurve(curve, -0.3), 0, '输入越界钳制到0');
      c.equal(mapCurve(curve, 1.7), 1, '输入越界钳制到1');

      c.ok(validateCurve(curve).ok, '合法曲线通过校验');
      c.ok(!validateCurve([[0, 0], [0.4, 0.5], [0.4, 0.6], [1, 1]]).ok, '输入不严格递增被拒绝');
      c.ok(!validateCurve([[0, 0], [0.5, 0.6], [0.8, 0.4], [1, 1]]).ok, '输出下降被拒绝');
      c.ok(!validateCurve([[0, 0], [0.5, 0.5], [1, 0.9]]).ok, '末点未固定(1,1)被拒绝');
      c.ok(!validateCurve([[0.1, 0], [1, 1]]).ok, '首点未固定(0,0)被拒绝');
      c.ok(!validateCurve([[0, 0], [1.2, 0.5], [1, 1]]).ok, '控制点超出0..1被拒绝');

      c.ok(validateThresholds(0.2, 0.1).ok, 'press>release合法');
      c.ok(!validateThresholds(0.1, 0.2).ok, 'press<release非法');
      c.ok(!validateThresholds(0.2, 0.2).ok, 'press==release非法');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const { press, release, samples } = caseByName.counterexample.input;
      // 样例：press=0.2 release=0.1，样本 0.21/0.15/0.11/0.09
      const t = createContactTracker(press, release);
      c.equal(samples.map(s => t.update(s)), [true, true, true, false],
        '接触状态依次为真、真、真、假');

      // 阈值之间保持原状态，避免边界抖动
      const t2 = createContactTracker(press, release);
      c.equal(t2.contact, false, '接触状态初始为false');
      c.equal(t2.update(0.15), false, '未达press保持false');
      c.equal(t2.update(0.2), true, '原始压力等于press转true');
      c.equal(t2.update(0.15), true, '阈值之间保持true');
      c.equal(t2.update(0.1), false, '原始压力等于release转false');
      c.equal(t2.update(0.15), false, '阈值之间保持false');

      // 曲线映射不影响阈值比较：映射压力为0时，原始压力超press仍接触
      const engine = new PenEngine({
        deviceId: 'pen-a',
        getProfile: () => ({ version: 1, curve: [[0, 0], [0.9, 0], [1, 1]], press: 0.2, release: 0.1 }),
      });
      const rec = engine.pointerDown(0.5);
      c.equal(rec.mapped, 0, '该曲线把0.5映射为0');
      c.equal(rec.contact, true, '阈值比较用原始压力而非映射压力');
      engine.pointerCancel();

      let threw = false;
      try { createContactTracker(0.1, 0.2); } catch { threw = true; }
      c.ok(threw, 'press<=release时构造接触跟踪器抛错');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // 1) Go 存储：版本递增、非法草稿整体拒绝（HTTP 或同一 store 包的 CLI 回退）
      const go = await runGoStoreScenario();
      c.ok(go.devices.includes('pen-a') && go.devices.includes('pen-b'), '设备ID为显式样例字符串');
      c.equal(go.penAVersionBefore, 1, '初始版本为1');
      c.equal(go.penAVersionAfterValid, 2, '合法保存后版本递增为2');
      c.ok(go.invalidCurveRejected, '非法曲线被整体拒绝，不发布半条曲线');
      c.ok(go.invalidThresholdsRejected, 'press<=release被拒绝');
      c.ok(go.unknownDeviceRejected, '未知设备被拒绝');
      c.equal(go.penAVersionFinal, 2, '被拒绝的保存不改变已发布配置');

      // 2) 样例 recovery：按下固定版本1，保存版本2后当前笔仍用1，下一笔才用2
      const profiles = new Map();
      profiles.set('pen-a', { ...DEFAULT_PROFILES['pen-a'], curve: [[0, 0], [0.5, 0.2], [1, 1]] });
      profiles.set('pen-b', { ...DEFAULT_PROFILES['pen-b'] });
      const engine = new PenEngine({ getProfile: id => profiles.get(id), deviceId: 'pen-a' });

      const s0 = engine.pointerDown(0.5);
      c.equal(s0.version, 1, '按下时固定配置版本1');
      profiles.set('pen-a', { ...profiles.get('pen-a'), version: 2, curve: [[0, 0], [0.5, 0.9], [1, 1]] });
      const s1 = engine.pointerMove(0.5);
      c.equal(s1.version, 1, '设置页保存新版本后，当前笔仍用版本1');
      c.equal(s1.mapped, 0.2, '当前笔仍用按下时固定的旧曲线');
      c.equal(engine.pointerUp(0).version, 1, '整笔保持版本1');
      const s2 = engine.pointerDown(0.5);
      c.equal(s2.version, 2, '下一笔才用版本2');
      c.equal(s2.mapped, 0.9, '下一笔使用新曲线');
      engine.pointerUp(0);

      // 3) 切换当前设备不能把它的曲线套到尚未结束的旧笔
      engine.pointerDown(0.6);
      engine.setDevice('pen-b');
      const mid = engine.pointerMove(0.6);
      c.equal(mid.version, 2, '切换设备后进行中的笔仍用固定配置');
      const doneA = engine.pointerUp(0);
      c.equal(doneA.deviceId, 'pen-a', '旧笔仍属于按下时的设备');
      engine.pointerDown(0.6);
      c.equal(engine.pointerUp(0).deviceId, 'pen-b', '下一笔使用新设备');

      // 4) 取消的笔不计入完整笔历史
      const before = engine.history.length;
      engine.pointerDown(0.5);
      engine.pointerMove(0.6);
      engine.pointerCancel();
      c.equal(engine.history.length, before, '取消的笔不计入完整笔历史');

      // 5) 保存回复乱序：旧回复不覆盖已发布的新配置
      const pending = [];
      const cs = new ConfigStore({
        fetchImpl: (url, opts) => new Promise(resolve => pending.push({ url, opts, resolve })),
      });
      cs._applyPublished('pen-a', { deviceId: 'pen-a', version: 1, curve: [[0, 0], [1, 1]], press: 0.2, release: 0.1 });
      const p1 = cs.publish('pen-a', { curve: [[0, 0], [0.5, 0.2], [1, 1]], press: 0.2, release: 0.1 });
      const p2 = cs.publish('pen-a', { curve: [[0, 0], [0.5, 0.8], [1, 1]], press: 0.3, release: 0.1 });
      const json = v => new Response(JSON.stringify(v), { status: 200, headers: { 'Content-Type': 'application/json' } });
      // 后发的保存（v3）先回复，先发的保存（v2）后回复
      pending[1].resolve(json({ deviceId: 'pen-a', version: 3, curve: [[0, 0], [0.5, 0.8], [1, 1]], press: 0.3, release: 0.1 }));
      await p2;
      pending[0].resolve(json({ deviceId: 'pen-a', version: 2, curve: [[0, 0], [0.5, 0.2], [1, 1]], press: 0.2, release: 0.1 }));
      await p1;
      c.equal(cs.publishedConfig('pen-a').version, 3, '乱序到达的旧回复不覆盖已发布新配置');
      c.equal(cs.publishedConfig('pen-a').press, 0.3, '已发布内容保持新版本');
    },
  },
];
