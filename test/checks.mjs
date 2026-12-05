import {spawn} from 'node:child_process';
import {createRequire} from 'node:module';
import {once} from 'node:events';
import fs from 'node:fs';
import path from 'node:path';

const require = createRequire(import.meta.url);
const {createUndoModel} = require(path.join(process.cwd(), 'web', 'undoModel.js'));

// --- real implementation harness -----------------------------------------
// The checks drive the actual Go session engine through cmd/protocol, a
// stdio adapter that calls the same internal/app code the HTTP server uses.
// We compile the adapter on demand so the check runs the implementation, not
// a mock.

function goBinary() {
  const out = path.join(process.cwd(), 'test', '.bin', 'protocol');
  fs.mkdirSync(path.dirname(out), {recursive: true});
  // Go can otherwise try to acquire its telemetry upload token, which sandboxed
  // runs may deny; avoid that noisy failure while keeping the build real.
  const env = Object.assign({}, process.env, {GOFLAGS: '-buildvcs=false', GOTELEMETRY: 'off'});
  const res = spawn('go', ['build', '-o', out, './cmd/protocol'], {stdio: 'pipe', env});
  let err = '';
  res.stderr.on('data', (d) => (err += d));
  return new Promise((resolve, reject) => {
    res.on('exit', (code) => {
      if (code !== 0) reject(new Error('go build failed: ' + err));
      else resolve(out);
    });
  });
}

class Protocol {
  // rid is chosen by the caller, so a response for a request issued earlier
  // (for example a wait released by a later cancel) is never misrouted to a
  // different pending request.
  constructor(proc) {
    this.proc = proc;
    this.pending = new Map();
    this.nextRid = 1;
    this.buf = '';
    proc.stdout.setEncoding('utf8');
    proc.stdout.on('data', (chunk) => {
      this.buf += chunk;
      while (true) {
        const i = this.buf.indexOf('\n');
        if (i < 0) break;
        const line = this.buf.slice(0, i);
        this.buf = this.buf.slice(i + 1);
        if (!line.trim()) continue;
        const msg = JSON.parse(line);
        const slot = this.pending.get(msg.rid);
        if (!slot) continue; // late response for an already timed-out rid
        this.pending.delete(msg.rid);
        slot.resolve(msg);
      }
    });
    proc.stderr.setEncoding('utf8');
    this.stderr = '';
    proc.stderr.on('data', (d) => (this.stderr += d));
  }

  newRid() {
    return String(this.nextRid++);
  }

  sendWith(rid, obj) {
    const payload = JSON.stringify(Object.assign({rid, cmd: obj.cmd}, obj));
    this.proc.stdin.write(payload + '\n');
    return new Promise((resolve, reject) => {
      this.pending.set(rid, {resolve, reject});
      setTimeout(() => {
        if (this.pending.has(rid)) {
          this.pending.delete(rid);
          reject(new Error('protocol timeout for ' + payload + this.stderr));
        }
      }, 15000);
    });
  }

  send(obj) {
    return this.sendWith(this.newRid(), obj);
  }
}

async function startProtocol() {
  const bin = await goBinary();
  const proc = spawn(bin, ['-bytes', '2048', '-delay', '40ms'], {stdio: ['pipe', 'pipe', 'pipe']});
  await once(proc, 'spawn');
  return new Protocol(proc);
}

async function withHarness(fn) {
  const p = await startProtocol();
  try {
    return await fn(p);
  } finally {
    p.proc.stdin.end();
    p.proc.kill();
  }
}

// A target registered with both formats, fresh drop point.
async function freshTarget(p, supports = ['text/plain', 'application/x-fragment']) {
  await p.send({cmd: 'target', targetId: 'layout', supports});
  return (await p.send({cmd: 'rotate', targetId: 'layout'})).target;
}

// Begin a source session advertising a large fragment.
async function begin(p, id, opts = {}) {
  return p.send({
    cmd: 'begin',
    id,
    title: opts.title || '大型片段 · 封面图组',
    source: 'source',
    formats: opts.formats || ['text/plain', 'application/x-fragment'],
    bytes: opts.bytes || 2048,
  });
}

