import fs from 'node:fs';
import {pathToFileURL} from 'node:url';
import assert from 'node:assert/strict';

const web = (name) => pathToFileURL(process.cwd() + '/cmd/server/web/' + name).href;
const protocol = await import(web('protocol.js'));
const {LabSession, LabStore, explain} = await import(web('lab.js'));
const {Receiver, Sender} = protocol;

const fixture = JSON.parse(fs.readFileSync('materials/channel.json', 'utf8'));
const channelID = protocol.fromHex(fixture.channelIDHex);
const rootKey = protocol.fromHex(fixture.rootKeyHex);

function session() { return new LabSession(channelID, rootKey); }

async function run(c) {
  // ---------------- Normal: bad tag on a future frame changes nothing. ------
  const s = session();
  for (let i = 0; i < 4; i++) await s.send(`m${i}`, `text-${i}`);
  const before = await s.snapshot();
  const outcome = await s.deliverTampered(3);
  c.equal(outcome.code, 'authentication', 'tampered tag is rejected as authentication failure');
  const after = await s.snapshot();
  c.equal(after.nextIndex, before.nextIndex, 'bad tag leaves the chain index unchanged');
  c.equal(after.skippedCount, 0, 'bad tag caches no skipped keys');
  c.equal(after.chainDigest, before.chainDigest, 'bad tag leaves the chain digest unchanged');
  c.equal(after.storeSaves, 0, 'bad tag commits nothing');
  c.equal(after.plaintext, '', 'no unauthenticated plaintext is shown as a preview');

  // Genuine future frame still works, and a forged far-ahead index is bounded.
  const ok = await s.deliver(3);
  c.ok(ok.ok, 'genuine future frame authenticates');
  c.equal((await s.snapshot()).skippedCount, 3, 'index 3 caches three skipped keys');

  // ---------------- Counterexample: 2, 0, 1, then duplicate 0. --------------
  const counter = session();
  for (let i = 0; i < 4; i++) await counter.send(`m${i}`, `text-${i}`);
  c.equal((await counter.deliver(2)).plaintext, 'text-2', 'index 2 delivered first');
  c.equal((await counter.deliver(0)).plaintext, 'text-0', 'late index 0 uses its skipped key');
  c.equal((await counter.deliver(1)).plaintext, 'text-1', 'late index 1 uses its skipped key');
  const dup = await counter.deliver(0);
  c.ok(!dup.ok && dup.code === 'duplicate', 'repeating index 0 is rejected as duplicate');
  c.equal((await counter.snapshot()).skippedCount, 0, 'all skipped keys consumed');

  // Same logical id, changed payload: refused, no index reuse.
  const retried = await counter.send('m0', 'text-0');
  c.ok(retried.retried, 'retry of the same logical message is reported as a retry');
  c.equal(counter.outgoing.length, 4, 'retry did not add a logical message');
  let changed;
  try { await counter.sendChanged('m0', 'DIFFERENT'); } catch (err) { changed = err; }
  c.equal(changed?.code, 'payload-mismatch', 'changing the payload is refused');
  c.equal((await counter.sender.snapshot()).nextIndex, 4, 'sender index did not advance on refusal');

  // ---------------- Recovery: persistence failure commits nothing. ----------
  const recover = session();
  for (let i = 0; i < 2; i++) await recover.send(`m${i}`, `text-${i}`);
  recover.toggleStore();
  c.ok(recover.store.fail, 'persistence failure is armed');
  const failed = await recover.deliver(0);
  c.equal(failed.code, 'persistence', 'first receive reports the persistence failure');
  c.equal((await recover.snapshot()).nextIndex, 0, 'failed persistence does not advance the chain');
  c.equal((await recover.snapshot()).plaintext, '', 'failed persistence releases no plaintext');
  recover.toggleStore();
  const retry = await recover.deliver(0);
  c.ok(retry.ok && retry.plaintext === 'text-0', 'retrying the identical ciphertext succeeds');
  c.equal(recover.store.saves, 1, 'exactly one commit after recovery');
}

