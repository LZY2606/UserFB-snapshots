// Browser demonstration script. Requires Playwright (not a project runtime
// dependency). Install and run:
//
//   npm i -D playwright && npx playwright install chromium
//   node test/browser-demo.mjs
//
// It starts the real local server, opens the real page, drives the same
// buttons a user would click, and asserts visible UI state plus the action
// counters. Every behaviour it demonstrates is implemented in
// public/app.js + src/domain.js; this file only carries assertions.

import {chromium} from 'playwright';
import {spawn} from 'node:child_process';
import assert from 'node:assert/strict';

const PORT = 4188;
const base = `http://127.0.0.1:${PORT}`;

async function main() {
  const server = spawn(process.execPath, ['src/server.mjs'], {
    env: {...process.env, PORT: String(PORT)},
    stdio: ['ignore', 'pipe', 'pipe']
  });
  await waitFor(async () => (await fetch(base + '/api/state')).ok);

  const browser = await chromium.launch();
  const page = await browser.newPage();
  await page.goto(base + '/');

  // --- 1. aggregation keeps per-event identity ---
  await page.evaluate(() => window.__notifyCenter.emitFromScript([0]));
  await page.evaluate(() => window.__notifyCenter.emitFromScript([1]));
  await page.waitForFunction(() => document.querySelector('[data-event-id="e2"]'));
  assert.equal(await page.locator('.group[data-group-id]').count(), 1, 'e1/e2 aggregate into one group');
  assert.match(
    await page.locator('.member[data-event-id="e1"] .source').first().innerText(),
    /事件 e1/, 'each member shows its own source identity'
  );

  // --- 2. clear then undo restores the captured members ---
  await page.locator('[data-clear-group]').first().click();
  await page.waitForFunction(() => document.querySelector('[data-restore-clear]'));
  assert.equal(await page.locator('.group[data-group-id] .member').count(), 0, 'cleared members leave the group');
  await page.locator('[data-restore-clear]').first().click();
  await page.waitForFunction(() => document.querySelector('[data-event-id="e1"]'));
  assert.ok(await page.locator('[data-event-id="e1"]').first().isVisible(), 'undo restored e1');

  // --- 3. toast close does not read the persistent notification ---
  const toast = page.locator('[data-toast-id="e1"]');
  assert.ok(await toast.isVisible(), 'e1 has a transient toast surface');
  await page.locator('[data-toast-close="e1"]').click();
  await page.waitForFunction(() => !document.querySelector('[data-toast-id="e1"]'));
  const status = await page.locator('[data-event-id="e1"] .meta strong').innerText();
  assert.doesNotMatch(status, /已读/, 'closing the toast did not read the persistent notification');
  await page.locator('[data-read-member="e1"]').click();
  await page.waitForFunction(() =>
    document.querySelector('[data-event-id="e1"] .meta strong').textContent.includes('已读'));
  assert.match(await page.locator('[data-event-id="e1"] .meta strong').innerText(), /已读/, 'explicit read applies');

  // --- 4. clock jump: history retained, action blocked ---
  await page.fill('#advance-ms', '600000');
  await page.click('#advance');
  await page.waitForFunction(() => document.querySelector('.history-item[data-history]'));
  assert.match(await page.locator('.history-item').first().innerText(), /已过期/, 'expired member retained as history');

  // --- 5. lost confirmation: retry returns original receipt, executes once ---
  await page.click('#reset');
  await page.waitForFunction(() => !document.querySelector('.group[data-group-id]') &&
    !document.querySelector('.history-item'));
  await page.evaluate(() => window.__notifyCenter.emitFromScript([4])); // e5
  await page.waitForFunction(() => document.querySelector('[data-action-member="e5"]'));
  const version = Number(await page.locator('[data-action-member="e5"]').getAttribute('data-version'));
  const res = await page.evaluate(async (v) => {
    const n = window.__notifyCenter;
    await n.performAction('e5', v, {actionId: 'ui-a1', simulateLostReply: true});
    return n.performAction('e5', v, {actionId: 'ui-a1'});
  }, version);
  assert.equal(res.replay, true, 'retry returned the original receipt');
  await page.waitForFunction(() => document.querySelector('[data-receipt="e5"]'));
  const counts = await page.locator('#action-counts').innerText();
  const cells = counts.split('\n').find(l => l.includes('ui-a1'));
  assert.match(cells, /1\s+1\s+0/, 'counts show one execution and one replay');

  await browser.close();
  server.kill();
  console.log('BROWSER_DEMO_OK');
}

function waitFor(fn, timeout = 15000) {
  const start = Date.now();
  return new Promise((resolve, reject) => {
    (async function tick() {
      try { if (await fn()) return resolve(); } catch {}
      if (Date.now() - start > timeout) return reject(new Error('timeout waiting for server'));
      setTimeout(tick, 250);
    })();
  });
}

main().catch(err => { console.error(err); process.exit(1); });
