// test/checks.mjs — application checks for the menu-mirror simulator.
//
// The task entry `node task_support/run-checks.mjs` imports this file and runs
// every group below with an assertion context c. Each group exercises the REAL
// implementation:
//   * web/core/*.mjs — the exact isomorphic modules served to the browser
//     (version gate, atomic reducer, frozen mirror, document dispatcher);
//   * the Go bridge (`go build .` + spawn) — real HTTP/SSE-less JSON API with
//     hold/release/drop queue semantics, driven over loopback fetch.
//
// The three group names correspond to materials/cases.json and the public
// behaviour requirements there.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

import { MenuMirror } from '../web/core/menu-mirror.mjs';
import { MenuSource } from '../web/core/menu-source.mjs';
import { Workspace, Document } from '../web/core/document.mjs';
import { createDemoWorkspace, atomicZoomReorg, doubleCheckBatch, deleteSaveAs, setActionEnabled } from '../web/core/seed.mjs';
import { checkRadioInvariant, resolveByArrayIndex } from '../web/core/menu-tree.mjs';
import { makeSnapshot, makeDelta, makeClick, sleep } from '../web/core/protocol.mjs';

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const CASES = JSON.parse(fs.readFileSync(path.join(ROOT, 'materials', 'cases.json'), 'utf8'));
const CASE = Object.fromEntries(CASES.cases.map((c) => [c.name, c]));

// ---------------------------------------------------------------- bridge harness

function httpClient(base) {
  return {
    base,
    async req(method, p, body) {
      const res = await fetch(base + p, {
        method,
        headers: { 'content-type': 'application/json' },
        body: body === undefined ? undefined : JSON.stringify(body),
      });
      const json = await res.json().catch(() => ({}));
      if (!res.ok || json.ok === false) {
        throw new Error(`${method} ${p} -> ${res.status}: ${json.error || res.statusText}`);
      }
      return json;
    },
    post(p, body) { return this.req('POST', p, body); },
    get(p) { return this.req('GET', p); },
    reset() { return this.post('/api/chaos/reset'); },
    setMode(lane, mode) { return this.post(`/api/chaos/lane/${lane}/mode`, { mode }); },
    ingest(lane, envelope) { return this.post(`/api/ingest/${lane}`, envelope); },
    release(lane, id) { return this.post(`/api/chaos/lane/${lane}/release/${encodeURIComponent(id)}`); },
    drop(lane, id) { return this.post(`/api/chaos/lane/${lane}/drop/${encodeURIComponent(id)}`); },
    state() { return this.get('/api/chaos/state'); },
    events(since = 0) { return this.get(`/api/events/log?since=${since}`).then((j) => j.events); },
  };
}

function waitForListen(proc, timeoutMs = 60000) {
  return new Promise((resolve, reject) => {
    let buf = '';
    const onData = (d) => {
      buf += d.toString();
      const m = buf.match(/MENUBRIDGE_LISTENING\s+(http:\/\/[^\s]+)/);
      if (m) {
        cleanup();
        resolve(m[1]);
      }
    };
    const onExit = (code, sig) => {
      cleanup();
      reject(new Error(`menubridge exited before listening (code=${code} sig=${sig})\n${buf}`));
    };
    const timer = setTimeout(() => {
      cleanup();
      reject(new Error(`timed out waiting for MENUBRIDGE_LISTENING\n${buf}`));
    }, timeoutMs);
    function cleanup() {
      clearTimeout(timer);
      proc.stdout.off('data', onData);
      proc.stderr.off('data', onData);
      proc.off('exit', onExit);
    }
    proc.stdout.on('data', onData);
    proc.stderr.on('data', onData);
    proc.on('exit', onExit);
  });
}

async function waitHealth(base, tries = 150) {
  let last;
  for (let i = 0; i < tries; i += 1) {
    try {
      const r = await fetch(base + '/api/health');
      if (r.ok) return;
      last = new Error(`health ${r.status}`);
    } catch (err) {
      last = err;
    }
    await sleep(100);
  }
  throw new Error(`bridge health never became OK: ${last?.message || last}`);
}

