import {spawn, spawnSync} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import readline from 'node:readline';
import {fileURLToPath} from 'node:url';

// 检查通过 `server -stdio` 模式驱动真实实现：与浏览器共用同一套
// HTTP 处理器与状态机，只是传输层换成 stdin/stdout 的 JSON 行，
// 以便在禁止绑定本地端口的沙箱中运行；浏览器演示仍走真实 HTTP+SSE。

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const binDir = fs.mkdtempSync(path.join(os.tmpdir(), 'deckdemo-build-'));
const bin = path.join(binDir, 'server');
{
  const b = spawnSync('go', ['build', '-o', bin, '.'], {cwd: root, encoding: 'utf8'});
  if (b.status !== 0) throw new Error('go build failed:\n' + b.stderr);
}

const running = [];
process.on('exit', () => { for (const p of running) { try { p.kill('SIGKILL'); } catch {} } });

function startServer(dataDir) {
  const proc = spawn(bin, ['-stdio', '-data', dataDir], {stdio: ['pipe', 'pipe', 'ignore']});
  running.push(proc);
  const rl = readline.createInterface({input: proc.stdout});
  const waiters = new Map();
  let nextId = 1;
  rl.on('line', line => {
    let msg;
    try { msg = JSON.parse(line); } catch { return; }
    const w = waiters.get(msg.id);
    if (w) { waiters.delete(msg.id); w(msg); }
  });
  const request = (method, path, body) => new Promise((resolve, reject) => {
    const id = nextId++;
    waiters.set(id, msg => {
      let json = null;
      try { json = JSON.parse(msg.body); } catch {}
      resolve({status: msg.status, body: json, text: msg.body});
    });
    proc.stdin.write(JSON.stringify({id, method, path, body}) + '\n', err => {
      if (err) { waiters.delete(id); reject(err); }
    });
  });
  const stop = () => new Promise(resolve => {
    proc.kill('SIGTERM');
    const t = setTimeout(() => { proc.kill('SIGKILL'); resolve(); }, 3000);
    proc.once('exit', () => { clearTimeout(t); resolve(); });
  });
  return {request, stop};
}

const get = (srv, path) => srv.request('GET', path);
const post = (srv, path, body) => srv.request('POST', path, body);
const state = async srv => (await get(srv, '/api/state')).body;
const tmpDir = () => fs.mkdtempSync(path.join(os.tmpdir(), 'deckdemo-data-'));

