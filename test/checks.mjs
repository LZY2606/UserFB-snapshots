/**
 * 应用真实实现检查（由 task_support/run-checks.mjs --worker 加载）。
 *
 * 三组检查对应 materials/cases.json 的公开行为：
 *  - normal：主组件节点 a/b，覆写 a.text=专用，重排为 [b,a]，
 *            专用文案必须仍属于身份 a，不能错贴到邻居 b；
 *  - counterexample：override a.color=red -> 删除主节点 a -> 撤销删除，
 *            a 以原身份恢复后颜色覆写仍为 red（期间覆写作为孤立覆写保留）；
 *  - recovery：detach 实例 i -> 修改主组件 a.text，
 *            脱离时物化的内容不再随主版变化。
 *
 * 检查会现场 javac 编译 server/src，然后启动真实 Java 进程：
 *  默认走 HTTP 服务 app.Server（随机端口）；若运行环境禁止绑定本地端口
 *  （EPERM/BindException），自动回退到 app.Cli 的 stdin/stdout JSON 桥——
 *  两者调用的是同一个 app.App 路由与领域逻辑、同一份文件持久化。
 *  可用 CHECK_TRANSPORT=http|cli 强制指定。
 */
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const CLASSES = path.join(ROOT, 'build', 'classes');
const WEB_DIR = path.join(ROOT, 'web');
const JAVA = process.env.JAVA_BIN || 'java';
const JAVAC = process.env.JAVAC_BIN || 'javac';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// ---------------------------------------------------------------------------
// 编译 + 前端语法检查（模块加载时执行一次）
// ---------------------------------------------------------------------------

function listJavaSources(dir) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) out.push(...listJavaSources(full));
    else if (entry.name.endsWith('.java')) out.push(full);
  }
  return out;
}

{
  fs.mkdirSync(CLASSES, { recursive: true });
  const sources = listJavaSources(path.join(ROOT, 'server', 'src'));
  const compiled = spawnSync(JAVAC, ['-encoding', 'UTF-8', '-d', CLASSES, ...sources], {
    cwd: ROOT, encoding: 'utf8', timeout: 120000,
  });
  if (compiled.status !== 0) {
    throw new Error('Java 编译失败:\n' + (compiled.stderr || compiled.stdout || ''));
  }
  const jsCheck = spawnSync(process.execPath, ['--check', path.join(WEB_DIR, 'app.js')], {
    cwd: ROOT, encoding: 'utf8', timeout: 30000,
  });
  if (jsCheck.status !== 0) {
    throw new Error('web/app.js 语法检查失败:\n' + (jsCheck.stderr || jsCheck.stdout || ''));
  }
}

// ---------------------------------------------------------------------------
// 传输层：HTTP 与 CLI 桥，接口一致
// ---------------------------------------------------------------------------

function killTree(proc) {
  if (!proc || proc.killed) return;
  try { proc.kill('SIGTERM'); } catch { /* ignore */ }
  // 兜底：2 秒后强杀
  setTimeout(() => { try { proc.kill('SIGKILL'); } catch { /* ignore */ } }, 2000).unref?.();
}

class HttpTransport {
  constructor(dataDir) {
    this.kind = 'http';
    this.dataDir = dataDir;
    this.base = null;
    this.port = null;
    this.log = '';
    this.proc = null;
  }

  async start() {
    this.proc = spawn(JAVA, ['-Dfile.encoding=UTF-8', '-cp', CLASSES, 'app.Server', '0', this.dataDir, WEB_DIR], {
      cwd: ROOT, env: process.env, stdio: ['ignore', 'pipe', 'pipe'],
    });
    this.proc.stdout.on('data', (d) => {
      this.log += d.toString();
      const m = this.log.match(/SERVER_READY port=(\d+)/);
      if (m) this.port = Number(m[1]);
    });
    this.proc.stderr.on('data', (d) => { this.log += d.toString(); });
    this.proc.on('exit', (code) => { this.exitCode = code; });

    const deadline = Date.now() + 45000;
    while (this.port === null && Date.now() < deadline) {
      if (this.proc.exitCode !== null) {
        throw new Error(`Java HTTP 服务进程退出 code=${this.proc.exitCode}\n${this.log.slice(-2000)}`);
      }
      await sleep(100);
    }
    if (this.port === null) {
      killTree(this.proc);
      throw new Error('等待 SERVER_READY 超时\n' + this.log.slice(-2000));
    }
    this.base = `http://127.0.0.1:${this.port}`;
    for (let i = 0; i < 60; i++) {
      try {
        const r = await fetch(`${this.base}/api/health`);
        if (r.ok) return;
      } catch { /* 还没就绪 */ }
      await sleep(100);
    }
    throw new Error('HTTP 健康检查失败\n' + this.log.slice(-2000));
  }

