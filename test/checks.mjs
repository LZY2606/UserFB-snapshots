// Real-implementation checks. Each group starts the actual Go service in
// -stdio mode and sends requests through its real HTTP mux and engine. stdio
// is used so the checks run even where the host forbids binding sockets; the
// browser build talks to the same mux over TCP.
import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';
import path from 'node:path';

const repoRoot = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const serviceDir = path.join(repoRoot, 'stage');
const webDir = path.join(repoRoot, 'web');

function startServer() {
  const proc = spawn('go', ['run', '.', '-stdio', '-web', webDir], {
    cwd: serviceDir,
    env: {...process.env, GOTOOLCHAIN: 'local', GOTELEMETRY: 'off'},
    stdio: ['pipe', 'pipe', 'pipe'],
  });
  let nextID = 1;
  const pending = new Map();
  const boot = new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('server did not start within 45s')), 45000);
    let errBuf = '';
    proc.stderr.on('data', (chunk) => {
      errBuf += chunk.toString();
      if (errBuf.includes('stdio mode')) {
        clearTimeout(timer);
        resolve();
      }
    });
    proc.once('exit', (code) => {
      clearTimeout(timer);
      reject(new Error(`server exited early code=${code}: ${errBuf.slice(-600)}`));
    });
  });
  let buf = '';
  proc.stdout.setEncoding('utf8');
  proc.stdout.on('data', (chunk) => {
    buf += chunk;
    const lines = buf.split('\n');
    buf = lines.pop();
    for (const line of lines) {
      if (!line.trim()) continue;
      const msg = JSON.parse(line);
      const resolve = pending.get(msg.id);
      if (resolve) {
        pending.delete(msg.id);
        resolve({status: msg.status, payload: msg.payload});
      }
    }
  });
  proc.once('exit', (code) => {
    for (const [, reject] of pending) reject(new Error(`server exited code=${code}`));
    pending.clear();
  });

  function call(pathName, {method = 'GET', token, body} = {}) {
    return new Promise((resolve, reject) => {
      const id = nextID++;
      pending.set(id, resolve);
      const line = JSON.stringify({id, method, path: pathName, token: token || '', body});
      proc.stdin.write(line + '\n');
      setTimeout(() => {
        if (pending.has(id)) {
          pending.delete(id);
          reject(new Error(`no response for ${method} ${pathName}`));
        }
      }, 20000);
    });
  }

  return {proc, boot, call};
}

async function stopServer(srv) {
  if (!srv) return;
  srv.proc.stdin.end();
  srv.proc.kill('SIGTERM');
  await new Promise((resolve) => {
    if (srv.proc.exitCode !== null) return resolve();
    srv.proc.once('exit', resolve);
    setTimeout(resolve, 1500);
  });
}

// Thin session helper bound to one server process; mirrors the browser window.
function window_(srv) {
  let token = '';
  return {
    async join(operator) {
      const r = await srv.call('/api/join', {method: 'POST', body: {operator}});
      if (r.payload.ok) token = r.payload.session.token;
      return r;
    },
    async takeover(operator) {
      const r = await srv.call('/api/takeover', {method: 'POST', body: {operator}});
      if (r.payload.ok) token = r.payload.session.token;
      return r;
    },
    standby(cue_id, revision) {
      return srv.call('/api/standby', {method: 'POST', token, body: {cue_id, revision}});
    },
    go(cue_id) {
      return srv.call('/api/go', {method: 'POST', token, body: {cue_id}});
    },
    retry(cue_id, reason) {
      return srv.call('/api/retry', {method: 'POST', token, body: {cue_id, reason}});
    },
    edit(cue_id, patch) {
      return srv.call('/api/edit', {method: 'POST', token, body: {cue_id, patch}});
    },
    sim(next_reply) {
      return srv.call('/api/sim-device', {method: 'POST', token, body: {next_reply}});
    },
    rehearsalBack() { return srv.call('/api/rehearsal/back', {method: 'POST', token}); },
    rehearsalForward() { return srv.call('/api/rehearsal/forward', {method: 'POST', token}); },
    state() { return srv.call('/api/state', {token}); },
    get token() { return token; },
  };
}

