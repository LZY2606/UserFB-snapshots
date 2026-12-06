// test/checks.mjs —— 任务验收检查入口（由 task_support/run-checks.mjs 以 worker 方式加载）。
//
// 三组检查与 materials/cases.json 的三个 case 对应：
//   normal         : a AND b vs a OR b，输入序 [a,b]，最小反例 01（旧 0 / 新 1）
//   counterexample : 共享模块 m 的两个实例 x,y 都绑 m@1，只把 x 换到 m@2，
//                    y 必须继续绑定 m@1 且行为不被污染（原子、按实例隔离）
//   recovery       : 换版目标删除端口 p 且存在到 p 的连线，整次换版被拒绝，
//                    原实例绑定与连线完整保留
//
// 所有断言都调用真实的 Go 实现：本文件先用 `go build` 编译仓库根的 main 包
// （与 Web 服务器同一份引擎代码），再通过 `hierlogic check <cmd>` 的 JSON
// 协议调用 compare / switch / evaluate / validate。不使用任何外部求解器或网络服务。

import fs from 'node:fs';
import path from 'node:path';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const BIN_DIR = path.join(REPO, '.cache');
const BIN = path.join(BIN_DIR, process.platform === 'win32' ? 'hierlogic-check.exe' : 'hierlogic-check');

function findGo() {
  if (process.env.GO_BIN && fs.existsSync(process.env.GO_BIN)) return process.env.GO_BIN;
  const candidates = ['go', '/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/local/bin/go'];
  for (const c of candidates) {
    const r = spawnSync(c, ['version'], { encoding: 'utf8' });
    if (r.status === 0) return c;
  }
  throw new Error('checks.mjs: 未找到 Go 工具链（需要 go 命令来编译真实实现）');
}

let built = false;
function buildImplementation() {
  if (built) return;
  fs.mkdirSync(BIN_DIR, { recursive: true });
  // 缓存放到仓库内可写目录，避免沙箱/受限环境下默认 GOCACHE 不可写。
  const env = {
    ...process.env,
    GOCACHE: process.env.GOCACHE || path.join(REPO, '.gocache'),
    GOPATH: process.env.GOPATH || path.join(REPO, '.gopath'),
    GOTOOLCHAIN: 'local',
  };
  fs.mkdirSync(env.GOCACHE, { recursive: true });
  fs.mkdirSync(env.GOPATH, { recursive: true });
  const go = findGo();
  const r = spawnSync(go, ['build', '-o', BIN, '.'], {
    cwd: REPO, env, encoding: 'utf8', timeout: 180000,
  });
  if (r.status !== 0) {
    throw new Error('checks.mjs: go build 失败:\n' + (r.stderr || '') + (r.stdout || ''));
  }
  built = true;
}

// 调用 Go CLI：hierlogic check <cmd>，请求体经 stdin 传入，stdout 为 JSON 响应。
function call(cmd, payload) {
  buildImplementation();
  const r = spawnSync(BIN, ['check', cmd], {
    input: JSON.stringify(payload ?? {}),
    encoding: 'utf8',
    timeout: 60000,
    cwd: REPO,
  });
  if (r.status !== 0) {
    throw new Error(`CLI ${cmd} 退出码 ${r.status}: ${r.stderr || r.stdout || ''}`);
  }
  let resp;
  try {
    resp = JSON.parse(r.stdout);
  } catch (e) {
    throw new Error(`CLI ${cmd} 输出不是 JSON: ${r.stdout.slice(0, 500)}`);
  }
  return resp;
}

const deepCopy = (x) => JSON.parse(JSON.stringify(x));

// 归一化：Go 的 JSON 编码会省略 omitempty 的空显示名字段、且按结构体字段序输出；
// 事务回显的语义等价比较应忽略这些序列化差异。
function stripEmpty(v) {
  if (Array.isArray(v)) return v.map(stripEmpty);
  if (v && typeof v === 'object') {
    const out = {};
    for (const [k, val] of Object.entries(v)) {
      if (val === '') continue;
      out[k] = stripEmpty(val);
    }
    return out;
  }
  return v;
}

// ---------- 场景文档构造（与 materials/cases.json 同构） ----------