  async request(method, p, body) {
    const res = await fetch(this.base + p, {
      method,
      headers: body !== undefined ? { 'content-type': 'application/json' } : undefined,
      body: body !== undefined ? JSON.stringify(body) : undefined,
    });
    const text = await res.text();
    let payload = null;
    try { payload = text ? JSON.parse(text) : null; } catch { payload = { raw: text }; }
    if (!res.ok) {
      throw new Error(`${method} ${p} -> HTTP ${res.status}: ${(payload && payload.error) || text.slice(0, 300)}`);
    }
    return payload;
  }

  async rawGet(p) {
    const res = await fetch(this.base + p);
    return { status: res.status, text: await res.text() };
  }

  async stop() {
    if (this.proc) killTree(this.proc);
    await sleep(150);
  }
}

class CliTransport {
  constructor(dataDir) {
    this.kind = 'cli';
    this.dataDir = dataDir;
    this.ready = false;
    this.errLog = '';
    this.outBuf = '';
    this.waiters = [];
    this.proc = null;
  }

  async start() {
    this.proc = spawn(JAVA, ['-Dfile.encoding=UTF-8', '-cp', CLASSES, 'app.Cli', this.dataDir], {
      cwd: ROOT, env: process.env, stdio: ['pipe', 'pipe', 'pipe'],
    });
    this.proc.stdout.on('data', (d) => {
      this.outBuf += d.toString();
      let nl;
      while ((nl = this.outBuf.indexOf('\n')) >= 0) {
        const line = this.outBuf.slice(0, nl).trim();
        this.outBuf = this.outBuf.slice(nl + 1);
        if (!line) continue;
        if (line === 'CLI_READY') { this.ready = true; continue; }
        let envelope;
        try { envelope = JSON.parse(line); } catch { continue; }
        const waiter = this.waiters.shift();
        if (waiter) waiter(envelope);
      }
    });
    this.proc.stderr.on('data', (d) => { this.errLog += d.toString(); });
    this.proc.on('exit', (code) => { this.exitCode = code; });

    const deadline = Date.now() + 45000;
    while (!this.ready && Date.now() < deadline) {
      if (this.proc.exitCode !== null) {
        throw new Error(`Java CLI 桥进程退出 code=${this.proc.exitCode}\n${this.errLog.slice(-2000)}`);
      }
      await sleep(100);
    }
    if (!this.ready) throw new Error('等待 CLI_READY 超时\n' + this.errLog.slice(-2000));
  }

  request(method, p, body) {
    return new Promise((resolve, reject) => {
      this.waiters.push((envelope) => {
        if (envelope.status >= 200 && envelope.status < 300) {
          resolve(envelope.payload);
        } else {
          reject(new Error(`${method} ${p} -> CLI ${envelope.status}: ${(envelope.payload && envelope.payload.error) || JSON.stringify(envelope.payload)}`));
        }
      });
      this.proc.stdin.write(JSON.stringify({ method, path: p, body: body === undefined ? {} : body }) + '\n');
    });
  }

  async stop() {
    if (this.proc) {
      try { this.proc.stdin.end(); } catch { /* ignore */ }
      killTree(this.proc);
    }
    await sleep(150);
  }
}

function freshDataDir() {
  return fs.mkdtempSync(path.join(os.tmpdir(), 'component-tree-check-'));
}

async function startTransport(dataDir) {
  const mode = process.env.CHECK_TRANSPORT || 'auto';
  if (mode === 'cli') {
    const t = new CliTransport(dataDir);
    await t.start();
    return t;
  }
  if (mode === 'http') {
    const t = new HttpTransport(dataDir);
    await t.start();
    return t;
  }
  // auto：先尝试真实 HTTP 服务；绑定被沙箱/策略禁止时回退到 CLI 桥。
  const http = new HttpTransport(dataDir);
  try {
    await http.start();
    return http;
  } catch (e) {
    await http.stop().catch(() => {});
    const msg = String(e && e.message ? e.message : e);
    const bindBlocked = /Operation not permitted|BindException|SocketException|Permission denied|EPERM|Address already in use|Cannot assign/i.test(msg);
    if (!bindBlocked) throw e;
    const cli = new CliTransport(dataDir);
    await cli.start();
    return cli;
  }
}

async function removeDir(dir) {
  try { fs.rmSync(dir, { recursive: true, force: true }); } catch { /* ignore */ }
}

// ---------------------------------------------------------------------------
// 场景公共搭建：主组件 m 下两个兄弟节点 a / b，实例 i
// ---------------------------------------------------------------------------

