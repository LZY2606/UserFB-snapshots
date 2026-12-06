// test/checks.mjs 驱动真实 Go 实现（编译后以 stdio JSON Lines 模式启动，
// 与浏览器 HTTP 模式共用同一分发层），覆盖 materials/cases.json 的
// normal / counterexample / recovery 三组。
import {spawn, spawnSync} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

const root = process.cwd();
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'ratchet-demo-'));
const bin = path.join(tmp, 'ratchet-server');

function goEnv() {
  return {
    ...process.env,
    GOCACHE: path.join(tmp, 'gocache'),
    GOPATH: path.join(tmp, 'gopath'),
    GOPROXY: 'off',
    GOTOOLCHAIN: 'local',
    GOTELEMETRY: 'off',
  };
}

function build() {
  const r = spawnSync('go', ['build', '-o', bin, '.'], {cwd: root, env: goEnv(), encoding: 'utf8'});
  if (r.status !== 0) throw new Error('go build 失败: ' + r.stderr);
}

// stdio 客户端：每行一个 JSON 请求/响应，请求串行发出。
function start() {
  const proc = spawn(bin, [
    '-stdio',
    '-state', path.join(tmp, 'state.json'),
    '-channel', path.join(root, 'materials', 'channel.json'),
  ], {cwd: root});
  let buf = '';
  let ready = null;
  let pending = null;
  proc.stdout.on('data', d => {
    buf += d;
    let i;
    while ((i = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, i);
      buf = buf.slice(i + 1);
      if (line === 'READY' && ready) {
        ready();
      } else if (pending) {
        const p = pending;
        pending = null;
        p(JSON.parse(line));
      }
    }
  });
  let errBuf = '';
  proc.stderr.on('data', d => { errBuf += d; });
  proc.on('exit', code => {
    if (pending) {
      const p = pending;
      pending = null;
      p({ok: false, error: '服务退出 code=' + code + ': ' + errBuf});
    }
  });
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('服务启动超时: ' + errBuf)), 30000);
    ready = () => {
      clearTimeout(timer);
      resolve({
        proc,
        call: (method, params) => new Promise(res => {
          pending = res;
          proc.stdin.write(JSON.stringify({method, params}) + '\n');
        }),
      });
    };
  });
}

let srv;

const api = (method, params) => srv.call(method, params);
const state = () => api('state');
const reset = () => api('reset');
const send = (id, payload) => api('send', {id, payload});
const receive = frameHex => api('receive', {frameHex});
const setPersistFail = fail => api('persist', {fail});

function tamperTag(frameHex) {
  const last = parseInt(frameHex.slice(-2), 16) ^ 1;
  return frameHex.slice(0, -2) + last.toString(16).padStart(2, '0');
}

async function sendBatch(prefix, n) {
  const frames = [];
  for (let i = 0; i < n; i++) {
    const r = await send(prefix + '-' + i, prefix + '-payload-' + i);
    if (!r.ok) throw new Error('发送失败: ' + r.error);
    frames.push(r);
  }
  return frames;
}

export const checks = [
  {
    // cases.json "normal": 篡改标签的未来帧不得推进链、不得缓存、不得发布明文
    name: 'normal',
    async run(c) {
      await reset();
      const frames = await sendBatch('normal', 4);
      const bad = tamperTag(frames[3].frameHex);
      const r1 = await receive(bad);
      c.equal(r1.ok, false, '篡改标签的帧必须被拒绝');
      c.ok(!('plaintext' in r1), '未认证不得发布明文');
      let s = await state();
      c.equal(s.recvN, 0, '链序号仍为 0');
      c.equal(s.skippedCount, 0, '跳过缓存不变');
      // 原帧可正常接收：跳过 0..2 的密钥被暂存
      const r2 = await receive(frames[3].frameHex);
      c.equal(r2.ok, true, '合法未来帧应被接收');
      c.equal(r2.plaintext, 'normal-payload-3', '认证后发布明文');
      s = await state();
      c.equal(s.recvN, 4, '链推进到 4');
      c.equal(s.skippedCount, 3, '暂存 3 个跳过密钥');
      // 迟到消息依次消费跳过密钥
      for (const i of [0, 1, 2]) {
        const r = await receive(frames[i].frameHex);
        c.equal(r.ok, true, '迟到 #' + i + ' 应交付');
      }
      s = await state();
      c.equal(s.skippedCount, 0, '跳过密钥全部消费');
    },
  },
  {
    // cases.json "counterexample": 乱序 2,0,1 各交付一次，重复 0 拒绝
    name: 'counterexample',
    async run(c) {
      await reset();
      const frames = await sendBatch('ce', 3);
      const order = [2, 0, 1, 0];
      const got = [];
      let dup;
      for (const i of order) {
        const r = await receive(frames[i].frameHex);
        if (r.ok) got.push(r.plaintext);
        else dup = r;
      }
      c.equal(got, ['ce-payload-2', 'ce-payload-0', 'ce-payload-1'], '2、0、1 各交付一次');
      c.ok(dup && dup.ok === false, '最后重复 0 必须被拒绝');
      c.ok(/重复/.test(dup.error), '拒绝原因应为重复消息');
      const s = await state();
      c.equal(s.recvN, 3, '链推进到 3');
      c.equal(s.skippedCount, 0, '无残留跳过密钥');
    },
  },
  {
    // cases.json "recovery": 持久化失败时整次接收不提交，重试原密文可成功
    name: 'recovery',
    async run(c) {
      await reset();
      const f = await send('rec-0', 'rec-payload-0');
      c.equal(f.ok, true, '首次发送成功');
      const f2 = await send('rec-0', 'rec-payload-0');
      c.equal(f2.reused, true, '同一逻辑消息重试返回原密文');
      c.equal(f2.frameHex, f.frameHex, '重试密文与原密文一致');
      await setPersistFail(true);
      const r1 = await receive(f.frameHex);
      c.equal(r1.ok, false, '持久化失败时接收不提交');
      c.ok(/保存失败/.test(r1.error), '错误应说明状态保存失败');
      c.ok(!('plaintext' in r1), '失败时不发布明文');
      let s = await state();
      c.equal(s.recvN, 0, '链序号未推进');
      await setPersistFail(false);
      const r2 = await receive(f.frameHex);
      c.equal(r2.ok, true, '重试原密文可正常接收');
      c.equal(r2.plaintext, 'rec-payload-0', '明文一致');
      s = await state();
      c.equal(s.recvN, 1, '链推进到 1');
      // 换载荷不能复用原序号
      const r3 = await send('rec-0', 'rec-payload-CHANGED');
      c.equal(r3.ok, false, '换载荷不能复用原序号');
    },
  },
];

// run-checks.mjs 以 --worker 方式 import 本模块：先构建并启动服务。
// 直接运行（node test/checks.mjs）时手动执行三组，便于调试。
const isMain = process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href;
build();
srv = await start();
// 服务端空闲数秒后自动退出，父进程事件循环随之排空结束。
process.on('exit', () => srv.proc.kill());

if (isMain) {
  try {
    for (const g of checks) {
      let n = 0;
      const c = {
        equal(a, b, m) { if (JSON.stringify(a) !== JSON.stringify(b)) throw new Error(m + ': ' + JSON.stringify(a) + ' != ' + JSON.stringify(b)); n++; },
        ok(v, m) { if (!v) throw new Error(m); n++; },
      };
      await g.run(c);
      console.log('PASS', g.name, '(' + n + ' assertions)');
    }
  } finally {
    srv.proc.kill();
  }
}