const checks = [
  {
    name: 'normal',
    async run(c) {
      await withHarness(async (p) => {
        const target = await freshTarget(p);

        // Source publishes metadata and offers BOTH formats. This is cheap:
        // begin must be much faster than generation and produce no payload.
        const t0 = performance.now();
        const begun = await begin(p, 's-normal', {formats: ['text/plain', 'application/x-fragment']});
        const beginMs = performance.now() - t0;
        c.ok(begun.ok, 'begin succeeded');
        c.equal(begun.session.state, 'advertising', 'drag begins with metadata only');
        c.equal(begun.session.hasContent, false, 'no export content at drag start');
        c.equal(begun.session.accepted, false, 'no generation decision yet');
        c.ok(beginMs < 500, `begin did not pay generation cost (${beginMs.toFixed(1)}ms)`);
        c.ok(begun.beginMicros < 5000, `server begin handler cheap (${begun.beginMicros}us)`);

        // Target confirms: this is the only point generation is requested.
        // With both formats available on both sides, the explicit priority
        // picks application/x-fragment over text/plain.
        const accepted = await p.send({cmd: 'accept', id: 's-normal', targetId: 'layout'});
        c.ok(accepted.ok, 'accept after metadata succeeded');
        c.equal(accepted.format, 'application/x-fragment', 'target picks application/x-fragment by priority');
        c.equal(accepted.session.state, 'generating', 'generation starts on accept');

        const waited = await p.send({cmd: 'wait', id: 's-normal', timeoutMs: 4000});
        c.ok(waited.ok, 'generation finished');
        c.equal(waited.session.state, 'ready', 'generated content ready');
        c.ok(waited.session.contentBytes > 0, 'content produced after accept');
        c.equal(waited.session.format, 'application/x-fragment', 'ready payload keeps chosen format');

        // One session imports exactly once, on the placement it accepted.
        const completed = await p.send({cmd: 'complete', id: 's-normal', targetId: 'layout'});
        c.ok(completed.ok, 'complete binds to accepting target');
        c.ok(completed.bytes > 0, 'imported content has bytes');
        c.equal(completed.content.slice(0, 10), '<fragment>', 'x-fragment payload delivered as fragment');
        const second = await p.send({cmd: 'complete', id: 's-normal', targetId: 'layout'});
        c.equal(second.ok, false, 'a session completes at most one import');

        // The target editor uses web/undoModel.js (the same module the
        // browser loads). One import = one entry = one undo, and undo restores
        // exactly the document before that import.
        const undo = createUndoModel();
        const doc0 = '<p>正文</p>';
        undo.push(doc0, {sessionId: 's-normal', format: 'application/x-fragment'});
        c.equal(undo.size, 1, 'one import pushes exactly one undo entry');
        const doc1 = doc0 + '<div class="imported-fragment">A</div>';
        undo.push(doc1, {sessionId: 's-2', format: 'text/plain'});
        c.equal(undo.size, 2, 'a second import is a second single entry, not per-character edits');
        c.equal(undo.undo().meta.sessionId, 's-2', 'undo pops the most recent import');
        c.equal(undo.peek().html, doc0, 'remaining undo points at state after first import');
        c.equal(undo.undo().html, doc0, 'undo restores the document exactly before that import');
        c.equal(undo.size, 0, 'no residual undo entries');

        await p.send({cmd: 'target', targetId: 'layout', supports: ['text/plain', 'application/x-fragment']});

        // The chosen format must actually be offered by the source: a target
        // that supports both still falls back to text/plain when the source
        // offers only text/plain.
        await begin(p, 's-plain', {formats: ['text/plain']});
        const fallback = await p.send({cmd: 'accept', id: 's-plain', targetId: 'layout'});
        c.equal(fallback.format, 'text/plain', 'text/plain is the priority fallback');
        await p.send({cmd: 'wait', id: 's-plain', timeoutMs: 4000});

        // And a format the target cannot render is never selected.
        await p.send({cmd: 'target', targetId: 'layout', supports: ['text/plain']});
        const fragmentOnly = await begin(p, 's-frag', {formats: ['application/x-fragment']});
        c.ok(fragmentOnly.ok, 'begin fragment-only session');
        const rejected = await p.send({cmd: 'accept', id: 's-frag', targetId: 'layout'});
        c.equal(rejected.ok, false, 'unsupported format is never accepted');
        c.equal((await p.send({cmd: 'get', id: 's-frag'})).session.hasContent, false, 'rejected accept generates nothing');
        await p.send({cmd: 'target', targetId: 'layout', supports: ['text/plain', 'application/x-fragment']});
      });
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      await withHarness(async (p) => {
        const target = await freshTarget(p);

        // s1 is cancelled before any target accepts it: no content may be
        // produced and it can never be imported.
        await begin(p, 's1');
        c.equal((await p.send({cmd: 'cancel', id: 's1', reason: 'drag-abort'})).session.state, 'cancelled', 's1 cancelled');
        c.equal((await p.send({cmd: 'get', id: 's1'})).session.hasContent, false, 'cancelled drag generated nothing');
        const lateAccept = await p.send({cmd: 'accept', id: 's1', targetId: 'layout'});
        c.equal(lateAccept.ok, false, 'cancelled session cannot be accepted into generation');

        // s2 is a new drag. It begins (rotating the drop point) and completes.
        await begin(p, 's2');
        const dropped = await p.send({
          cmd: 'begin',
          id: 's2b',
          title: '大型片段 · 第二个拖动',
          source: 'source',
          formats: ['text/plain', 'application/x-fragment'],
          bytes: 2048,
        });
        c.ok(dropped.ok, 'second drag session begins');
        // The counterexample sequence from materials/cases.json:
        // begin:s1, cancel:s1, begin:s2, complete:s1
        const s1Again = await p.send({cmd: 'complete', id: 's1', targetId: 'layout'});
        c.equal(s1Again.ok, false, 's1 result cannot be completed after cancel (case sequence)');
        c.equal(s1Again.session, undefined, 'no content returned for cancelled s1');

        // The strong guarantee: even if s1 had somehow generated, its
        // placement is stale once a new drag rotated the drop point, so the
        // server rejects a delivery for it. Exercise with a session that was
        // accepted, held, then abandoned before cancel.
        await p.send({cmd: 'target', targetId: 'layout', supports: ['text/plain', 'application/x-fragment']});
        await p.send({cmd: 'rotate', targetId: 'layout'});
        await begin(p, 's3');
        const acc3 = await p.send({cmd: 'accept', id: 's3', targetId: 'layout'});
        c.equal(acc3.format, 'application/x-fragment', 's3 accepted and generating');
        // Before s3 completes, user starts a new drag: placement rotates.
        await p.send({cmd: 'rotate', targetId: 'layout'});
        await p.send({cmd: 'wait', id: 's3', timeoutMs: 4000});
        const stale = await p.send({cmd: 'complete', id: 's3', targetId: 'layout'});
        c.equal(stale.ok, false, 'a result confirmed for an older drop point cannot land on the new one');

        // s2 imports once on its own placement.
        const acc2 = await p.send({cmd: 'accept', id: 's2', targetId: 'layout'});
        c.ok(acc2.ok, 's2 accepted');
        await p.send({cmd: 'wait', id: 's2', timeoutMs: 4000});
        const done2 = await p.send({cmd: 'complete', id: 's2', targetId: 'layout'});
        c.ok(done2.ok, 's2 rounds with its own placement');
      });
    },
  },
  {
    name: 'recovery',
    async run(c) {
      await withHarness(async (p) => {
        const target = await freshTarget(p);

        // Confirmed generation + source window closes: generation may finish
        // and be imported exactly once.
        await begin(p, 's-confirmed');
        const acc = await p.send({cmd: 'accept', id: 's-confirmed', targetId: 'layout'});
        c.ok(acc.ok, 'confirmed session accepted');
        c.ok((await p.send({cmd: 'hold', id: 's-confirmed'})).ok, 'completion held for ordering test');
        const closed = await p.send({cmd: 'close-source', id: 's-confirmed'});
        c.ok(closed.ok, 'source window close handled');
        c.equal(closed.session.state, 'generating', 'confirmed generation survives source close');
        c.equal(closed.session.sourceClosed, true, 'source close recorded');
        await p.send({cmd: 'release', id: 's-confirmed'});
        const ready = await p.send({cmd: 'wait', id: 's-confirmed', timeoutMs: 4000});
        c.equal(ready.session.state, 'ready', 'confirmed generation finished after source close');
        const first = await p.send({cmd: 'complete', id: 's-confirmed', targetId: 'layout'});
        c.ok(first.ok, 'confirmed import completes after source close');
        const again = await p.send({cmd: 'complete', id: 's-confirmed', targetId: 'layout'});
        c.equal(again.ok, false, 'only one import after source close');

        // Unconfirmed session + source close: immediately invalid, can never
        // be accepted or generate.
        await begin(p, 's-unconfirmed');
        const invalidated = await p.send({cmd: 'close-source', id: 's-unconfirmed'});
        c.equal(invalidated.session.state, 'invalid', 'unconfirmed session invalidated on source close');
        const noAccept = await p.send({cmd: 'accept', id: 's-unconfirmed', targetId: 'layout'});
        c.equal(noAccept.ok, false, 'invalidated session cannot be accepted');
        c.equal((await p.send({cmd: 'get', id: 's-unconfirmed'})).session.hasContent, false, 'invalidated session has no content');

        // Cancelling during generation releases every waiter (the wait returns
        // without error and sees the cancelled state).
        await p.send({cmd: 'rotate', targetId: 'layout'});
        await begin(p, 's-mid');
        await p.send({cmd: 'accept', id: 's-mid', targetId: 'layout'});
        c.ok((await p.send({cmd: 'hold', id: 's-mid'})).ok, 'mid-generation completion held');
        // Issue the wait and register its pending slot before the cancel, so
        // its release cannot race an unawaited send().
        const waiter = p.sendWith(p.newRid(), {cmd: 'wait', id: 's-mid', timeoutMs: 6000});
        await new Promise((r) => setTimeout(r, 120));
        const cancelled = await p.send({cmd: 'cancel', id: 's-mid', reason: 'drag-abort'});
        c.equal(cancelled.session.state, 'cancelled', 'cancel during generation wins');
        const released = await waiter;
        c.ok(released.ok, 'waiter released by cancel, not timed out');
        c.equal(released.session.state, 'cancelled', 'waiter observes cancellation');
        c.equal(released.session.hasContent, false, 'mid-generation cancel produced no content');
        c.equal((await p.send({cmd: 'complete', id: 's-mid', targetId: 'layout'})).ok, false, 'cancelled generation cannot import');

        // Target disappears mid-generation: with no target left, generation
        // terminates instead of producing a stranded result.
        await p.send({cmd: 'rotate', targetId: 'layout'}).catch(() => {});
        // Re-register in case it was closed in another group; this harness is
        // fresh per group, so rotate above is enough.
        await begin(p, 's-no-target');
        await p.send({cmd: 'accept', id: 's-no-target', targetId: 'layout'});
        c.ok((await p.send({cmd: 'hold', id: 's-no-target'})).ok, 'no-target completion held');
        const w2 = p.sendWith(p.newRid(), {cmd: 'wait', id: 's-no-target', timeoutMs: 6000});
        await new Promise((r) => setTimeout(r, 120));
        const closedTarget = await p.send({cmd: 'close-target', targetId: 'layout'});
        c.equal(closedTarget.sessions.length, 1, 'one in-flight session targeted the closed window');
        c.equal(closedTarget.sessions[0].state, 'cancelled', 'generation terminated when no target remains');
        const released2 = await w2;
        c.ok(released2.ok, 'no-target wait released');
        c.equal(released2.session.hasContent, false, 'no-target generation produced nothing');
      });
    },
  },
];

export {checks};