const checks = [
  {
    name: 'normal',
    async run(c) {
      const srv = startServer();
      try {
        await srv.boot;
        const main = window_(srv);
        const replacement = window_(srv);
        await main.join('a');
        const st = await main.standby('c1', 1);
        c.equal(st.payload.ok, true, 'normal: main controller armed c1 rev 1');
        c.equal(st.payload.snapshot.standby.operator, 'a', 'normal: standby bound to operator a');
        c.equal(st.payload.snapshot.standby.revision, 1, 'normal: standby bound to cue revision 1');

        const takeover = await replacement.takeover('b');
        c.equal(takeover.payload.ok, true, 'normal: operator b took over');
        c.equal(takeover.payload.snapshot.standby, null, 'normal: takeover cancels a standby');
        c.equal(takeover.payload.snapshot.controller, 'b', 'normal: controller is now b');

        const before = (await replacement.state()).payload.snapshot.receipts.length;
        const oldGo = await main.go('c1');
        c.equal(oldGo.status, 409, 'normal: stale window GO rejected');
        c.equal(oldGo.payload.error.code, 'stale_session', 'normal: stale GO reports stale_session');

        const freshGo = await replacement.go('c1');
        c.equal(freshGo.status, 409, 'normal: replacement cannot GO without re-arming');
        c.equal(freshGo.payload.error.code, 'no_standby', 'normal: it requires its own standby');
        const after = (await replacement.state()).payload.snapshot.receipts.length;
        c.equal(after, before, 'normal: device received no new request');

        const reArm = await replacement.standby('c1', 1);
        c.equal(reArm.payload.ok, true, 'normal: replacement re-arms c1');
        const go = await replacement.go('c1');
        c.equal(go.status, 200, 'normal: replacement GO accepted after re-arm');
        c.equal(go.payload.receipt.status, 'confirmed', 'normal: receipt confirmed');
        c.equal(go.payload.snapshot.receipts.length, after + 1, 'normal: exactly one request after re-arm');
      } finally {
        await stopServer(srv);
      }
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const srv = startServer();
      try {
        await srv.boot;
        const op = window_(srv);
        await op.join('a');
        await op.sim('lost');
        await op.standby('c2', 1);
        const go = await op.go('c2');
        c.equal(go.status, 200, 'counterexample: first GO reaches simulated device');
        c.equal(go.payload.receipt.status, 'unknown', 'counterexample: lost reply marks effect unknown');
        const unknownReceipt = go.payload.receipt;
        c.equal(go.payload.snapshot.cues.find((x) => x.id === 'c2').unknown, true,
          'counterexample: cue badge shows unknown');

        const before = (await op.state()).payload.snapshot.receipts.length;
        await op.standby('c2', 1);
        const again = await op.go('c2');
        c.equal(again.status, 409, 'counterexample: ordinary GO again is refused');
        c.equal(again.payload.error.code, 'effect_unknown', 'counterexample: refusal code effect_unknown');
        const after = (await op.state()).payload.snapshot.receipts.length;
        c.equal(after, before, 'counterexample: no duplicate device request');
        c.equal(after, 1, 'counterexample: device request count stays 1');

        const noReason = await op.retry('c2', '');
        c.equal(noReason.status, 400, 'counterexample: explicit retry needs a reason');
        c.equal(noReason.payload.error.code, 'invalid_reason', 'counterexample: missing reason code');

        const retry = await op.retry('c2', '确认前一请求未到达设备');
        c.equal(retry.status, 200, 'counterexample: retry with reason accepted');
        c.equal(retry.payload.receipt.status, 'confirmed', 'counterexample: retry receipt confirmed');
        c.ok(retry.payload.receipt.request_id !== unknownReceipt.request_id,
          'counterexample: retry creates a new request ID');
        c.equal(retry.payload.receipt.previous_request_id, unknownReceipt.request_id,
          'counterexample: retry receipt links the lost request');
        c.equal(retry.payload.snapshot.receipts.length, 2, 'counterexample: one new request only');
        c.equal(retry.payload.snapshot.cues.find((x) => x.id === 'c2').unknown, false,
          'counterexample: cue no longer uncertain after confirmed retry');
      } finally {
        await stopServer(srv);
      }
    },
  },
  {
    name: 'recovery',
    async run(c) {
      const srv = startServer();
      try {
        await srv.boot;
        const op = window_(srv);
        await op.join('a');
        const standby = await op.standby('c1', 1);
        c.equal(standby.payload.snapshot.standby.cue_id, 'c1', 'recovery: c1 rev 1 armed');
        c.equal(standby.payload.snapshot.cues[0].revision, 1, 'recovery: cue starts at rev 1');

        const edit = await op.edit('c1', {title: '开场 · 观众席全暗', detail: '观众席顶灯全灭。'});
        c.equal(edit.status, 200, 'recovery: edit saved');
        c.equal(edit.payload.snapshot.cues[0].revision, 2, 'recovery: edit bumps revision to 2');
        c.equal(edit.payload.snapshot.standby, null, 'recovery: edit cancels the armed standby');

        const go = await op.go('c1');
        c.equal(go.status, 409, 'recovery: GO after edit is refused');
        c.equal(go.payload.error.code, 'no_standby', 'recovery: must re-arm after edit');
        c.equal(go.payload.snapshot.receipts.length, 0, 'recovery: no device request was made');

        const stale = await op.standby('c1', 1);
        c.equal(stale.status, 409, 'recovery: stale revision cannot be armed');
        c.equal(stale.payload.error.code, 'revision_conflict', 'recovery: revision conflict reported');

        const reArm = await op.standby('c1', 2);
        c.equal(reArm.payload.ok, true, 'recovery: re-arm at rev 2');
        const ok = await op.go('c1');
        c.equal(ok.status, 200, 'recovery: GO works after re-arm');
        c.equal(ok.payload.receipt.cue_revision, 2, 'recovery: executed revision is the edited one');

        await op.rehearsalForward();
        await op.rehearsalForward();
        c.equal((await op.state()).payload.snapshot.position.index, 2, 'recovery: rehearsal moved forward');
        const back = await op.rehearsalBack();
        c.equal(back.payload.snapshot.position.index, 1, 'recovery: rehearsal back moves position only');
        c.equal(back.payload.snapshot.receipts.length, 1, 'recovery: executed effect not revoked');
        c.equal(back.payload.snapshot.cues[0].last_receipt.status, 'confirmed',
          'recovery: c1 keeps its confirmed effect after rehearsal back');
      } finally {
        await stopServer(srv);
      }
    },
  },
];

export {checks};
