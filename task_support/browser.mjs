// A real page assertion is the test result. Owned-browser cleanup is recorded separately.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { spawn } from 'node:child_process';
import { pathToFileURL } from 'node:url';

const html = process.argv[2];
const expected = process.argv[3] || 'PRODUCTION_BASELINE_OK';
assert(html && fs.existsSync(html), 'fixture missing');
const chrome = process.env.CHROME_BIN || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
assert(fs.existsSync(chrome), 'Set CHROME_BIN to an installed Chromium browser');
const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'component-cdp-'));
const child = spawn(chrome, [
  '--headless', '--no-sandbox', '--single-process', '--no-zygote', '--no-proxy-server',
  '--disable-gpu', '--disable-background-networking', '--disable-extensions', '--no-first-run',
  '--no-default-browser-check', '--allow-file-access-from-files', '--user-data-dir=' + profile,
  '--remote-debugging-pipe'
], { detached: process.platform !== 'win32', stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] });
let sequence = 0, buffer = '', stderr = '', exited = false;
let passed = false, observed = '', assertionCount = 0, testError = null;
const pending = new Map(), exceptions = [];
const cleanup = { close_requested: false, close_protocol_error: null, term_sent: false, kill_sent: false, completed: false };
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
child.stderr.on('data', data => { stderr += data; });
child.on('error', error => { testError ||= String(error.stack || error); });
child.on('exit', () => {
  exited = true;
  for (const item of pending.values()) item.reject(Error('Chrome exited: ' + child.exitCode + '/' + child.signalCode));
  pending.clear();
});
child.stdio[4].on('data', data => {
  buffer += data;
  let at;
  while ((at = buffer.indexOf('\0')) >= 0) {
    const raw = buffer.slice(0, at);
    buffer = buffer.slice(at + 1);
    if (!raw) continue;
    let message;
    try { message = JSON.parse(raw); } catch (error) {
      testError ||= 'Invalid CDP message: ' + error;
      for (const item of pending.values()) item.reject(error);
      pending.clear();
      continue;
    }
    if (message.id) {
      const item = pending.get(message.id);
      if (!item) continue;
      pending.delete(message.id);
      message.error ? item.reject(Error(JSON.stringify(message.error))) : item.resolve(message.result);
    } else if (message.method === 'Runtime.exceptionThrown') {
      exceptions.push(message.params);
    }
  }
});
function send(method, params = {}, sessionId) {
  return new Promise((resolve, reject) => {
    const id = ++sequence;
    const timer = setTimeout(() => { pending.delete(id); reject(Error('CDP timeout: ' + method)); }, 30000);
    pending.set(id, {
      resolve: result => { clearTimeout(timer); resolve(result); },
      reject: error => { clearTimeout(timer); reject(error); }
    });
    child.stdio[3].write(JSON.stringify({ id, method, params, ...(sessionId ? { sessionId } : {}) }) + '\0');
  });
}
async function waitExit(milliseconds) {
  const deadline = Date.now() + milliseconds;
  while (!exited && Date.now() < deadline) await sleep(100);
  return exited;
}
function signalOwned(signal) {
  try {
    if (process.platform === 'win32') child.kill(signal);
    else process.kill(-child.pid, signal);
  } catch (error) {
    if (error.code !== 'ESRCH') cleanup.signal_error = String(error);
  }
}
try {
  await send('Browser.getVersion');
  const { targetId } = await send('Target.createTarget', { url: 'about:blank' });
  const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
  await send('Runtime.enable', {}, sessionId);
  await send('Page.enable', {}, sessionId);
  await send('Page.navigate', { url: pathToFileURL(path.resolve(html)).href }, sessionId);
  for (let i = 0; i < 300; i++) {
    const result = await send('Runtime.evaluate', {
      expression: 'document.querySelector("#result")?.textContent || "PENDING"', returnByValue: true
    }, sessionId);
    assert(!result.exceptionDetails, 'CDP evaluation failed: ' + JSON.stringify(result.exceptionDetails));
    observed = result.result?.value || '';
    assert.equal(exceptions.length, 0, 'Page exception: ' + JSON.stringify(exceptions));
    if (observed && observed !== 'PENDING') break;
    await sleep(100);
  }
  assert(observed.startsWith(expected + ':'), 'Page assertion result: ' + observed);
  const suffix = observed.slice(expected.length + 1);
  assert(/^\d+$/.test(suffix), 'Missing numeric assertion count');
  assertionCount = Number(suffix);
  assert(assertionCount > 0, 'No page assertions were executed');
  if (expected === 'TARGET_CASES_OK') assert(assertionCount >= 8, 'Target requires at least eight assertions');
  assert.equal(exceptions.length, 0, 'Page exception');
  assert.equal(testError, null, 'Browser/CDP startup error: ' + testError);
  passed = true;
} catch (error) {
  testError = String(error.stack || error);
} finally {
  // Browser.close is cleanup, not a rewrite of the page assertion result.
  if (!exited) {
    cleanup.close_requested = true;
    try {
      await Promise.race([send('Browser.close'), sleep(2000).then(() => { throw Error('close response timeout'); })]);
    } catch (error) { cleanup.close_protocol_error = String(error); }
    await waitExit(2000);
  }
  if (!exited) { cleanup.term_sent = true; signalOwned('SIGTERM'); await waitExit(5000); }
  if (!exited) { cleanup.kill_sent = true; signalOwned('SIGKILL'); await waitExit(5000); }
  cleanup.completed = exited;
  for (const item of pending.values()) item.reject(Error('Owned browser cleanup completed'));
  pending.clear();
  fs.writeFileSync('task_support/browser-last.stderr', stderr);
  const receipt = {
    scope: 'Exit 0 means real page assertions passed and owned browser cleanup completed; it does not mean Chrome exited 0.',
    expected, observed, assertion_count: assertionCount, page_assertions_passed: passed, test_passed: passed && !testError && exceptions.length === 0 && cleanup.completed, test_error: testError,
    page_exceptions: exceptions, cleanup,
    browser: { exit_code: child.exitCode, signal: child.signalCode },
    stderr_file: 'task_support/browser-last.stderr',
    stderr_sha256: crypto.createHash('sha256').update(stderr).digest('hex'),
    allocator_stderr: stderr.split('\n').filter(line => /allocator|watchdog/i.test(line))
  };
  fs.writeFileSync('task_support/browser-last.json', JSON.stringify(receipt, null, 2) + '\n');
  try { fs.rmSync(profile, { recursive: true, force: true }); } catch (error) { console.error('Temporary profile cleanup: ' + error); }
}
if (!passed || testError || exceptions.length || !cleanup.completed) {
  console.error(testError || 'Owned browser did not terminate');
  process.exitCode = 1;
} else {
  console.log(observed);
  console.log('BROWSER_CLEANUP_RECORDED:exit=' + child.exitCode + ',signal=' + child.signalCode);
}
