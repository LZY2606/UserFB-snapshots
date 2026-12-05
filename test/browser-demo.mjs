// test/browser-demo.mjs — real-browser demonstration for the firmware hex
// trainer. It drives the actual page in Chromium/Chrome against the real Go
// server and exercises the exact interactions from materials/cases.json:
//
//   normal        : load the 20-byte sample, click an ASCII dot, type one
//                   hex digit (preview only), move cursor -> preview cancelled,
//                   no byte committed.
//   counterexample: open the abstract "12" copy, caret at EOF, type A then B
//                   -> one 0xAB append (12AB); one Ctrl+Z restores 12.
//   recovery      : open 00112233, Shift+click to select [1,3), delete ->
//                   0033 collapsed at 1; undo restores 00112233 + selection.
//   scale         : load the 16 MiB sample and assert only a window of rows
//                   is in the DOM, then scroll to the final row.
//
// Prerequisites (only needed for this optional browser demo; the required
// `node task_support/run-checks.mjs` uses the Go API + shared core instead):
//   npm i -D playwright
//   npx playwright install chromium
//   node test/browser-demo.mjs
//
// Environment:
//   HEXEDIT_BASE_URL=http://127.0.0.1:18080  reuse an already running server
//   CHROME_PATH=/path/to/Chrome               use a system Chrome instead of
//                                             the Playwright bundled browser
//   HEADLESS=0                                show the browser window

import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const BASE = process.env.HEXEDIT_BASE_URL || 'http://127.0.0.1:18080';
const ART_DIR = path.join(ROOT, '.demo-artifacts');
fs.mkdirSync(ART_DIR, { recursive: true });

function fail(msg) {
  console.error('BROWSER_DEMO_FAIL: ' + msg);
  process.exitCode = 1;
}
function ok(msg) {
  console.log('  ✓ ' + msg);
}

let playwright;
try {
  playwright = await import('playwright');
} catch {
  try {
    playwright = await import('playwright-core');
  } catch {
    console.error('未找到 playwright。请先运行: npm i -D playwright && npx playwright install chromium');
    process.exit(2);
  }
}

