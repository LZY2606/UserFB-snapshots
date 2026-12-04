// Browser controller. All protocol decisions and every user-visible operation
// live in lab.js so the same session can be driven headlessly by
// test/browser-demo.mjs. This file only renders the session into the DOM.
// The lab moves synthetic teaching bytes only; it is not a chat client.
import {LabSession, explain, frameIndexOf} from './lab.js';
import {fromHex} from './protocol.js';

const $ = (id) => document.getElementById(id);
let session = null;

function paint(snapshot) {
  $('next-index').textContent = String(snapshot.nextIndex);
  $('skipped-count').textContent = `${snapshot.skippedCount} / ${snapshot.capacity}`;
  $('skipped-indexes').textContent = snapshot.skippedIndexes.length ? snapshot.skippedIndexes.join(', ') : '(none)';
  $('chain-digest').textContent = snapshot.chainDigest;
  $('sender-next').textContent = String(snapshot.senderNext);
  $('store-saves').textContent = String(snapshot.storeSaves);
  $('fail-store').textContent = snapshot.storeFail ? 'FAIL（保存会抛错）' : 'healthy';
  $('fail-store').dataset.kind = snapshot.storeFail ? 'error' : 'ok';
  $('plaintext-output').textContent = snapshot.plaintext || '(no authenticated plaintext)';
  $('plaintext-output').dataset.kind = snapshot.plaintext ? 'ok' : 'none';
  $('note').textContent = snapshot.note.text;
  $('note').dataset.kind = snapshot.note.kind;

  const list = $('outgoing');
  list.replaceChildren();
  for (const entry of snapshot.outgoing) {
    const item = document.createElement('li');
    const index = frameIndexOf(entry.frame);
    item.dataset.index = String(index);
    const label = document.createElement('strong');
    label.textContent = `#${index}`;
    item.append(label, document.createTextNode(` ${entry.logicalID} — ${entry.text}`));
    list.append(item);
  }
}

async function refresh() { paint(await session.snapshot()); }

async function guarded(action) {
  try {
    await action();
  } catch (err) {
    $('note').textContent = explain(err);
    $('note').dataset.kind = 'error';
  }
  if (session) await refresh();
}

async function boot() {
  const response = await fetch('/api/channel', {cache: 'no-store'});
  if (!response.ok) throw new Error('channel fixture unavailable');
  const fixture = await response.json();
  session = new LabSession(fromHex(fixture.channelIDHex), fromHex(fixture.rootKeyHex));
  session.note = {
    kind: 'info',
    text: `样例通道 ${fixture.channelIDHex} 已从 materials/channel.json 载入。仅教学字节，不是 Signal。`,
  };
  // Exposed for the browser console and scripted demos.
  window.lab = {get session() { return session; }, refresh};
  await refresh();
}

function onSend() {
  return guarded(async () => {
    const id = $('logical-id').value.trim() || `msg-${session.outgoing.length}`;
    const result = await session.send(id, $('plaintext').value);
    const index = frameIndexOf(result.frame);
    $('tamper-index').value = String(index);
    $('deliver-index').value = String(index);
  });
}

function onSendChanged() {
  return guarded(async () => {
    const id = $('logical-id').value.trim();
    if (!id) return;
    await session.sendChanged(id, $('plaintext').value);
  });
}

function onDeliver() {
  return guarded(async () => {
    const raw = $('deliver-index').value.trim();
    await session.deliver(raw === '' ? null : Number(raw));
  });
}

function onDeliverTampered() {
  return guarded(async () => {
    const raw = $('tamper-index').value.trim();
    await session.deliverTampered(raw === '' ? null : Number(raw));
  });
}

function onToggleStore() {
  return guarded(async () => { session.toggleStore(); });
}

function onReset() {
  return guarded(async () => { session.reset(); });
}

async function copyDigest() {
  try {
    await navigator.clipboard.writeText($('chain-digest').textContent);
    $('note').textContent = '链摘要已复制。它只是展示用摘要，密钥本身从不显示。';
    $('note').dataset.kind = 'ok';
  } catch {
    $('note').textContent = '此浏览器上下文不可用剪贴板。';
    $('note').dataset.kind = 'warn';
  }
}

function wire() {
  $('send').addEventListener('click', onSend);
  $('send-changed').addEventListener('click', onSendChanged);
  $('deliver-next').addEventListener('click', onDeliver);
  $('deliver-tampered').addEventListener('click', onDeliverTampered);
  $('toggle-store').addEventListener('click', onToggleStore);
  $('reset').addEventListener('click', onReset);
  $('copy-digest').addEventListener('click', copyDigest);
}

boot().then(wire, (err) => {
  $('note').textContent = `启动失败：${err.message}。请从 cmd/server 提供的页面打开本实验。`;
  $('note').dataset.kind = 'error';
});