function gateProject({ v1Kind, v2Kind, equivalentV2 = false }) {
  // root: 输入 a,b -> 单门 g -> 输出 y；v1/v2 仅门类型/结构不同。
  const ports = [
    { id: 'a', name: 'A', dir: 'in' },
    { id: 'b', name: 'B', dir: 'in' },
    { id: 'y', name: 'Y', dir: 'out' },
  ];
  const simpleWires = (gateId, in2 = 'in2') => [
    { id: 'w1', from: { node: 'a', pin: 'out' }, to: { node: gateId, pin: 'in1' } },
    { id: 'w2', from: { node: 'b', pin: 'out' }, to: { node: gateId, pin: in2 } },
    { id: 'w3', from: { node: gateId, pin: 'out' }, to: { node: 'y', pin: 'in' } },
  ];
  const v1 = {
    id: 'v1', label: 'old', ports: deepCopy(ports),
    gates: [{ id: 'g', kind: v1Kind, x: 240, y: 120 }],
    instances: [], wires: simpleWires('g'),
  };
  let v2;
  if (equivalentV2) {
    // 德摩根等价：NOT(NOT a OR NOT b) = a AND b（v1 必须是 AND）。
    v2 = {
      id: 'v2', label: 'equivalent-de-morgan', ports: deepCopy(ports),
      gates: [
        { id: 'na', kind: 'NOT', x: 180, y: 60 },
        { id: 'nb', kind: 'NOT', x: 180, y: 200 },
        { id: 'or', kind: 'OR', x: 380, y: 130 },
        { id: 'n2', kind: 'NOT', x: 540, y: 130 },
      ],
      instances: [],
      wires: [
        { id: 'w1', from: { node: 'a', pin: 'out' }, to: { node: 'na', pin: 'in' } },
        { id: 'w2', from: { node: 'b', pin: 'out' }, to: { node: 'nb', pin: 'in' } },
        { id: 'w3', from: { node: 'na', pin: 'out' }, to: { node: 'or', pin: 'in1' } },
        { id: 'w4', from: { node: 'nb', pin: 'out' }, to: { node: 'or', pin: 'in2' } },
        { id: 'w5', from: { node: 'or', pin: 'out' }, to: { node: 'n2', pin: 'in' } },
        { id: 'w6', from: { node: 'n2', pin: 'out' }, to: { node: 'y', pin: 'in' } },
      ],
    };
  } else {
    v2 = {
      id: 'v2', label: 'new', ports: deepCopy(ports),
      gates: [{ id: 'g', kind: v2Kind, x: 300, y: 170 }], // 排列刻意不同
      instances: [], wires: simpleWires('g'),
    };
  }
  return {
    rootModuleId: 'root',
    modules: {
      root: {
        id: 'root', name: 'cases-root', seq: 2,
        draft: { id: 'draft', label: '', ports: deepCopy(ports), gates: deepCopy(v2.gates), instances: [], wires: deepCopy(v2.wires) },
        versions: [v1, v2],
      },
    },
  };
}

