// Application checks for the pen-pressure settings boundary.
//
// Every group drives the REAL implementation: the shared browser modules
// (curve mapping, contact hysteresis, stroke lifecycle, API client), the
// bundled no-hardware script, and the Go packages via `go test`. No mocks of
// the domain logic are used; the only stub is a scripted window.fetch for
// exercising out-of-order API responses.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { pathToFileURL } from 'node:url';

const root = process.cwd();
const jsDir = path.join(root, 'cmd', 'penapp', 'web', 'js');
const load = (name) => import(pathToFileURL(path.join(jsDir, name)).href);

const { validateCurve, mapValue, identityCurve } = await load('curve.mjs');
const { ContactMachine, validateThresholds } = await load('contact.mjs');
const { StrokeManager } = await load('stroke.mjs');
const { replay } = await load('replay.mjs');
const { ConfigApi } = await load('api.mjs');

const materials = JSON.parse(fs.readFileSync(path.join(root, 'materials', 'cases.json'), 'utf8'));
const materialCase = (name) => materials.cases.find((x) => x.name === name);

// Run the real Go test suite against sandbox-writable cache locations.
function runGoTest(c, pkg, run, message) {
  const env = {
    ...process.env,
    GOTELEMETRY: 'off',
    GOTOOLCHAIN: 'local',
    GOCACHE: path.join(os.tmpdir(), 'penapp-gocache'),
    GOPATH: path.join(os.tmpdir(), 'penapp-gopath'),
  };
  const args = ['test', pkg];
  if (run) args.push('-run', run);
  const r = spawnSync('go', args, { encoding: 'utf8', env, timeout: 120000 });
  c.ok(r.status === 0, `${message}: ${r.stdout}${r.stderr}`);
}