// ---- Server lifecycle (only when HEXEDIT_BASE_URL is not provided) --------
let serverProc = null;
let buildDir = null;
if (!process.env.HEXEDIT_BASE_URL) {
  buildDir = fs.mkdtempSync(path.join(os.tmpdir(), 'hexedit-demo-'));
  const bin = path.join(buildDir, process.platform === 'win32' ? 'hexedit.exe' : 'hexedit');
  const build = spawnSync('go', ['build', '-o', bin, '.'], {
    cwd: ROOT, encoding: 'utf8', timeout: 170000,
    env: { ...process.env, GOCACHE: process.env.GOCACHE || path.join(os.tmpdir(), 'hexedit-check-gocache') },
  });
  if (build.status !== 0) {
    console.error('go build failed:\n' + build.stdout + build.stderr);
    process.exit(2);
  }
  serverProc = spawn(bin, [], {
    cwd: ROOT,
    env: { ...process.env, HEXEDIT_ADDR: '127.0.0.1:18080', HEXEDIT_DATA_DIR: path.join(buildDir, 'data') },
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  serverProc.stderr.on('data', () => {});
  for (let i = 0; i < 200; i++) {
    try {
      const r = await fetch(BASE + '/api/health');
      if (r.ok) break;
    } catch { /* wait */ }
    await new Promise((r) => setTimeout(r, 200));
  }
}

const browser = await playwright.chromium.launch({
  headless: process.env.HEADLESS !== '0',
  executablePath: process.env.CHROME_PATH || undefined,
  args: ['--no-sandbox', '--disable-dev-shm-usage'],
});
const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
const pageErrors = [];
page.on('pageerror', (e) => pageErrors.push('pageerror: ' + e.message));
page.on('console', (m) => { if (m.type() === 'error') pageErrors.push('console.error: ' + m.text()); });

const byteCalls = [];
page.on('request', (req) => {
  const u = req.url();
  if (req.method() === 'POST' && u.includes('/byte')) {
    byteCalls.push({ url: u, body: req.postDataJSON() });
  }
});

async function downloadHex(sessionId) {
  const res = await fetch(`${BASE}/api/sessions/${sessionId}/download`);
  if (!res.ok) throw new Error('download HTTP ' + res.status);
  return Buffer.from(await res.arrayBuffer()).toString('hex');
}

try {
  await page.goto(BASE + '/', { waitUntil: 'networkidle' });

  // ===== 1. Sample: 00 7F 80 FF + incomplete last row + dot clicking =====
  console.log('\n[1] 载入演示样本并检查双视图');
  await page.click('#btn-sample');
  await page.waitForFunction(() => window.__HEX_TRAINER__?.session?.size === 20, null, { timeout: 10000 });
  await page.waitForSelector('#hex-rows .hex-row', { timeout: 10000 });

  const sampleView = await page.evaluate(() => {
    const hexRow0 = document.querySelector('#hex-rows .hex-row[data-row="0"]');
    const asciiRow0 = document.querySelector('#ascii-rows .ascii-row[data-row="0"]');
    const asciiRow1 = document.querySelector('#ascii-rows .ascii-row[data-row="1"]');
    return {
      hex0: hexRow0?.textContent.replace(/\s+/g, ' ').trim(),
      ascii0: asciiRow0?.textContent.replace(/\s+/g, ''),
      ascii1: asciiRow1?.textContent.replace(/\s+/g, ''),
      hexDom: window.__HEX_TRAINER__.hexRowDomCount(),
      asciiDom: window.__HEX_TRAINER__.asciiRowDomCount(),
    };
  });
  if (!sampleView.hex0.includes('00') || !sampleView.hex0.includes('7F') || !sampleView.hex0.includes('80') || !sampleView.hex0.includes('FF')) {
    fail('hex row0 missing special bytes: ' + sampleView.hex0);
  } else ok('Hex 首行包含 00 7F 80 FF');
  if (!sampleView.ascii0.includes('....FIRMWARE-V1.')) fail('ASCII row0 = ' + sampleView.ascii0);
  else ok('ASCII 首行显示 `....FIRMWARE-V1.`（四个不可打印字节为点）');
  if (sampleView.ascii1 !== '0.0.') fail('ASCII 末行 = ' + sampleView.ascii1 + '，期望 0.0.');
  else ok('不完整末行（4 字节）显示 `0.0.`');
  await page.screenshot({ path: path.join(ART_DIR, '01-sample-dual-views.png') });

  // Click the dot for offset 0 in the ASCII pane -> locates original byte.
  await page.click('#ascii-rows .char-cell[data-offset="0"].nonprint');
  const dotFocus = await page.evaluate(() => window.__HEX_TRAINER__.state.focus);
  if (dotFocus !== 0) fail('clicking ASCII dot did not locate offset 0, got ' + dotFocus);
  else ok('点击 ASCII 中的点定位到原字节偏移 0');

  // ===== 2. normal case: first nibble preview then move cancels =====
  console.log('\n[2] normal：首个十六进制数字仅预览，移动光标取消');
  await page.click('#hex-rows .byte-cell[data-offset="0"]');
  await page.keyboard.press('a');
  const preview = await page.evaluate(() => ({
    pending: window.__HEX_TRAINER__.state.pending,
    previewText: document.querySelector('#hex-rows .nib.preview')?.textContent,
    status: document.getElementById('pending-text').textContent,
  }));
  if (!preview.pending || preview.pending.high !== 0xA) fail('pending nibble not set: ' + JSON.stringify(preview.pending));
  else ok('输入 A 后仅产生半字节预览状态');
  if (preview.previewText !== 'A') fail('preview nibble DOM text = ' + preview.previewText);
  else ok('DOM 中预览半字节显示为 A（带 preview 样式）');
  if (byteCalls.length !== 0) fail('first nibble triggered a /byte call: ' + byteCalls.length);
  else ok('第一个数字没有提交任何字节（无 /byte 请求）');

  await page.keyboard.press('ArrowRight');
  const afterMove = await page.evaluate(() => ({
    pending: window.__HEX_TRAINER__.state.pending,
    focus: window.__HEX_TRAINER__.state.focus,
  }));
  if (afterMove.pending !== null) fail('pending not cancelled by cursor move');
  else ok('移动光标取消未完成半字节（不补零）');
  if (byteCalls.length !== 0) fail('cancel produced a byte commit');
  else ok('取消后服务端仍无字节提交');

  // View-layout switch also cancels a pending nibble.
  await page.click('#hex-rows .byte-cell[data-offset="0"]');
  await page.keyboard.press('5');
  await page.click('#layout-ascii');
  const afterLayout = await page.evaluate(() => window.__HEX_TRAINER__.state.pending);
  if (afterLayout !== null) fail('switching view layout did not cancel pending');
  else ok('切换到仅 ASCII 视图同样取消半字节预览');
  await page.click('#layout-dual');

  // ===== 3. counterexample: "12", caret EOF, A B -> 12AB, one undo =====
  console.log('\n[3] counterexample：A+B 一次提交 12AB，一次撤销还原 12');
  await page.setInputFiles('#file-input', { name: 'case12.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('12', 'hex') });
  await page.waitForFunction(() => window.__HEX_TRAINER__?.session?.size === 1, null, { timeout: 10000 });
  byteCalls.length = 0;
  // Caret at EOF = the tail cell with data-offset=1.
  await page.click('#hex-rows .byte-cell[data-offset="1"].row-tail');
  await page.keyboard.type('ab');
  await page.waitForFunction(() => window.__HEX_TRAINER__?.state?.size === 2, null, { timeout: 10000 });
  await page.waitForTimeout(300); // let row refetch settle
  const abCell = await page.evaluate(() => document.querySelector('#hex-rows .byte-cell[data-offset="1"]')?.textContent);
  if (abCell !== 'AB') fail('EOF cell after AB = ' + JSON.stringify(abCell));
  else ok('覆盖模式末尾完整字节输入追加为 AB，单元格显示 AB');
  if (byteCalls.length !== 1 || byteCalls[0].body.value !== 0xAB || byteCalls[0].body.offset !== 1) {
    fail('expected exactly one /byte(off=1,val=0xAB), got ' + JSON.stringify(byteCalls));
  } else ok('两次按键只产生一个完整字节提交（undo 粒度为一次）');
  const savedAb = await downloadHex(window.__HEX_TRAINER__.session.id);
  if (savedAb !== '12ab') fail('Go 保存副本 = ' + savedAb + '，期望 12ab');
  else ok('Go work.bin / 下载内容一致为 12AB');
  await page.screenshot({ path: path.join(ART_DIR, '02-counterexample-12AB.png') });

  await page.keyboard.press('Control+z');
  await page.waitForFunction(() => window.__HEX_TRAINER__?.state?.size === 1, null, { timeout: 10000 });
  await page.waitForTimeout(300);
  const undoSel = await page.evaluate(() => ({
    sel: window.__HEX_TRAINER__.state.selection(),
    depth: window.__HEX_TRAINER__.state.undoDepth,
  }));
  if (undoSel.sel.start !== 1 || undoSel.sel.end !== 1) fail('undo selection = ' + JSON.stringify(undoSel.sel));
  else ok('一次撤销后选区恢复为操作前 {1,1}');
  const saved12 = await downloadHex(window.__HEX_TRAINER__.session.id);
  if (saved12 !== '12') fail('undo 后保存副本 = ' + saved12);
  else ok('一次撤销还原 Go 保存字节 12');

  // ===== 4. recovery: 00112233 select [1,3) delete then undo =====
  console.log('\n[4] recovery：区间删除 00112233 -> 0033 折叠@1；撤销恢复选区');
  await page.setInputFiles('#file-input', { name: 'recovery.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('00112233', 'hex') });
  await page.waitForFunction(() => window.__HEX_TRAINER__?.session?.size === 4, null, { timeout: 10000 });
  await page.click('#hex-rows .byte-cell[data-offset="1"]');
  await page.click('#hex-rows .byte-cell[data-offset="3"]', { modifiers: ['Shift'] });
  const rangeSel = await page.evaluate(() => window.__HEX_TRAINER__.state.selection());
  if (rangeSel.start !== 1 || rangeSel.end !== 3) fail('shift selection = ' + JSON.stringify(rangeSel));
  else ok('Shift+点击形成区间选区 [1,3)');
  await page.click('#btn-delete');
  await page.waitForFunction(() => window.__HEX_TRAINER__?.state?.size === 2, null, { timeout: 10000 });
  await page.waitForTimeout(300);
  const afterDelete = await page.evaluate(() => ({
    sel: window.__HEX_TRAINER__.state.selection(),
    hex0: document.querySelector('#hex-rows .hex-row[data-row="0"]')?.textContent.replace(/\s+/g, ''),
    ascii0: document.querySelector('#ascii-rows .ascii-row[data-row="0"]')?.textContent.replace(/\s+/g, ''),
  }));
  if (afterDelete.sel.start !== 1 || afterDelete.sel.end !== 1) fail('post-delete selection = ' + JSON.stringify(afterDelete.sel));
  else ok('区间删除后选区折叠到被删起点 1');
  if (!afterDelete.hex0.startsWith('0033')) fail('hex after delete = ' + afterDelete.hex0);
  else ok('Hex 视图变为 00 33');
  if (afterDelete.ascii0 !== '.3') fail('ASCII after delete = ' + afterDelete.ascii0);
  else ok('ASCII 视图同步为 `.3`');
  const savedDel = await downloadHex(window.__HEX_TRAINER__.session.id);
  if (savedDel !== '0033') fail('saved after delete = ' + savedDel);
  else ok('两视图与 Go 保存字节一致：0033');
  await page.screenshot({ path: path.join(ART_DIR, '03-recovery-0033.png') });

  await page.click('#btn-undo');
  await page.waitForFunction(() => window.__HEX_TRAINER__?.state?.size === 4, null, { timeout: 10000 });
  await page.waitForTimeout(300);
  const afterUndo = await page.evaluate(() => window.__HEX_TRAINER__.state.selection());
  if (afterUndo.start !== 1 || afterUndo.end !== 3) fail('undo restored selection = ' + JSON.stringify(afterUndo));
  else ok('撤销恢复四字节与原选区 [1,3)');
  const savedRec = await downloadHex(window.__HEX_TRAINER__.session.id);
  if (savedRec !== '00112233') fail('saved after recovery undo = ' + savedRec);
  else ok('撤销后 Go 保存字节恢复 00112233');
  await page.screenshot({ path: path.join(ART_DIR, '04-recovery-undone.png') });

  // ===== 5. 16 MiB virtualization =====
  console.log('\n[5] 16 MiB 文件虚拟滚动');
  await page.click('#btn-large');
  await page.waitForFunction(() => window.__HEX_TRAINER__?.session?.size === 16 * 1024 * 1024, null, { timeout: 30000 });
  await page.waitForSelector('#hex-rows .hex-row', { timeout: 15000 });
  await page.waitForTimeout(500);
  const domStats = await page.evaluate(() => ({
    hexRows: window.__HEX_TRAINER__.hexRowDomCount(),
    asciiRows: window.__HEX_TRAINER__.asciiRowDomCount(),
    spacerH: document.getElementById('hex-spacer').style.height,
  }));
  if (domStats.hexRows > 80 || domStats.asciiRows > 80) fail('DOM rows too many: ' + JSON.stringify(domStats));
  else ok(`16 MiB 下 DOM 中仅 ${domStats.hexRows} 个 Hex 行 / ${domStats.asciiRows} 个 ASCII 行（未生成百万行）`);
  await page.evaluate(() => {
    const s = document.getElementById('hex-scroll');
    s.scrollTop = s.scrollHeight;
    s.dispatchEvent(new Event('scroll'));
  });
  await page.waitForTimeout(600);
  const lastRow = await page.evaluate(() => {
    const r = document.querySelector('#hex-rows .hex-row[data-row="1048576"]') ||
      document.querySelector('#hex-rows .hex-row:last-child');
    return r ? r.getAttribute('data-row') : null;
  });
  if (!lastRow || Number(lastRow) < 1048570) fail('scrolling to bottom did not render final row, got ' + lastRow);
  else ok('滚动到底部渲染末行（row ' + lastRow + '）');
  await page.screenshot({ path: path.join(ART_DIR, '05-large-16mib-bottom.png') });

  if (pageErrors.length) {
    fail('browser console/page errors:\n  ' + pageErrors.join('\n  '));
  } else {
    ok('浏览器无页面脚本错误');
  }
  console.log('\n截图已保存到 ' + ART_DIR);
  console.log(process.exitCode ? 'BROWSER_DEMO_HAS_FAILURES' : 'BROWSER_DEMO_OK');
} finally {
  await browser.close().catch(() => {});
  if (serverProc) {
    serverProc.kill('SIGTERM');
    await new Promise((r) => setTimeout(r, 300));
    serverProc.kill('SIGKILL');
  }
}