export const checks = [
  {
    // 对应 materials/cases.json normal：slides [a,b,c]，current b，
    // 换版为 [a,c] 后切到 c，备注按 c 身份加载，投屏端拿不到备注。
    name: 'normal',
    async run(c) {
      const srv = startServer(tmpDir());
      try {
        let r = await post(srv, '/api/deck', {slides: ['a', 'b', 'c']});
        c.equal(r.status, 200, '换版 [a,b,c] 成功');
        let st = await state(srv);
        c.equal(st.current, 'a', '初始定位到第一页 a');

        r = await post(srv, '/api/command', {action_id: 'n1', revision: st.revision, from_page: 'a', op: 'next'});
        c.equal(r.status, 200, '下一页指令被接受');
        r = await post(srv, '/api/ack', {action_id: 'n1'});
        c.equal(r.status, 200, '投屏端确认 n1');
        st = await state(srv);
        c.equal(st.current, 'b', '确认后当前页为 b');

        r = await post(srv, '/api/deck', {slides: ['a', 'c']});
        c.equal(r.status, 200, '换版 [a,c]（删除当前页 b）');
        st = await state(srv);
        c.equal(st.current, 'c', '删除当前页后跳到旧顺序中其后第一个仍存在的页 c');
        c.equal(st.pending.length, 0, '换版后无遗留待确认指令');

        const note = (await get(srv, '/api/note?page=c')).body;
        c.ok(note.note && note.note.length > 0, '备注按稳定页 ID c 加载');
        const screen = await get(srv, '/screen');
        c.ok(!screen.text.includes(note.note), '投屏端页面不包含备注内容');
        c.ok(!('note' in st) && !('notes' in st), '状态快照不携带备注');
      } finally {
        await srv.stop();
      }
    }
  },
  {
    // 对应 materials/cases.json counterexample：同一动作 ID 的 next 发两次，只切到 b 一次。
    name: 'counterexample',
    async run(c) {
      const srv = startServer(tmpDir());
      try {
        await post(srv, '/api/deck', {slides: ['a', 'b', 'c']});
        let st = await state(srv);
        const rev = st.revision;

        let r = await post(srv, '/api/command', {action_id: 'x', revision: rev, from_page: 'a', op: 'next'});
        c.equal(r.status, 200, '首次指令被接受');
        r = await post(srv, '/api/command', {action_id: 'x', revision: rev, from_page: 'a', op: 'next'});
        c.equal(r.status, 200, '重复动作 ID 幂等成功');
        c.ok(r.body && r.body.duplicate === true, '响应标记为重复指令');
        st = await state(srv);
        c.equal(st.pending.length, 1, '重复指令只入队一次');

        // 断线期间指令接口不可用，恢复后重发同一动作仍被去重
        await post(srv, '/api/settings', {network_up: false, auto_ack: true, ack_delay_ms: 0});
        r = await post(srv, '/api/command', {action_id: 'y', revision: rev, from_page: 'b', op: 'next'});
        c.equal(r.status, 503, '断线时指令接口不可用');
        await post(srv, '/api/settings', {network_up: true, auto_ack: true, ack_delay_ms: 0});
        r = await post(srv, '/api/command', {action_id: 'x', revision: rev, from_page: 'a', op: 'next'});
        c.ok(r.body && r.body.duplicate === true, '断线重连后重发同一动作仍被去重');

        r = await post(srv, '/api/ack', {action_id: 'x'});
        c.equal(r.status, 200, '确认 x');
        st = await state(srv);
        c.equal(st.current, 'b', '只切到 b 一次');
        c.equal(st.pending.length, 0, '无遗留待确认指令');

        r = await post(srv, '/api/ack', {action_id: 'x'});
        c.equal(r.status, 409, '重复确认被拒绝');
        st = await state(srv);
        c.equal(st.current, 'b', '重复确认未多翻页');
      } finally {
        await srv.stop();
      }
    }
  },
  {
    // 对应 materials/cases.json recovery：旧版本翻页被拒绝并要求同步；
    // 另验证换版作废未确认指令、重开后恢复最后确认位置与待确认动作。
    name: 'recovery',
    async run(c) {
      const dir = tmpDir();
      let srv = startServer(dir);
      try {
        await post(srv, '/api/deck', {slides: ['a', 'b', 'c']});
        const rev1 = (await state(srv)).revision;
        await post(srv, '/api/deck', {slides: ['a', 'b', 'c', 'd']});
        const rev2 = (await state(srv)).revision;
        c.ok(rev2 === rev1 + 1, '换版后版本号递增');

        let r = await post(srv, '/api/command', {action_id: 'old1', revision: rev1, from_page: 'a', op: 'next'});
        c.equal(r.status, 409, '旧版本翻页被拒绝');
        c.equal(r.body.error, 'stale_revision', '拒绝原因要求遥控端同步新版本');
        c.equal(r.body.revision, rev2, '响应携带当前版本号供同步');
        c.equal((await state(srv)).current, 'a', '旧版本指令未生效');

        // 未确认指令在换版时作废，不得作用于新版本
        r = await post(srv, '/api/command', {action_id: 'p1', revision: rev2, from_page: 'a', op: 'next'});
        c.equal(r.status, 200, '新版本指令入队');
        await post(srv, '/api/deck', {slides: ['a', 'c', 'd']});
        let st = await state(srv);
        c.equal(st.pending.length, 0, '换版作废旧版本未确认指令');
        r = await post(srv, '/api/ack', {action_id: 'p1'});
        c.equal(r.status, 409, '作废指令不能被确认');

        // 重开后恢复最后确认位置与待确认动作
        const rev3 = (await state(srv)).revision;
        r = await post(srv, '/api/command', {action_id: 'p2', revision: rev3, from_page: 'a', op: 'next'});
        c.equal(r.status, 200, '重开前指令 p2 入队');
        await srv.stop();
        srv = startServer(dir);
        st = await state(srv);
        c.equal(st.current, 'a', '重开后最后确认位置仍是 a');
        c.ok(st.pending.length === 1 && st.pending[0].action_id === 'p2', '重开后待确认动作仍是 p2');

        r = await post(srv, '/api/ack', {action_id: 'p2'});
        c.equal(r.status, 200, '重开后可继续确认');
        st = await state(srv);
        c.equal(st.current, 'c', '确认后切到 c');
        c.equal(st.last_confirmed.action_id, 'p2', '最后确认动作可追溯');
      } finally {
        await srv.stop();
      }
    }
  }
];