function resolveGo() {
  if (process.env.GO_BIN && fs.existsSync(process.env.GO_BIN)) return process.env.GO_BIN;
  const probe = spawnSync('go', ['version'], { encoding: 'utf8' });
  if (probe.status === 0) return 'go';
  for (const candidate of ['/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/local/bin/go', '/opt/go/bin/go']) {
    if (fs.existsSync(candidate)) return candidate;
  }
  return 'go'; // let spawn report the PATH error with a clear message
}

async function startRealBridge() {
  let binDir;
  try {
    binDir = fs.mkdtempSync(path.join(os.tmpdir(), 'menubridge-check-'));
  } catch {
    binDir = path.join(ROOT, '.check-build');
    fs.mkdirSync(binDir, { recursive: true });
  }
  const bin = path.join(binDir, process.platform === 'win32' ? 'menubridge.exe' : 'menubridge');
  const env = {
    ...process.env,
    GOCACHE: process.env.GOCACHE || path.join(os.tmpdir(), 'menubridge-gocache'),
    GOTOOLCHAIN: process.env.GOTOOLCHAIN || 'local',
    GOTELEMETRY: 'off',
  };
  const goBin = resolveGo();
  const build = spawnSync(goBin, ['build', '-o', bin, '.'], {
    cwd: ROOT, env, encoding: 'utf8', timeout: 240000,
  });
  if (build.status !== 0) {
    throw new Error(`go build failed using ${goBin} (status=${build.status}):\n${build.stdout || ''}\n${build.stderr || ''}`);
  }
  const proc = spawn(bin, ['-addr', '127.0.0.1:0'], {
    cwd: ROOT, env, stdio: ['ignore', 'pipe', 'pipe'],
  });
  const base = await waitForListen(proc);
  await waitHealth(base);
  process.on('exit', () => { try { proc.kill('SIGTERM'); } catch { /* already gone */ } });
  return httpClient(base);
}

let bridgePromise;
function getBridge() {
  // Test seam used by the sandboxed local verification runner (a JS twin of
  // the Go queue). Unset in normal grading -> the real Go server is used.
  if (globalThis.__MENUBRIDGE_BRIDGE__) return Promise.resolve(globalThis.__MENUBRIDGE_BRIDGE__);
  if (!bridgePromise) bridgePromise = startRealBridge();
  return bridgePromise;
}

async function forwardedEnvelopes(b) {
  const evs = await b.events(0);
  return evs.filter((e) => e.type === 'forward').map((e) => e.data.envelope);
}

function pendingItemByEnvelope(state, lane, env) {
  return state.lanes[lane].pending.find((p) => p.id === env.id);
}

// ---------------------------------------------------------------- groups