async function buildAbScenario(t) {
  await t.request('POST', '/api/components', {
    id: 'm', name: '按钮主组件', rootId: 'root', rootName: '根容器', rootKind: 'box',
  });
  await t.request('POST', '/api/components/m/nodes', {
    id: 'a', parentId: 'root', kind: 'text', name: '节点A',
    props: { text: 'A默认文案', color: '#111111' },
  });
  await t.request('POST', '/api/components/m/nodes', {
    id: 'b', parentId: 'root', kind: 'text', name: '节点B',
    props: { text: 'B默认文案', color: '#222222' },
  });
  await t.request('POST', '/api/instances', { id: 'i', masterId: 'm', name: '实例 i' });
}

// ---------------------------------------------------------------------------
// 检查组（名称必须恰为 normal / counterexample / recovery）
// ---------------------------------------------------------------------------

const checks = [
  {
    name: 'normal',
    async run(c) {
      const dir = freshDataDir();
      let t;
      try {
        t = await startTransport(dir);
        await buildAbScenario(t);

        // 操作样例：override a.text = 专用
        await t.request('POST', '/api/instances/i/overrides', { nodeId: 'a', key: 'text', value: '专用' });

        // 操作样例：reorder -> [b, a]（把 a 摘除后插到下标 1）
        const move = await t.request('POST', '/api/components/m/nodes/a/move', { parentId: 'root', index: 1 });
        c.equal(move.index, 1, '移动接口返回最终插入下标');

        const state = await t.request('GET', '/api/state');
        const master = state.components.find((x) => x.id === 'm');
        const inst = state.instances.find((x) => x.id === 'i');
        c.equal(master.nodes.root.children, ['b', 'a'], '主组件重排后顺序为 [b, a]');
        c.equal(inst.overrides, { a: { text: '专用' } }, '实例只记录了 a 上改过的 text，且按身份 id=a 键控');

        const resolved = await t.request('GET', '/api/instances/i/resolved');
        c.equal(resolved.rootId, 'root', '解析视图根节点正确');
        c.equal(resolved.nodes.root.children, ['b', 'a'], '实例有效树跟随主组件新顺序 [b, a]');
        c.equal(resolved.nodes.a.props.text, '专用', '重排后「专用」文案仍属于身份 a');
        c.equal(resolved.nodes.b.props.text, 'B默认文案', '邻居 b 保持自己的继承值，没有被错贴 a 的覆写');
        c.equal(resolved.nodes.a.sources.text, 'override', 'a.text 来源标记为覆写');
        c.equal(resolved.nodes.b.sources.text, 'inherited', 'b.text 来源标记为继承');
        c.equal(resolved.orphans.length, 0, '正常场景没有孤立覆写');

        // 前端静态资源由同一个 Java 服务提供
        if (t.kind === 'http') {
          const index = await t.rawGet('/');
          c.equal(index.status, 200, 'GET / 返回 200');
          c.ok(index.text.includes('app.js') && index.text.includes('styles.css'), '首页引用原生 JS 与 CSS');
          const appJs = await t.rawGet('/app.js');
          c.equal(appJs.status, 200, 'GET /app.js 返回 200');
          c.ok(appJs.text.includes('resolveInstance'), '前端包含按 id 合并的解析逻辑');
          const css = await t.rawGet('/styles.css');
          c.equal(css.status, 200, 'GET /styles.css 返回 200');
        } else {
          c.ok(fs.existsSync(path.join(WEB_DIR, 'app.js')), 'CLI 回退模式下前端文件仍存在于 web/');
        }

        // 保存重开：停掉进程，用同一数据目录重启，数据必须还在
        await t.stop();
        t = await startTransport(dir);
        const reopened = await t.request('GET', '/api/state');
        const master2 = reopened.components.find((x) => x.id === 'm');
        const inst2 = reopened.instances.find((x) => x.id === 'i');
        c.equal(master2.nodes.root.children, ['b', 'a'], '重启后树顺序从 store.json 恢复');
        c.equal(inst2.overrides.a.text, '专用', '重启后 a.text 覆写从 store.json 恢复且仍挂在 a');
        const resolved2 = await t.request('GET', '/api/instances/i/resolved');
        c.equal(resolved2.nodes.a.props.text, '专用', '重开后解析结果中专用文案仍在 a');
      } finally {
        if (t) await t.stop();
        await removeDir(dir);
      }
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const dir = freshDataDir();
      let t;
      try {
        t = await startTransport(dir);
        await buildAbScenario(t);

        // 动作序列：override:a.color=red
        await t.request('POST', '/api/instances/i/overrides', { nodeId: 'a', key: 'color', value: 'red' });
        let resolved = await t.request('GET', '/api/instances/i/resolved');
        c.equal(resolved.nodes.a.props.color, 'red', '删除前 a.color 覆写生效为 red');

        // delete-master:a
        const deleted = await t.request('DELETE', '/api/components/m/nodes/a');
        c.ok(Array.isArray(deleted.deleted) && deleted.deleted.includes('a'), '删除主节点 a 的响应包含 deleted=[a]');

        // 实例里暂时移走该节点，但覆写保留为孤立覆写
        resolved = await t.request('GET', '/api/instances/i/resolved');
        c.equal(resolved.nodes.a, undefined, '删除后实例有效树中不再包含节点 a');
        c.equal(resolved.nodes.b.props.color, '#222222', '同层邻居 b 不受删除影响');
        c.equal(resolved.orphans.length, 1, '恰好出现一组孤立覆写');
        c.equal(resolved.orphans[0].nodeId, 'a', '孤立覆写仍按原身份 a 保存，而不是按树路径');
        c.equal(resolved.orphans[0].overrides.color, 'red', '孤立覆写的值仍是 red');

        const stateAfterDelete = await t.request('GET', '/api/state');
        const instAfterDelete = stateAfterDelete.instances.find((x) => x.id === 'i');
        c.equal(instAfterDelete.overrides.a.color, 'red', '删除主节点没有清理实例的 overrides');

        // undo-master-delete:a —— 快照恢复带原 id 的节点
        const undoState = await t.request('POST', '/api/undo');
        const restoredMaster = undoState.components.find((x) => x.id === 'm');
        c.ok(!!restoredMaster.nodes.a, '撤销删除后主组件中节点 a 恢复');
        c.equal(restoredMaster.nodes.a.id, 'a', '恢复的是原身份节点 a（不是新 id 的邻居）');
        c.equal(restoredMaster.nodes.root.children, ['a', 'b'], '撤销恢复删除前的完整树顺序 [a,b]，b 也在原位');

        // 原覆写自动重新挂回
        resolved = await t.request('GET', '/api/instances/i/resolved');
        c.ok(!!resolved.nodes.a, '恢复后实例树重新包含 a');
        c.equal(resolved.nodes.a.props.color, 'red', 'a 恢复后颜色仍为 red（覆写跟着身份回来）');
        c.equal(resolved.nodes.a.sources.color, 'override', 'a.color 重新标记为覆写');
        c.equal(resolved.orphans.length, 0, '孤立覆写已重新挂载，orphans 清空');
      } finally {
        if (t) await t.stop();
        await removeDir(dir);
      }
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const dir = freshDataDir();
      let t;
      try {
        t = await startTransport(dir);
        await buildAbScenario(t);

        // 让实例 i 的当前完整结果包含明显区别于主版的物化内容
        await t.request('POST', '/api/instances/i/overrides', { nodeId: 'a', key: 'text', value: '实例专属文案' });
        await t.request('POST', '/api/instances/i/overrides', { nodeId: 'a', key: 'color', value: '#123456' });

        // detach:i —— 物化为普通组件
        const detached = await t.request('POST', '/api/instances/i/detach');
        const dc = detached.component;
        c.ok(!!dc && typeof dc.id === 'string' && dc.id.startsWith('cmp-det-'), '脱离生成新的普通组件: ' + (dc && dc.id));
        c.equal(dc.name, '实例 i', '物化组件沿用实例名称');
        c.equal(dc.rootId, 'root', '物化组件保留完整树根');
        c.equal(dc.nodes.a.props.text, '实例专属文案', '物化结果包含覆写后的文案');
        c.equal(dc.nodes.a.props.color, '#123456', '物化结果包含覆写后的颜色');
        c.equal(dc.nodes.b.props.text, 'B默认文案', '物化结果同时包含继承来的未覆写部分');

        const stateAfterDetach = await t.request('GET', '/api/state');
        c.equal(stateAfterDetach.instances.some((x) => x.id === 'i'), false, '脱离后实例 i 从 instances 移除');
        c.ok(stateAfterDetach.components.some((x) => x.id === dc.id), '物化组件出现在 components 列表');

        // change-master:a.text —— 主组件继续演化
        await t.request('PUT', '/api/components/m/nodes/a/props', { key: 'text', value: '主版修改后的文案' });
        const masterAfter = await t.request('GET', '/api/components/m');
        c.equal(masterAfter.component.nodes.a.props.text, '主版修改后的文案', '对照：主组件 a.text 确实已改变');

        // 物化组件不再受主版影响
        const detachedAgain = await t.request('GET', `/api/components/${encodeURIComponent(dc.id)}`);
        c.equal(detachedAgain.component.nodes.a.props.text, '实例专属文案', '主版更新后，脱离组件的物化文案保持不变');
        c.equal(detachedAgain.component.nodes.a.props.color, '#123456', '脱离组件的物化颜色保持不变');
        c.equal(detachedAgain.component.nodes.b.props.text, 'B默认文案', '脱离组件的其余物化内容也保持不变');
      } finally {
        if (t) await t.stop();
        await removeDir(dir);
      }
    },
  },
];

export { checks };
export default checks;