function isolationProject() {
  // 共享模块 m：m@1 = AND，m@2 = OR；端口 ID 完全稳定（a,b,y）。
  const mPorts = [
    { id: 'a', name: 'A', dir: 'in' },
    { id: 'b', name: 'B', dir: 'in' },
    { id: 'y', name: 'Y', dir: 'out' },
  ];
  const mVersion = (vid, kind, x, y) => ({
    id: vid, label: vid, ports: deepCopy(mPorts),
    gates: [{ id: 'mg', kind, x, y }],
    instances: [],
    wires: [
      { id: 'mw1', from: { node: 'a', pin: 'out' }, to: { node: 'mg', pin: 'in1' } },
      { id: 'mw2', from: { node: 'b', pin: 'out' }, to: { node: 'mg', pin: 'in2' } },
      { id: 'mw3', from: { node: 'mg', pin: 'out' }, to: { node: 'y', pin: 'in' } },
    ],
  });
  const rootPorts = [
    { id: 'xa', name: 'x-A', dir: 'in' }, { id: 'xb', name: 'x-B', dir: 'in' },
    { id: 'ya', name: 'y-A', dir: 'in' }, { id: 'yb', name: 'y-B', dir: 'in' },
    { id: 'ox', name: 'x-out', dir: 'out' }, { id: 'oy', name: 'y-out', dir: 'out' },
  ];
  const project = {
    rootModuleId: 'top',
    modules: {
      m: { id: 'm', name: 'shared-m', seq: 2, draft: mVersion('draft', 'AND', 240, 120), versions: [mVersion('v1', 'AND', 240, 120), mVersion('v2', 'OR', 320, 180)] },
      top: {
        id: 'top', name: 'top', seq: 0,
        draft: {
          id: 'draft', label: '', ports: rootPorts,
          gates: [],
          instances: [
            { id: 'x', label: 'instance-x', moduleId: 'm', versionId: 'v1', x: 260, y: 120 },
            { id: 'y', label: 'instance-y', moduleId: 'm', versionId: 'v1', x: 260, y: 400 },
          ],
          wires: [
            { id: 'tx1', from: { node: 'xa', pin: 'out' }, to: { node: 'x', pin: 'a' } },
            { id: 'tx2', from: { node: 'xb', pin: 'out' }, to: { node: 'x', pin: 'b' } },
            { id: 'tx3', from: { node: 'x', pin: 'y' }, to: { node: 'ox', pin: 'in' } },
            { id: 'ty1', from: { node: 'ya', pin: 'out' }, to: { node: 'y', pin: 'a' } },
            { id: 'ty2', from: { node: 'yb', pin: 'out' }, to: { node: 'y', pin: 'b' } },
            { id: 'ty3', from: { node: 'y', pin: 'y' }, to: { node: 'oy', pin: 'in' } },
          ],
        },
        versions: [],
      },
    },
  };
  return project;
}

function recoveryProject() {
  // m@1 有端口 p（输入）；m@2 删除 p（换成 q）。根实例 x 的连线接到 p。
  const project = {
    rootModuleId: 'top',
    modules: {
      m: {
        id: 'm', name: 'shared-m', seq: 2,
        draft: {
          id: 'draft', label: '',
          ports: [
            { id: 'q', name: 'Q', dir: 'in' }, { id: 'y', name: 'Y', dir: 'out' },
          ],
          gates: [{ id: 'mg', kind: 'NOT', x: 220, y: 120 }], instances: [],
          wires: [
            { id: 'mw1', from: { node: 'q', pin: 'out' }, to: { node: 'mg', pin: 'in' } },
            { id: 'mw2', from: { node: 'mg', pin: 'out' }, to: { node: 'y', pin: 'in' } },
          ],
        },
        versions: [
          {
            id: 'v1', label: 'with-p',
            ports: [
              { id: 'p', name: 'P', dir: 'in' }, { id: 'y', name: 'Y', dir: 'out' },
            ],
            gates: [{ id: 'mg', kind: 'NOT', x: 220, y: 120 }], instances: [],
            wires: [
              { id: 'mw1', from: { node: 'p', pin: 'out' }, to: { node: 'mg', pin: 'in' } },
              { id: 'mw2', from: { node: 'mg', pin: 'out' }, to: { node: 'y', pin: 'in' } },
            ],
          },
          {
            id: 'v2', label: 'removed-p',
            ports: [
              { id: 'q', name: 'Q', dir: 'in' }, { id: 'y', name: 'Y', dir: 'out' },
            ],
            gates: [{ id: 'mg', kind: 'NOT', x: 220, y: 120 }], instances: [],
            wires: [
              { id: 'mw1', from: { node: 'q', pin: 'out' }, to: { node: 'mg', pin: 'in' } },
              { id: 'mw2', from: { node: 'mg', pin: 'out' }, to: { node: 'y', pin: 'in' } },
            ],
          },
        ],
      },
      top: {
        id: 'top', name: 'top', seq: 0, versions: [],
        draft: {
          id: 'draft', label: '',
          ports: [
            { id: 'rp', name: 'root-P', dir: 'in' },
            { id: 'yt', name: 'root-Y', dir: 'out' },
          ],
          gates: [],
          instances: [
            { id: 'x', label: 'instance-x', moduleId: 'm', versionId: 'v1', x: 280, y: 140 },
          ],
          wires: [
            { id: 't1', from: { node: 'rp', pin: 'out' }, to: { node: 'x', pin: 'p' } },
            { id: 't2', from: { node: 'x', pin: 'y' }, to: { node: 'yt', pin: 'in' } },
          ],
        },
      },
    },
  };
  return project;
}