const demoCurve = () => [
  { in: 0, out: 0 },
  { in: 0.5, out: 0.2 },
  { in: 1, out: 1 },
];
const configV1 = () => ({ deviceId: 'demo-pen', version: 1, curve: demoCurve(), press: 0.2, release: 0.1 });

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // materials/cases.json "normal": curve (0,0)(0.5,0.2)(1,1), input 0.5 -> 0.2
      const mc = materialCase('normal');
      const points = mc.input.curve.map(([x, y]) => ({ in: x, out: y }));
      c.equal(validateCurve(points).ok, true, '材料中的曲线必须合法');
      const mapped = mapValue(points, mc.input.input);
      c.equal(mapped, 0.2, mc.expected);
      // Piecewise linear interpolation inside a segment, plus endpoint clamp.
      c.ok(Math.abs(mapValue(points, 0.75) - 0.6) < 1e-12, '段内线性插值 0.75 -> 0.6');
      c.equal(mapValue(points, 0), 0, '下端点钳位');
      c.equal(mapValue(points, 1), 1, '上端点钳位');

      // Replay rows expose every UI-required field, unfiltered.
      const rows = replay(configV1(), [0, 0.21, 0.5]);
      c.equal(rows.length, 3, '逐样本回放每个样本一行');
      c.equal(rows[2].mapped, mapValue(demoCurve(), 0.5), '回放映射压力与曲线一致');
      c.equal(rows[0].version, 1, '回放行带配置版本');

      // The bundled no-hardware script drives the same modules end to end.
      const r = spawnSync(process.execPath, ['tools/simulate-pen.mjs'], { encoding: 'utf8', timeout: 30000 });
      c.equal(r.status, 0, '随包脚本 tools/simulate-pen.mjs 成功运行');
      c.ok(r.stdout.includes('raw\tmapped\tcontact\tversion'), '脚本输出区分原始/映射/接触/版本列');
      c.ok(r.stdout.includes('completed strokes in history: 1'), '取消笔划不计入完整笔历史');

      // Same mapping rule in the Go implementation.
      runGoTest(c, './internal/pressure', 'TestMapLinearInterpolation', 'Go 曲线映射测试必须通过');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // materials/cases.json "counterexample": press 0.2 / release 0.1,
      // samples 0.21,0.15,0.11,0.09 -> true,true,true,false (dead-band chatter)
      const mc = materialCase('counterexample');
      const { press, release, samples } = mc.input;
      const machine = new ContactMachine(press, release);
      c.equal(machine.state, false, '接触状态初始为 false');
      const states = samples.map((raw) => machine.update(raw));
      c.equal(states, [true, true, true, false], mc.expected);

      // Threshold comparison uses raw pressure: mapping never feeds it, and
      // values strictly inside the dead band preserve the previous state.
      const again = new ContactMachine(0.5, 0.3);
      c.equal(again.update(0.5), true, '原始压力等于 press 即接触');
      c.equal(again.update(0.4), true, '迟滞区间内保持接触');
      c.equal(again.update(0.3), false, '原始压力等于 release 才断开');

      // Invalid threshold pairs are rejected rather than silently accepted.
      c.equal(validateThresholds(0.1, 0.1).ok, false, 'press 等于 release 非法');
      c.equal(validateThresholds(0.1, 0.2).ok, false, 'press 小于 release 非法');

      // An invalid drag stays a draft: it validates false and cannot be
      // confused with a publishable curve.
      const illegal = [{ in: 0, out: 0 }, { in: 0.6, out: 0.8 }, { in: 0.4, out: 1 }, { in: 1, out: 1 }];
      c.equal(validateCurve(illegal).ok, false, '输入非递增的拖动保留为非法草稿');
      c.equal(validateCurve(identityCurve()).ok, true, '恒等曲线仍合法，草稿不影响已发布配置');

      // Same hysteresis rule in the Go implementation.
      runGoTest(c, './internal/pressure', 'TestContactHysteresis', 'Go 接触迟滞测试必须通过');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      // materials/cases.json "recovery": a stroke starts on version 1; while
      // it is still in flight version 2 gets published and the active device
      // changes. The old stroke must keep version 1; only the next stroke
      // uses version 2.
      const mc = materialCase('recovery');
      const v1 = configV1();
      const v2 = { ...v1, version: mc.input.publish_profile, press: 0.4, release: 0.15 };
      const manager = new StrokeManager();

      manager.begin(11, v1); // pointer-down freezes version 1
      manager.sample(11, 0.3, 0);
      // Version 2 is published and another device's stroke starts meanwhile.
      manager.begin(22, { ...v2, deviceId: 'other-pen' });
      const mid = manager.sample(11, 0.25, 1);
      c.equal(mid.version, mc.input.stroke_profile, mc.expected);
      c.equal(mid.deviceId, 'demo-pen', '切换设备不能把旧笔改绑到其他设备的曲线');

      // Pressure falling below release flips contact only; config is frozen.
      const dropped = manager.sample(11, 0.05, 2);
      c.equal(dropped.contact, false, '跌过 release 只改变接触状态');
      c.equal(dropped.version, 1, '接触断开不切换这笔已固定的配置版本');
      manager.end(11, 'up');
      const finished = manager.history.list()[0];
      c.equal(finished.config.version, 1, '入历史的旧笔仍记录版本 1');

      // The next stroke picks up the newly published version 2.
      manager.begin(33, v2);
      c.equal(manager.sample(33, 0.5, 0).version, 2, '下一笔才使用新版本 2');
      manager.end(33, 'up');

      // A canceled stroke never enters the completed-stroke history.
      const before = manager.history.length;
      manager.begin(44, v2);
      manager.sample(44, 0.5, 0);
      manager.end(44, 'cancel');
      c.equal(manager.history.length, before, '取消笔划不计入完整笔历史');

      // Client-side out-of-order protection: a late v1 response must not
      // roll back a client that already applied v2.
      const originalFetch = globalThis.fetch;
      let fetchCalls = 0;
      globalThis.fetch = async () => {
        fetchCalls += 1;
        const payload = fetchCalls === 1
          ? { deviceId: 'pen', version: 2, curve: demoCurve(), press: 0.4, release: 0.15 }
          : { deviceId: 'pen', version: 1, curve: demoCurve(), press: 0.2, release: 0.1 };
        return new Response(JSON.stringify(payload), { status: 200, headers: { 'Content-Type': 'application/json' } });
      };
      try {
        const api = new ConfigApi();
        const first = await api.save('pen', { curve: demoCurve(), press: 0.4, release: 0.15, expectedVersion: 1 });
        c.equal(first.status, 'published', '先发的新版本回复正常应用');
        const late = await api.save('pen', { curve: demoCurve(), press: 0.2, release: 0.1, expectedVersion: 1 });
        c.equal(late.status, 'stale', '乱序的旧回复被标记为 stale');
        c.equal(api.known.get('pen'), 2, '旧回复不覆盖已发布的新配置');
      } finally {
        globalThis.fetch = originalFetch;
      }

      // Server-side ordering and persistence guarantees in Go: stale saves
      // conflict (HTTP 409) and invalid drafts are never half-published.
      runGoTest(c, './internal/config', 'TestStaleResponseCannotOverwriteNewerConfig', 'Go 乱序回复防护测试必须通过');
      runGoTest(c, './internal/httpapi', 'TestAPIRejectsInvalidAndStale', 'Go HTTP 冲突/非法请求测试必须通过');
    },
  },
];
