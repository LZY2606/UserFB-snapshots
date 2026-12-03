import assert from 'node:assert/strict';
import { Writable } from 'node:stream';
import { access } from 'node:fs/promises';
import { h } from 'preact';
import { Suspense } from 'preact/compat';
import { renderToString } from '../src/index.js';
import { renderToReadableStream } from '../src/stream.js';
import { renderToPipeableStream } from '../src/stream-node.js';
import { createInitScript, createSubtree } from '../src/lib/client.js';
import { browser, deferred, tick } from './browser.mjs';

function gate(name) {
  const d = deferred();
  let ready = false;
  function Child() {
    if (!ready) throw d.promise;
    return h('button', { 'data-name': name }, name + ':42');
  }
  return {
    vnode: h(Suspense, { fallback: h('button', { 'data-name': name }, name + ':wait') }, h(Child)),
    resolve() { ready = true; d.resolve(); }, reject: d.reject
  };
}

assert.equal(renderToString(h('output', null, 6 * 7)), '<output>42</output>');
for (const kind of ['web', 'node']) {
  const good = gate('good'), bad = gate('bad');
  const failure = new Error('local failure');
  const chunks = [], errors = [];
  let done;
  if (kind === 'web') {
    const stream = renderToReadableStream(h('section', null, good.vnode, bad.vnode), { onError: e => errors.push(e) });
    done = (async () => { for await (const bytes of stream) chunks.push(new TextDecoder().decode(bytes)); await stream.allReady; })();
  } else {
    const completion = deferred();
    const target = new Writable({ write(bytes, encoding, next) { chunks.push(bytes.toString()); next(); } });
    target.on('finish', completion.resolve); target.on('error', completion.reject);
    renderToPipeableStream(h('section', null, good.vnode, bad.vnode), { onError: e => errors.push(e) }).pipe(target);
    done = completion.promise;
  }
  await tick();
  assert.match(chunks[0], /good:wait/);
  assert.match(chunks[0], /bad:wait/);
  const b = browser();
  for (const chunk of chunks) b.append(chunk);
  const old = b.root.querySelector('[data-name="good"]');
  assert.equal(old.textContent, 'good:wait');
  let cursor = chunks.length;
  good.resolve(); await tick();
  assert.ok(chunks.length > cursor);
  for (const chunk of chunks.slice(cursor)) b.append(chunk);
  assert.equal(old.isConnected, true);
  assert.ok(b.frames.length > 0);
  b.flushFrames();
  const current = b.root.querySelector('[data-name="good"]');
  assert.equal(current.textContent, 'good:42');
  assert.notEqual(current, old);
  assert.equal(old.isConnected, false);
  cursor = chunks.length;
  bad.reject(failure); await done;
  assert.equal(errors.length, 1);
  assert.equal(errors[0], failure);
  for (const chunk of chunks.slice(cursor)) b.append(chunk);
  assert.match(b.root.innerHTML, /\$s!:/);
  assert.equal(b.root.querySelector('[data-name="bad"]').textContent, 'bad:wait');
  assert.equal(b.root.querySelector('[data-name="good"]'), current);
  assert.equal(b.root.querySelectorAll('button').length, 2);
  console.log(`BASELINE ${kind} normal=42 fallback_replaced=1 local_errors=1 sibling_preserved=1 frame_gated=1`);
}

for (const kind of ['web', 'node']) {
  const waiting = gate('abort');
  const reason = new Error('stop');
  const chunks = [], errors = [];
  let abort, done;
  if (kind === 'web') {
    const controller = new AbortController();
    const stream = renderToReadableStream(waiting.vnode, { signal: controller.signal, onError: e => errors.push(e) });
    abort = () => controller.abort(reason);
    done = (async () => { for await (const bytes of stream) chunks.push(new TextDecoder().decode(bytes)); await stream.allReady; })();
  } else {
    const completion = deferred();
    const target = new Writable({ write(bytes, encoding, next) { chunks.push(bytes.toString()); next(); } });
    target.on('finish', completion.resolve); target.on('error', completion.reject);
    const stream = renderToPipeableStream(waiting.vnode, { onError: e => errors.push(e) });
    stream.pipe(target); abort = () => stream.abort(reason); done = completion.promise;
  }
  await tick(); abort(); await done;
  assert.equal(errors.length, 1); assert.equal(errors[0], reason);
  const count = chunks.length;
  waiting.resolve(); await tick();
  assert.equal(chunks.length, count);
  assert.match(chunks.join(''), /\$s!:/);
  console.log(`BASELINE ${kind} abort_local=1 late_write=0`);
}

// Existing __k ownership must continue to prevent streamed replacement.
const owned = browser();
owned.append(createInitScript('a"b') + '<!--$s:own--><button>client:7</button><!--/$s:own-->');
const node = owned.root.querySelector('button');
owned.root.__k = { type: 'button', __e: node, __k: [] };
owned.append(createSubtree('own', '<button>server:42</button>'));
owned.flushFrames();
assert.equal(owned.root.querySelector('button'), node);
assert.equal(node.textContent, 'client:7');
assert.match(createInitScript('a"b'), /nonce="a&amp;quot;b"|nonce="a&quot;b"/);
await assert.rejects(access(new URL('../src/handoff.js', import.meta.url)), { code: 'ENOENT' });
console.log('BASELINE ownership_preserved=1 nonce_escaped=1 handoff_api=absent');