// 打乱节点排列（坐标与切片顺序），语义结果必须不变。
function shuffleLayout(doc) {
  const shuffle = (arr, seed) => {
    for (let i = arr.length - 1; i > 0; i--) {
      const j = (seed * (i + 1) + 7) % (i + 1);
      [arr[i], arr[j]] = [arr[j], arr[i]];
    }
  };
  for (const m of Object.values(doc.modules)) {
    const contexts = [m.draft, ...(m.versions || [])];
    for (const v of contexts) {
      shuffle(v.ports || [], 3);
      shuffle(v.gates || [], 5);
      shuffle(v.instances || [], 7);
      shuffle(v.wires || [], 11);
      for (const g of v.gates || []) { g.x += 40; g.y += 25; }
      for (const i of v.instances || []) { i.x += 60; i.y -= 30; }
    }
  }
  return doc;
}

function findInstance(doc, moduleId, instId) {
  return doc.modules[moduleId].draft.instances.find((i) => i.id === instId);
}

// ---------- 三组检查（名称必须恰好为 normal/counterexample/recovery） ----------

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // cases.json normal：old = a AND b，new = a OR b，input_order = [a,b]。
      const project = gateProject({ v1Kind: 'AND', v2Kind: 'OR' });
      const res = call('compare', { project, moduleId: 'root', a: 'v1', b: 'v2' });
      c.ok(res.ok === true, 'Go compare CLI 返回 ok');
      c.equal(res.result.inputOrder, ['a', 'b'], '输入位序按稳定端口 ID 排序为 [a,b]');
      c.equal(res.result.equivalent, false, 'AND 与 OR 不等价');
      c.equal(res.result.counterexample.vector, '01', '字典序最小反例位向量为 01');
      c.equal(res.result.counterexample.assignment, { a: 0, b: 1 }, '反例分配 a=0,b=1');
      c.equal(res.result.firstDifference.outputId, 'y', '第一个不同输出是 y（输出按 ID 排序）');
      c.equal(res.result.firstDifference.valueA, 0, '旧版 AND 在 01 下输出 0');
      c.equal(res.result.firstDifference.valueB, 1, '新版 OR 在 01 下输出 1');
      c.equal(res.result.firstDifference.path.steps.some((s) => s.nodeId === 'g'), true,
        '差异路径展开到门节点 g');

      // 用 evaluate 分别复核两侧真值。
      const evOld = call('evaluate', { project, moduleId: 'root', versionId: 'v1', inputs: { a: 0, b: 1 } });
      const evNew = call('evaluate', { project, moduleId: 'root', versionId: 'v2', inputs: { a: 0, b: 1 } });
      c.equal(evOld.outputs.y, 0, 'CLI evaluate 旧 AND@01 = 0');
      c.equal(evNew.outputs.y, 1, 'CLI evaluate 新 OR@01 = 1');

      // 等价路径：德摩根对必须报告等价并给出已检查输入数 4。
      const eqProject = gateProject({ v1Kind: 'AND', v2Kind: 'AND', equivalentV2: true });
      const eq = call('compare', { project: eqProject, moduleId: 'root', a: 'v1', b: 'v2' });
      c.ok(eq.ok === true, '等价对 compare 调用成功');
      c.equal(eq.result.equivalent, true, 'AND 与德摩根展开等价');
      c.equal(eq.result.checked, 4, '等价时给出已检查输入数 2^2=4');
      c.equal(eq.result.total, 4, '共同输入组合总数为 4');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // cases.json counterexample：instances {x:m@1, y:m@1}，upgrade_only x->m@2。
      const project = isolationProject();
      const before = deepCopy(project);

      const res = call('switch', { project, moduleId: 'top', instanceId: 'x', versionId: 'v2' });
      c.ok(res.ok === true, '端口兼容的 x->m@2 换版成功');
      c.equal(findInstance(res.project, 'top', 'x').versionId, 'v2', '只有被选定的 x 绑定到 m@2');
      c.equal(findInstance(res.project, 'top', 'y').versionId, 'v1', '共享子模块的另一实例 y 继续绑定 m@1');
      c.equal(JSON.stringify(project), JSON.stringify(before), '提交事务未修改调用方原始文档');

      // 换版后同一组输入 {xa:0,xb:1,ya:0,yb:1}：x(OR)=1，y(AND)=0。
      const ev = call('evaluate', {
        project: res.project, moduleId: 'top', versionId: 'draft',
        inputs: { xa: 0, xb: 1, ya: 0, yb: 1 },
      });
      c.ok(ev.ok === true, '换版后层级求值成功');
      c.equal(ev.outputs, { ox: 1, oy: 0 }, '升级的 x 表现为 OR(01)=1；留旧的 y 仍表现为 AND(01)=0');

      // 节点排列/顺序打乱后结论不变（布局无关）。
      const shuffled = shuffleLayout(deepCopy(res.project));
      const ev2 = call('evaluate', {
        project: shuffled, moduleId: 'top', versionId: 'draft',
        inputs: { xa: 0, xb: 1, ya: 0, yb: 1 },
      });
      c.equal(ev2.outputs, { ox: 1, oy: 0 }, '打乱节点排列与切片顺序后求值结果不变');

      // 再做一次 compare：m@1(AND) vs m@2(OR) 在同一工程语义下最小反例仍是 01。
      // （通过顶层两实例的绑定隔离已由上面的求值断言覆盖；这里直接比较 m 的两个版本。）
      const cmp = call('compare', { project: res.project, moduleId: 'm', a: 'v1', b: 'v2' });
      c.equal(cmp.result.counterexample.vector, '01', '共享模块 m 自身 v1/v2 的最小反例为 01');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      // cases.json recovery：upgrade_removes_port=p，existing_wire_to=p。
      const project = recoveryProject();
      const before = deepCopy(project);

      const res = call('switch', { project, moduleId: 'top', instanceId: 'x', versionId: 'v2' });
      c.equal(res.ok, false, '删除端口的换版必须被拒绝');
      c.ok(Array.isArray(res.issues) && res.issues.some((i) => i.code === 'port_deleted' && i.pin === 'p'),
        '返回 port_deleted 且定位到被删端口 p');

      // 整次提交未发生：CLI 回显文档与输入语义完全一致，实例仍 m@1，到 p 的线保留。
      c.equal(stripEmpty(res.project), stripEmpty(before), '失败时回显的整份文档与提交前语义完全一致');
      c.equal(findInstance(res.project, 'top', 'x').versionId, 'v1', '原实例仍绑定 m@1');
      const wireToP = res.project.modules.top.draft.wires.some(
        (w) => w.to.node === 'x' && w.to.pin === 'p' && w.from.node === 'rp',
      );
      c.ok(wireToP, '接到端口 p 的原有连线完整保留');
      c.equal(project.modules.top.draft.instances[0].versionId, 'v1', '本地原始工程对象同样未被改动');

      // 同一真实引擎的 validate 命令确认该文档在换版前本身是合法电路
      // （证明拦截来自换版兼容性事务，而不是文档本来就坏）。
      const val = call('validate', { project, moduleId: 'top' });
      c.ok(val.ok === true, '换版前的原文档通过全局校验');

      // 方向不符也必须阻止整次提交：把 m@v2 的 p 改为输出方向的变体。
      const dirProject = recoveryProject();
      dirProject.modules.m.versions[1].ports = [
        { id: 'p', name: 'P', dir: 'out' },
        { id: 'y', name: 'Y', dir: 'in' },
      ];
      const dirRes = call('switch', { project: dirProject, moduleId: 'top', instanceId: 'x', versionId: 'v2' });
      c.equal(dirRes.ok, false, '端口方向不符时换版被拒绝');
      c.ok((dirRes.issues || []).some((i) => i.code === 'direction_mismatch'), '报告 direction_mismatch');
      c.equal(findInstance(dirRes.project, 'top', 'x').versionId, 'v1', '方向不符拒绝后绑定不变');
    },
  },
];

// 直接运行本文件时给出简要结果（便于手工 `node test/checks.mjs`）。
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  for (const group of checks) {
    let n = 0;
    const c = {
      equal(a, b, msg) { assert.deepStrictEqual(a, b, `${group.name}: ${msg}`); n++; },
      ok(v, msg) { assert.ok(Boolean(v), `${group.name}: ${msg}`); n++; },
    };
    await group.run(c);
    console.log(`check group ${group.name}: ${n} assertions OK`);
  }
  console.log('CHECKS_STANDALONE_OK');
}