export const checks = [
  {
    // materials/cases.json -> normal:
    // {current:5, delta_base:3, delta_next:4} -> 不应用；请求完整快照。
    name: 'normal',
    async run(c) {
      const input = CASE.normal.input;

      // --- 1. Version gate against the published case numbers -------------
      const mirror = new MenuMirror();
      const v5Items = [
        { id: 'root', label: '根菜单', parent: null, order: 10, kind: 'submenu' },
        { id: 'v5.item', label: '当前树已有项', parent: 'root', order: 10 },
      ];
      mirror.receive(makeSnapshot({ docId: 'd1', bindingEpoch: 1, version: input.current, items: v5Items }));
      c.equal(mirror.version, input.current, '镜像当前版本必须等于 cases.normal.current=5');

      const requests = [];
      mirror.onEvent = (name, payload) => { if (name === 'snapshot-request') requests.push(payload); };

      // A 3->4 delta arriving while the receiver is already at v5
      // (stale / reordered / duplicate delivery of an old increment).
      const staleDelta = makeDelta({
        docId: 'd1', bindingEpoch: 1,
        base: input.delta_base, next: input.delta_next,
        ops: [{ op: 'add', item: { id: 'late.ghost', label: '迟到旧包的项', parent: 'root', order: 99 } }],
        note: 'cases.normal: current=5 delta_base=3 delta_next=4',
      });
      const rejected = mirror.receive(staleDelta);
      c.equal(rejected.applied, false, '基准版本不匹配的增量绝不能应用');
      c.equal(rejected.reason, 'BASE_MISMATCH', '拒绝码必须是 BASE_MISMATCH');
      c.equal(mirror.version, 5, '拒绝后当前树版本保持 5');
      c.ok(!mirror.items.some((i) => i.id === 'late.ghost'), '旧 delta 的 ops 不得硬套到当前树');
      c.equal(requests.length, 1, '必须请求一次完整快照');
      c.equal(requests[0].haveVersion, 5, '快照请求携带 haveVersion=5');

      // Recovery: a full snapshot at the head version converges the mirror.
      const headSnapshot = makeSnapshot({
        docId: 'd1', bindingEpoch: 1, version: 5,
        items: [...v5Items, { id: 'v5.head', label: '快照头部项', parent: 'root', order: 20 }],
      });
      const recovered = mirror.receive(headSnapshot);
      c.equal(recovered.applied, true, '完整快照始终可以直接应用');
      c.ok(mirror.items.some((i) => i.id === 'v5.head'), '快照内容生效，恢复一致');

      // --- 2. Real Go relay: simulated loss + out-of-order release ------
      const b = await getBridge();
      await b.reset();

      // Static assets are served by the same Go process with correct MIME.
      const indexRes = await fetch(b.base + '/');
      c.equal(indexRes.status, 200, 'Go 服务提供 web/index.html');
      const coreRes = await fetch(b.base + '/core/menu-mirror.mjs');
      c.equal(coreRes.headers.get('content-type'), 'text/javascript; charset=utf-8', '.mjs MIME 必须是 JavaScript 以便浏览器执行模块');
      c.ok((await coreRes.text()).includes('class MenuMirror'), 'Go 嵌入并送达真实核心模块');

      const source = new MenuSource({
        docId: 'd1',
        items: [
          { id: 'm', label: '菜单', parent: null, order: 10, kind: 'submenu' },
          { id: 'a1', label: '项1', parent: 'm', order: 10 },
        ],
      });
      const snap1 = source.snapshot({ bindingEpoch: 1 }); // v1
      const d2 = source.delta([{ op: 'add', item: { id: 'a2', label: '项2', parent: 'm', order: 20 } }], { bindingEpoch: 1 }); // 1->2
      const d3 = source.delta([{ op: 'add', item: { id: 'a3', label: '项3', parent: 'm', order: 30 } }], { bindingEpoch: 1 }); // 2->3
      const d4 = source.delta([{ op: 'add', item: { id: 'a4', label: '项4', parent: 'm', order: 40 } }], { bindingEpoch: 1 }); // 3->4
      c.equal([d2.base, d2.next, d3.base, d4.base], [1, 2, 2, 3], '增量包携带正确的基准/下一版本');

      await b.setMode('down', 'pass');
      await b.ingest('down', snap1); // baseline snapshot flows immediately
      await b.setMode('down', 'hold');
      await b.ingest('down', d2);
      await b.ingest('down', d3);
      await b.ingest('down', d4);

      let st = await b.state();
      c.equal(st.lanes.down.pending.length, 3, 'hold 期间三个增量包在 Go 队列中排队');
      const id2 = pendingItemByEnvelope(st, 'down', d2).id;
      const id3 = pendingItemByEnvelope(st, 'down', d3).id;
      const id4 = pendingItemByEnvelope(st, 'down', d4).id;
      c.ok(id2 && id3 && id4, '三个排队包都能按 envelope id 定位');

      // Human chaos: release d2 first, DROP d3 (lost packet), then release d4.
      await b.release('down', id2);
      await b.drop('down', id3);
      await b.release('down', id4);

      const forwarded = await forwardedEnvelopes(b);
      c.equal(
        forwarded.map((e) => e.id),
        [snap1.id, d2.id, d4.id],
        'Go 实际转发顺序必须是 快照、d2、d4；d3 被丢弃（断包）',
      );

      // The menu face consumes exactly what the relay released.
      const relayMirror = new MenuMirror();
      let d4Verdict = null;
      for (const env of forwarded) {
        const r = relayMirror.receive(env);
        if (env.id === d4.id) d4Verdict = r;
      }
      c.equal(relayMirror.version, 2, 'd3 丢失、d4 乱序到达后镜像只能推进到 v2');
      c.equal(d4Verdict.applied, false, 'd4(base=3) 落在 v2 树上必须被拒绝');
      c.equal(d4Verdict.reason, 'BASE_MISMATCH', '乱序/漏包增量触发 BASE_MISMATCH');
      c.ok(relayMirror.snapshotRequests.length >= 1, '镜像已请求完整快照');

      // Recovery loop: document answers with the head snapshot through Go.
      await b.setMode('down', 'pass');
      const headSnap = source.snapshot({ bindingEpoch: 1 }); // source is at v4
      const ingested = await b.ingest('down', headSnap);
      c.equal(ingested.item.status, 'released', '恢复快照在 pass 模式立即转发');
      const after = await forwardedEnvelopes(b);
      c.ok(after.some((e) => e.id === headSnap.id), '恢复快照确实经过 Go 中继到达菜单侧');
      const finalApply = relayMirror.receive(headSnap);
      c.equal(finalApply.applied, true, '完整快照恢复成功');
      c.equal(relayMirror.version, 4, '恢复后版本收敛到头部 v4');
      for (const id of ['a2', 'a3', 'a4']) {
        c.ok(relayMirror.items.some((i) => i.id === id), `快照包含漏包期间新增的 ${id}`);
      }
      c.ok(checkRadioInvariant(relayMirror.items).ok, '恢复后的树满足单选组不变量');

      // --- 3. Atomic radio-group batch invariant -------------------------
      const ws = createDemoWorkspace();
      const doc = ws.getDoc('d1');
      const radioMirror = new MenuMirror();
      radioMirror.receive(ws.snapshotFor('d1'));
      const batch = atomicZoomReorg(doc.menu, { bindingEpoch: 1 });
      const batchResult = radioMirror.receive(batch);
      c.equal(batchResult.applied, true, '合法的整批单选改组必须原子提交');
      const inv = checkRadioInvariant(radioMirror.items);
      c.ok(inv.ok, '任何已发布版本中每个单选组恰好一个勾选');
      c.equal(
        radioMirror.items.filter((i) => i.group === 'zoom' && i.checked).map((i) => i.id),
        ['view.zoom.150'],
        '批量改组后勾选一次性落到新选项，不出现两个勾选的中间态',
      );

      const bad = doubleCheckBatch();
      const badPacket = makeDelta({
        docId: 'd1', bindingEpoch: 1, base: radioMirror.version, next: radioMirror.version + 1, ops: bad.ops,
      });
      const before = radioMirror.items.map((i) => [i.id, i.checked]);
      const badResult = radioMirror.receive(badPacket);
      c.equal(badResult.applied, false, '最终会产生两个勾选的批次必须整包拒绝');
      c.equal(badResult.reason, 'RADIO_INVARIANT_VIOLATION', '拒绝码为单选不变量冲突');
      c.equal(radioMirror.items.map((i) => [i.id, i.checked]), before, '拒绝后已发布树与勾选状态原样不变');
      let publisherThrew = false;
      try { doc.menu.batch(bad.ops, { bindingEpoch: 1 }); } catch { publisherThrew = true; }
      c.ok(publisherThrew, '文档发布端的同一原子 reducer 也拒绝双勾批次');
    },
  },

  {
    // materials/cases.json -> counterexample:
    // opened_items [a,b], new_order [b,a], click_original_index 0
    // expected: 仍指向动作 a，不误调 b。
    name: 'counterexample',
    async run(c) {
      const input = CASE.counterexample.input;

      const calls = [];
      const doc = new Document({
        id: 'd1',
        title: 'AB 反例文档',
        state: {},
        actions: [
          { id: 'a', label: '动作 A', run: () => { calls.push('a'); return { ran: 'a' }; } },
          { id: 'b', label: '动作 B', run: () => { calls.push('b'); return { ran: 'b' }; } },
        ],
        menuItems: [
          { id: 'a', label: 'A', parent: null, order: 10, kind: 'action' },
          { id: 'b', label: 'B', parent: null, order: 20, kind: 'action' },
        ],
      });
      const ws = new Workspace();
      ws.add(doc); // d1 active, bindingEpoch=1

      const mirror = new MenuMirror();
      mirror.receive(ws.snapshotFor('d1'));

      // Menu opens while the order is [a, b]; row at original index 0 is a.
      mirror.openMenu(null);
      const openedRows = mirror.openRows(null);
      c.equal(openedRows.map((r) => r.id), input.opened_items, '打开时渲染顺序为 opened_items=[a,b]');
      const originalRow = openedRows[input.click_original_index];
      c.equal(originalRow.id, 'a', '原始下标 0 在打开时绑定的稳定动作是 a');

      // A new published tree reorders to [b, a] while/after the menu session.
      const reordered = input.new_order.map((id, i) => ({
        id, label: id.toUpperCase(), parent: null, order: i * 10, kind: 'action',
      }));
      mirror.receive(makeSnapshot({ docId: 'd1', bindingEpoch: 1, version: 2, items: reordered }));
      c.equal(mirror.version, 2, '提交树已发布到重排后的 v2');
      c.equal(mirror.openRows(null).map((r) => r.id), ['a', 'b'], '菜单打开期间结构冻结：会话内仍是 [a,b]');

      // The buggy lookup the case warns about: position against current tree.
      const naive = resolveByArrayIndex(mirror.items, input.click_original_index);
      c.equal(naive.id, 'b', '反例复现：按当前数组下标 0 查树会得到 b（错误绑定）');

      // The real binding path: the click is built from the frozen row's id.
      const click = mirror.clickRow(originalRow);
      c.equal(click.actionId, 'a', '正确实现的点击信封携带稳定 actionId=a，与下标/顺序无关');
      c.equal(click.rowIndex, 0, 'rowIndex 仅作为诊断字段保留');
      c.equal(click.frozenVersion, 1, '点击记录所绑定的冻结结构版本 v1');

      // Send the click through the REAL Go up lane and observe the relay log.
      const b = await getBridge();
      await b.reset();
      await b.setMode('up', 'pass');
      const posted = await b.ingest('up', click);
      c.equal(posted.item.status, 'released', 'pass 模式点击立即经 Go 转发');
      const forwarded = await forwardedEnvelopes(b);
      const relayClick = forwarded.find((e) => e.kind === 'click');
      c.ok(relayClick, 'Go 事件日志中能找到转发的点击包');
      c.equal(relayClick.actionId, 'a', 'Go 中继原样保持 actionId=a，不做任何下标转换');

      // The document face dispatches the relayed envelope by stable id.
      const verdict = ws.dispatch(relayClick);
      c.equal(verdict.ok, true, '文档当前状态接受动作 a');
      c.equal(calls, ['a'], '端到端结果：只调用了动作 a，没有误调 b');

      // Control: the naive index binding really would have invoked b.
      const naiveClick = makeClick({
        docId: 'd1', bindingEpoch: 1, menuSessionId: click.menuSessionId,
        frozenVersion: 2, actionId: naive.id, rowIndex: 0,
      });
      const naiveVerdict = ws.dispatch(naiveClick);
      c.equal(naiveVerdict.ok, true, '对照路径的点击在文档侧同样合法（因此错误只可能来自绑定层）');
      c.equal(calls, ['a', 'b'], '对照证明：按下标绑定到重排后的树就会误调 b');
    },
  },

  {
    // materials/cases.json -> recovery:
    // {source_document:'d1', active_document:'d2', click:'old:d1/save'}
    // expected: 拒绝旧点击，不保存 d2。
    name: 'recovery',
    async run(c) {
      const input = CASE.recovery.input;
      c.equal(input.source_document, 'd1');
      c.equal(input.active_document, 'd2');
      c.equal(input.click, 'old:d1/save', '材料中的旧点击语义为 d1 的 save');

      const b = await getBridge();
      await b.reset();

      // --- 1. Canonical cross-document late click through the real Go lane -
      const ws = createDemoWorkspace();
      c.equal(ws.activeId, 'd1', '模拟器初始活动文档是 d1');
      const d1 = ws.getDoc('d1');
      c.equal(d1.state.dirty, true, 'd1 初始为 dirty，file.save 在 d1 当前状态可用');
      c.equal(ws.bindingEpoch, 1, 'd1 初始绑定 epoch=1');

      const menu = new MenuMirror();
      menu.receive(ws.snapshotFor('d1'));
      menu.openMenu('menu.file');
      const saveRow = menu.openRows('menu.file').find((r) => r.id === 'file.save');
      c.ok(saveRow, 'd1 文件菜单中存在 file.save 行');
      const oldClick = menu.clickRow(saveRow);
      c.equal(oldClick.docId, 'd1');
      c.equal(oldClick.actionId, 'file.save', '旧菜单点击绑定 d1 的稳定动作 file.save');

      // Chaos: hold the click in the Go up queue.
      await b.setMode('up', 'hold');
      const ing = await b.ingest('up', oldClick);
      c.equal(ing.item.status, 'queued', '旧点击进入 Go up 排队（人为延迟释放）');
      c.equal(ing.item.actionId, 'file.save', '队列预览保留 actionId');
      let st = await b.state();
      c.equal(st.lanes.up.pending.length, 1, 'up 队列中有 1 个待释放点击');
      const upId = st.lanes.up.pending[0].id;

      // User switches active document to d2; the document publishes d2 snapshot.
      const switchResult = ws.switchDoc(input.active_document);
      c.equal(switchResult.changed, true, '活动文档切换到 d2');
      c.equal(ws.activeId, 'd2');
      c.equal(ws.bindingEpoch, 2, '切换后 bindingEpoch 递增到 2');
      const snapD2 = ws.snapshotFor('d2');
      await b.ingest('down', snapD2);
      menu.receive(snapD2);
      c.equal(menu.docId, 'd2', '菜单镜像已切换到 d2 的快照');
      c.equal(menu.openSession, null, '文档切换使旧菜单会话冻结作废（关闭）');

      // Operator releases the stale d1 click after the switch.
      await b.release('up', upId);
      const forwarded = await forwardedEnvelopes(b);
      const releasedClick = forwarded.filter((e) => e.kind === 'click').at(-1);
      c.ok(releasedClick, '延迟的旧点击已被 Go 释放并进入事件日志');
      c.equal(releasedClick.docId, 'd1', '释放的点击仍携带来源文档 d1');

      // Document face re-validates against CURRENT active document state.
      const verdict = ws.dispatch(releasedClick);
      c.equal(verdict.ok, false, '旧文档迟到点击必须被拒绝');
      c.equal(verdict.code, 'STALE_DOCUMENT', '拒绝码为 STALE_DOCUMENT');
      c.equal(ws.getDoc('d2').saveCount, 0, 'd2 的保存处理器一次都没有执行（不保存 d2）');
      c.equal(ws.getDoc('d1').saveCount, 0, 'd1 的保存也没有被执行（作用域校验先于处理器）');
      c.equal(ws.getDoc('d2').state.dirty, false, 'd2 状态未被旧点击改动');

      // A click carrying a stale epoch for the same doc is also rejected.
      const staleEpochClick = makeClick({
        docId: 'd2', bindingEpoch: 1, menuSessionId: 'old-session',
        frozenVersion: 1, actionId: 'file.save',
      });
      const epochVerdict = ws.dispatch(staleEpochClick);
      c.equal(epochVerdict.ok, false);
      c.equal(epochVerdict.code, 'STALE_BINDING_EPOCH', '旧 epoch 点击同样拒绝');
      c.equal(ws.getDoc('d2').saveCount, 0, 'epoch 过期点击不触发 d2 保存');

      // --- 2. Deleting an action while the menu stays open ----------------
      const ws2 = createDemoWorkspace();
      const doc1b = ws2.getDoc('d1');
      const m2 = new MenuMirror();
      m2.receive(ws2.snapshotFor('d1'));
      m2.openMenu('menu.file');
      const saveAsRow = m2.openRows('menu.file').find((r) => r.id === 'file.saveas');
      c.ok(saveAsRow, '打开的冻结菜单里能看到「另存为」file.saveas');

      // Document authors the deletion: unregister action + publish structure delta.
      c.ok(doc1b.removeAction('file.saveas'), '文档侧注销被删除的动作');
      const delPacket = deleteSaveAs(doc1b.menu, { bindingEpoch: ws2.bindingEpoch });
      const delResult = m2.receive(delPacket);
      c.equal(delResult.applied, true, '删除 delta 正常应用到提交树');
      c.ok(m2.items.every((i) => i.id !== 'file.saveas'), '提交树中 file.saveas 已删除');
      c.ok(m2.openRows('menu.file').some((r) => r.id === 'file.saveas'), '冻结的打开菜单仍显示该动作（结构冻结）');
      c.equal(m2.openSession.frozenVersion, delPacket.base, '冻结版本停留在删除前的 base 版本');

      const expiredDeleteClick = m2.clickRow(saveAsRow);
      const deleteVerdict = ws2.dispatch(expiredDeleteClick);
      c.equal(deleteVerdict.ok, false, '打开期间删除的动作，其冻结菜单点击必须被文档拒绝');
      c.equal(deleteVerdict.code, 'ACTION_NOT_FOUND', '拒绝码为 ACTION_NOT_FOUND');

      // --- 3. Live availability + re-validation against current state ------
      const ws3 = createDemoWorkspace();
      const doc1c = ws3.getDoc('d1');
      const m3 = new MenuMirror();
      m3.receive(ws3.snapshotFor('d1'));
      m3.openMenu('menu.file');
      const saveRowEarly = m3.openRows('menu.file').find((r) => r.id === 'file.save');
      c.equal(saveRowEarly.enabled, true, '点击发出时保存处于可用状态');
      const versionBeforeAvail = m3.version;

      // Document state changes (document becomes clean) -> availability patch.
      doc1c.state.dirty = false;
      const avail = setActionEnabled(doc1c.menu, 'file.save', false, { bindingEpoch: ws3.bindingEpoch });
      const availResult = m3.receive(avail);
      c.equal(availResult.applied, true, 'availability 补丁被接受');
      c.equal(m3.version, versionBeforeAvail, '可用状态补丁不改变结构版本');
      const frozenSaveNow = m3.openRows('menu.file').find((r) => r.id === 'file.save');
      c.equal(frozenSaveNow.enabled, false, '开放中的冻结菜单实时置灰（结构未变、可用状态实时）');

      // The earlier click (or a chaos-delayed one) reaches the document now.
      const lateDisabledClick = m3.clickRow(saveRowEarly);
      const disabledVerdict = ws3.dispatch(lateDisabledClick);
      c.equal(disabledVerdict.ok, false, '过期点击必须被文档当前状态再次拒绝');
      c.equal(disabledVerdict.code, 'ACTION_DISABLED', '拒绝码为 ACTION_DISABLED');
      c.equal(doc1c.saveCount, 0, '被禁用期间的点击没有执行保存');

      // And a fresh click after the action is re-enabled succeeds.
      doc1c.state.dirty = true;
      const reEnable = setActionEnabled(doc1c.menu, 'file.save', true, { bindingEpoch: ws3.bindingEpoch });
      m3.receive(reEnable);
      const freshRow = m3.openRows('menu.file').find((r) => r.id === 'file.save');
      const freshClick = m3.clickRow(freshRow);
      const okVerdict = ws3.dispatch(freshClick);
      c.equal(okVerdict.ok, true, '恢复可用后的新点击正常执行');
      c.equal(doc1c.saveCount, 1, 'd1 保存恰好执行一次');
    },
  },
];

// Also export the assertion primitives for tooling / scratch runners.
export { assert };
