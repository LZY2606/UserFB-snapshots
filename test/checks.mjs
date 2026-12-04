// Application checks for ProtoCast.
//
// Every group drives the REAL implementation: it builds the Go binary and
// talks to its stdio JSON console (the same engine the HTTP server uses), so
// no behaviour is mocked. Groups mirror materials/cases.json:
//   normal        - guard evaluated on pre-action vars; ordered assignments
//   counterexample- rewind/replay/reopen never re-fire a confirmed request
//   recovery      - rewinding to a past step and acting creates a new branch
//                   whose state cannot be contaminated by the old branch
import {spawn, spawnSync} from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');
const binPath = path.join(repoRoot, 'protocast-bin');
const runRoot = path.join(repoRoot, 'rundata');

function ensureBinary() {
  // Incremental build: stdlib only, works fully offline.
  const r = spawnSync('go', ['build', '-o', binPath, './cmd/protocast'], {
    cwd: repoRoot,
    encoding: 'utf8',
    env: {...process.env, GOTELEMETRY: 'off'},
  });
  if (r.status !== 0) {
    throw new Error('Go 构建失败:\n' + (r.stderr || r.stdout));
  }
}

class StdioClient {
  constructor(dataDir) {
    fs.mkdirSync(dataDir, {recursive: true});
    this.child = spawn(binPath, ['-stdio', '-data', dataDir]);
    this.buffer = '';
    this.waiters = [];
    this.child.stdout.setEncoding('utf8');
    this.child.stdout.on('data', (chunk) => {
      this.buffer += chunk;
      let nl;
      while ((nl = this.buffer.indexOf('\n')) >= 0) {
        const line = this.buffer.slice(0, nl).trim();
        this.buffer = this.buffer.slice(nl + 1);
        if (!line) continue;
        const waiter = this.waiters.shift();
        if (waiter) waiter(JSON.parse(line));
      }
    });
    this.child.on('exit', (code) => {
      const err = new Error('protocast 进程意外退出 code=' + code);
      while (this.waiters.length) this.waiters.shift()(Promise.reject(err));
    });
  }
  send(env) {
    return new Promise((resolve, reject) => {
      this.waiters.push((v) => (v instanceof Error ? reject(v) : resolve(v)));
      this.child.stdin.write(JSON.stringify(env) + '\n');
    });
  }
  async must(env) {
    const res = await this.send(env);
    if (!res.ok) throw new Error(res.error || '引擎返回 ok=false');
    return res.data;
  }
  end() {
    this.child.stdin.end();
  }
}

let built = false;
function newClient(group) {
  if (!built) {
    ensureBinary();
    built = true;
  }
  const dir = fs.mkdtempSync(path.join(runRoot, 'checks-' + group + '-'));
  return new StdioClient(dir);
}

// ---- prototype fixtures ----------------------------------------------------

const counterProto = {
  id: 'counter-normal',
  name: 'counter-normal',
  start_page: 'p0',
  variables: [
    {name: 'x', type: 'int', default: {type: 'int', int: 0}},
  ],
  pages: [
    {
      id: 'p0', title: 'p0', body: '',
      buttons: [{
        id: 'go', label: 'go',
        // Two ordered assignments x=x+1, x=x+1, then a guarded jump whose
        // condition x==0 must be evaluated on pre-action values, then a
        // fallback jump that is taken when the guard is false.
        actions: [
          {kind: 'set', var: 'x', expr: 'x+1'},
          {kind: 'set', var: 'x', expr: 'x+1'},
          {kind: 'jump', target: 'guarded', guard: 'x==0'},
          {kind: 'jump', target: 'fallback'},
        ],
      }],
    },
    {id: 'guarded', title: 'g', body: '', buttons: []},
    {id: 'fallback', title: 'f', body: '', buttons: []},
  ],
};

const preGuardProto = {
  id: 'pre-guard',
  name: 'pre-guard',
  start_page: 'p0',
  variables: [{name: 'x', type: 'int', default: {type: 'int', int: 0}}],
  pages: [{
    id: 'p0', title: 'p0', body: '',
    buttons: [{
      id: 'go', label: 'go',
      // At the moment this jump is evaluated no action has run yet, so x==0
      // is true; a taken jump is terminal and the assignment after it is
      // unreachable, proving pre-action evaluation.
      actions: [
        {kind: 'jump', target: 'guarded', guard: 'x==0'},
        {kind: 'set', var: 'x', expr: '99'},
      ],
    }],
  }, {id: 'guarded', title: 'g', body: '', buttons: []}],
};

const requestProto = {
  id: 'request-once',
  name: 'request-once',
  start_page: 'p',
  variables: [{name: 'n', type: 'int', default: {type: 'int', int: 0}}],
  pages: [{
    id: 'p', title: 'p', body: '',
    buttons: [{
      id: 'send', label: 'send',
      actions: [
        {kind: 'request', request: 'device.ping'},
        {kind: 'set', var: 'n', expr: 'n+1'},
      ],
    }],
  }],
};