async function runBrowserDemo(c) {
  // The controller (app.js) is loaded in Node with a minimal DOM stub. It must
  // build a real session, paint counters/digest into the page, and bind every
  // control named in the demo instructions to a real handler.
  const values = new Map();
  const make = (id) => {
    const el = {
      id, value: '', textContent: '', dataset: {}, children: [], _listeners: {},
      addEventListener(type, fn) { this._listeners[type] = fn; },
      replaceChildren() { this.children = []; },
      append(child) { this.children.push(child); },
    };
    values.set(id, el);
    return el;
  };
  globalThis.document = {
    getElementById: (id) => values.get(id) ?? make(id),
    createElement: (tag) => {
      const el = make(`${tag}-${values.size}`);
      el.tag = tag;
      return el;
    },
    createTextNode: (text) => ({text}),
  };
  globalThis.window = globalThis;
  try { globalThis.navigator = globalThis.navigator ?? {}; } catch { /* Node exposes a read-only navigator */ }
  globalThis.fetch = async () => ({ok: true, async json() { return fixture; }});

  await import(web('app.js'));
  await new Promise((resolve) => setTimeout(resolve, 100));
  await globalThis.lab.refresh();

  c.ok(globalThis.lab.session instanceof LabSession, 'controller built a real lab session');
  c.equal(globalThis.document.getElementById('next-index').textContent, '0', 'controller paints the chain index');
  c.equal(globalThis.document.getElementById('skipped-count').textContent, '0 / 8', 'controller paints skipped-key capacity');
  c.equal((globalThis.document.getElementById('chain-digest').textContent || '').length, 64, 'controller paints a SHA-256 digest');
  c.equal(globalThis.document.getElementById('plaintext-output').dataset.kind, 'none', 'no plaintext is shown before authentication');

  // Drive the UI buttons themselves, not just the library.
  globalThis.document.getElementById('logical-id').value = 'ui-a';
  globalThis.document.getElementById('plaintext').value = 'ui-hello';
  await globalThis.document.getElementById('send')._listeners.click();
  c.equal(globalThis.document.getElementById('note').dataset.kind, 'ok', 'send button reports success');
  c.equal(globalThis.document.getElementById('sender-next').textContent, '1', 'send button advanced the sender index');
  c.equal(globalThis.document.getElementById('outgoing').children.length, 1, 'send button listed the frame');

  globalThis.document.getElementById('plaintext').value = 'ui-hello';
  await globalThis.document.getElementById('send-changed')._listeners.click();
  c.equal(globalThis.document.getElementById('note').dataset.kind, 'warn', 'same payload change button explains it is a retry');

  globalThis.document.getElementById('deliver-index').value = '';
  await globalThis.document.getElementById('deliver-next')._listeners.click();
  c.ok(globalThis.document.getElementById('plaintext-output').dataset.kind === 'ok', 'deliver button releases authenticated plaintext');
  c.equal(globalThis.document.getElementById('plaintext-output').textContent, 'ui-hello', 'deliver button shows only authenticated content');

  // Send a second frame; a tampered tag on the future index 1 must not publish.
  globalThis.document.getElementById('logical-id').value = 'ui-b';
  globalThis.document.getElementById('plaintext').value = 'ui-two';
  await globalThis.document.getElementById('send')._listeners.click();
  globalThis.document.getElementById('tamper-index').value = '1';
  await globalThis.document.getElementById('deliver-tampered')._listeners.click();
  c.equal(globalThis.document.getElementById('note').dataset.kind, 'error', 'tamper button reports an authentication failure');
  c.equal(globalThis.document.getElementById('plaintext-output').dataset.kind, 'none', 'tamper button clears the plaintext pane');
  c.equal(globalThis.document.getElementById('next-index').textContent, '1', 'tamper button did not move the chain');

  // Genuine retry of the same index succeeds; a second delivery is a duplicate.
  globalThis.document.getElementById('deliver-index').value = '1';
  await globalThis.document.getElementById('deliver-next')._listeners.click();
  c.ok(globalThis.document.getElementById('plaintext-output').dataset.kind === 'ok', 'genuine frame after tamper succeeds');
  c.equal(globalThis.document.getElementById('plaintext-output').textContent, 'ui-two', 'genuine frame released expected plaintext');
  await globalThis.document.getElementById('deliver-next')._listeners.click();
  c.equal(globalThis.document.getElementById('note').dataset.kind, 'warn', 'duplicate delivery is reported');

  // Persistence failure on index 2: no commit, no plaintext; retry succeeds.
  globalThis.document.getElementById('logical-id').value = 'ui-c';
  globalThis.document.getElementById('plaintext').value = 'ui-three';
  await globalThis.document.getElementById('send')._listeners.click();
  await globalThis.document.getElementById('toggle-store')._listeners.click();
  c.equal(globalThis.document.getElementById('fail-store').dataset.kind, 'error', 'store toggle paints the failing store');
  c.ok(globalThis.lab.session.store.fail, 'store toggle actually arms the failure');
  globalThis.document.getElementById('deliver-index').value = '2';
  await globalThis.document.getElementById('deliver-next')._listeners.click();
  c.equal(globalThis.document.getElementById('note').dataset.kind, 'error', 'delivery under persistence failure is an error');
  c.equal(globalThis.document.getElementById('next-index').textContent, '2', 'persistence failure did not advance the chain');
  c.equal(globalThis.document.getElementById('plaintext-output').dataset.kind, 'none', 'persistence failure released nothing');
  await globalThis.document.getElementById('toggle-store')._listeners.click();
  await globalThis.document.getElementById('deliver-next')._listeners.click();
  c.ok(globalThis.document.getElementById('plaintext-output').dataset.kind === 'ok', 'retrying the same ciphertext succeeds');
  c.equal(globalThis.document.getElementById('plaintext-output').textContent, 'ui-three', 'retry released the expected plaintext');

  await globalThis.document.getElementById('reset')._listeners.click();
  c.equal(globalThis.document.getElementById('next-index').textContent, '0', 'reset button returns the chain to index 0');

  for (const id of ['send', 'send-changed', 'deliver-next', 'deliver-tampered', 'toggle-store', 'reset', 'copy-digest']) {
    c.ok(values.get(id)?._listeners.click, `${id} has a bound click handler`);
  }
}

export {run, runBrowserDemo};