// ---- check groups ----------------------------------------------------------

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const cli = newClient('normal');
      try {
        await cli.must({op: 'save', prototype: counterProto});
        const sess = await cli.must({op: 'start', prototype_id: 'counter-normal'});

        const before = await cli.must({op: 'view', session_id: sess.id});
        c.equal(before.vars.x.int, 0, '用例初始 x=0');

        const step = await cli.must({op: 'press', session_id: sess.id, button_id: 'go'});
        // cases.json normal.expected: 完成后 x=2
        c.equal(step.node.vars.x.int, 2, '两个按声明顺序的 x=x+1 执行后 x=2');
        // guard x==0 is false when the jump action is reached (x already 2),
        // so the guarded page must not be entered.
        c.equal(step.page_id, 'fallback', '条件按动作发生前变量求值：x==0 此时为假，走兜底跳转');
        c.ok(step.node.request_ids.length === 0, '该按钮没有请求动作');

        // Independent proof that guards see pre-action variables.
        await cli.must({op: 'save', prototype: preGuardProto});
        const s2 = await cli.must({op: 'start', prototype_id: 'pre-guard'});
        const step2 = await cli.must({op: 'press', session_id: s2.id, button_id: 'go'});
        c.equal(step2.page_id, 'guarded', '动作发生前 x==0 为真，命中条件跳转');
        c.equal(step2.node.vars.x.int, 0, '命中跳转即终止，其后的赋值不执行');
      } finally {
        cli.end();
      }
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const cli = newClient('counterexample');
      try {
        await cli.must({op: 'save', prototype: requestProto});
        const sess = await cli.must({op: 'start', prototype_id: 'request-once'});

        // events: send:id1 -> confirm:id1
        const fired = await cli.must({op: 'press', session_id: sess.id, button_id: 'send'});
        const id1 = fired.requests[0].id;
        c.ok(typeof id1 === 'string' && id1.startsWith('req_'), '模拟请求带唯一 ID: ' + id1);
        c.equal(fired.requests[0].confirmed, false, '请求刚发出时必须是未确认状态');
        const confirmed = await cli.must({op: 'confirm', request_id: id1});
        c.equal(confirmed.confirmed, true, '确认后才成为已确认请求');

        // actions: rewind, replay (and reopening the same playback)
        const view0 = await cli.must({op: 'view', session_id: sess.id});
        const root = view0.session.root_id;
        await cli.must({op: 'rewind', session_id: sess.id, node_id: root});
        const replayed = await cli.must({op: 'view', session_id: sess.id});
        c.equal(replayed.vars.n.int, 0, '回退只重建当时的页面与变量快照（n 回到 0）');
        await cli.must({op: 'view', session_id: sess.id}); // reopen same playback
        await cli.must({op: 'view', session_id: sess.id});

        // expected: 收集器仍只有一次 id1
        const collector = await cli.must({op: 'requests'});
        c.equal(collector.all.length, 1, '回退/重放/重开都不重复发请求，收集器仍只有 1 条');
        c.equal(collector.all[0].id, id1, '保留的仍是原来的唯一请求 ID');
        c.equal(collector.all[0].confirmed, true, '已确认事实不被回退改变');
        c.equal(collector.pending.length, 0, '未确认区不得把已确认请求伪装成未完成，也不得出现幻影请求');
      } finally {
        cli.end();
      }
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const cli = newClient('recovery');
      try {
        const proto = JSON.parse(fs.readFileSync(
          path.join(here, 'fixtures', 'branch-proto.json'), 'utf8'));
        await cli.must({op: 'save', prototype: proto});
        const sess = await cli.must({op: 'start', prototype_id: 'branch'});

        // timeline a -> b -> c
        for (const b of ['ab', 'bc', 'cg']) {
          await cli.must({op: 'press', session_id: sess.id, button_id: b});
        }
        const abc = await cli.must({op: 'view', session_id: sess.id});
        c.equal(abc.vars.k.int, 3, '时间线 a,b,c 后变量 k=3');
        const nodeA = abc.session.root_id;

        // rewind_to a, then new event d
        await cli.must({op: 'rewind', session_id: sess.id, node_id: nodeA});
        const fork = await cli.must({op: 'press', session_id: sess.id, button_id: 'ad'});
        c.equal(fork.node.vars.k.int, 1, '新分支从 a 的快照出发，旧分支 b,c 的增量不能混入（k=1 而非 4）');
        c.equal(fork.page_id, 'd', '新事件 d 落在新分支页面');
        c.equal(fork.node.parent_id, nodeA, '新节点挂在回退点 a 之下，与旧分支互为兄弟');

        const again = await cli.must({op: 'press', session_id: sess.id, button_id: 'ad'});
        c.equal(again.node.vars.k.int, 2, '在新分支继续操作仍只看到新分支状态');

        const finalView = await cli.must({op: 'view', session_id: sess.id});
        const activePages = finalView.tree.filter((n) => n.on_active).map((n) => n.page_id);
        // expected: 活动分支是 a,d
        c.equal(activePages, ['a', 'd', 'd'], '活动分支是 a,d（d 上继续了一步），不含 b,c');
        const inactivePages = finalView.tree.filter((n) => !n.on_active).map((n) => n.page_id);
        c.equal(inactivePages, ['b', 'c', 'c'], '旧分支 b,c 保留可查看，但不影响当前变量');
        c.equal(finalView.vars.k.int, 2, '当前变量完全由活动分支决定');
      } finally {
        cli.end();
      }
    },
  },
];
