// test/checks.mjs — required application checks for the firmware hex trainer.
//
// The task runner (task_support/run-checks.mjs) imports this file and executes
// the three groups named in materials/cases.json: normal, counterexample,
// recovery. Every group drives the REAL implementation:
//   * a freshly built Go server (main package) over HTTP, including the
//     Go-persisted work.bin files on disk;
//   * the exact web/core.js state machine shipped to the browser (the same
//     nibble-transaction code app.js uses).
//
// To point the checks at an already running server, set HEXEDIT_BASE_URL
// (e.g. HEXEDIT_BASE_URL=http://127.0.0.1:18080 node task_support/run-checks.mjs).

import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import {
  EditorState,
  asciiGlyph,
  hex2,
} from '../web/core.js';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const PORT = Number(process.env.HEXEDIT_TEST_PORT || 18080);
const BASE = process.env.HEXEDIT_BASE_URL || `http://127.0.0.1:${PORT}`;
const RUN_EXTERNAL = Boolean(process.env.HEXEDIT_BASE_URL);

let serverProc = null;
let serverLog = '';
let workDir = null;
let health = null;
let startPromise = null;

function logLine(line) {
  serverLog += line + '\n';
}

async function waitForHealth(timeoutMs = 45000) {
  const deadline = Date.now() + timeoutMs;
  let lastErr = '';
  while (Date.now() < deadline) {
    try {
      const res = await fetch(`${BASE}/api/health`);
      if (res.ok) return await res.json();
      lastErr = `health HTTP ${res.status}`;
    } catch (err) {
      lastErr = String(err?.message || err);
    }
    await new Promise((r) => setTimeout(r, 200));
  }
  throw new Error(`Go server did not become healthy at ${BASE}: ${lastErr}\n--- server log ---\n${serverLog}`);
}

async function ensureServer() {
  if (RUN_EXTERNAL) {
    health = await waitForHealth();
    return health;
  }
  if (startPromise) return startPromise;
  startPromise = (async () => {
    workDir = fs.mkdtempSync(path.join(os.tmpdir(), 'hexedit-check-'));
    const cacheDir = path.join(os.tmpdir(), 'hexedit-check-gocache');
    const exeName = process.platform === 'win32' ? 'hexedit.exe' : 'hexedit';
    const prebuilt = process.env.HEXEDIT_SERVER_BIN
      || path.join(ROOT, 'bin', exeName);
    let binPath = prebuilt;
    if (!fs.existsSync(prebuilt)) {
      binPath = path.join(workDir, exeName);
      const build = spawnSync('go', ['build', '-o', binPath, '.'], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 170000,
        env: {
          ...process.env,
          GOCACHE: process.env.GOCACHE || cacheDir,
          GOTMPDIR: process.env.GOTMPDIR || os.tmpdir(),
          GOPATH: process.env.GOPATH || path.join(os.tmpdir(), 'hexedit-check-gopath'),
          GOTELEMETRY: 'off',
        },
      });
      if (build.status !== 0) {
        throw new Error(`go build failed (status=${build.status}):\n${build.stdout || ''}\n${build.stderr || ''}`);
      }
    }

    const dataDir = path.join(workDir || os.tmpdir(), 'data');
    serverProc = spawn(binPath, [], {
      cwd: ROOT,
      env: {
        ...process.env,
        HEXEDIT_ADDR: `127.0.0.1:${PORT}`,
        HEXEDIT_DATA_DIR: dataDir,
        GOTELEMETRY: 'off',
      },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    serverProc.stdout.on('data', (d) => logLine(d.toString().trimEnd()));
    serverProc.stderr.on('data', (d) => logLine(d.toString().trimEnd()));
    serverProc.on('error', (err) => logLine(`[server spawn error] ${err.message}`));
    serverProc.on('exit', (code, signal) => logLine(`[server exited code=${code} signal=${signal}]`));

    process.on('exit', () => {
      try { serverProc?.kill('SIGKILL'); } catch { /* ignore */ }
    });

    health = await waitForHealth();
    if (health.maxFileSize !== 16 * 1024 * 1024) {
      throw new Error(`health maxFileSize unexpected: ${JSON.stringify(health)}`);
    }
    return health;
  })();
  return startPromise;
}

async function stopServer() {
  if (RUN_EXTERNAL || !serverProc) return;
  const proc = serverProc;
  serverProc = null;
  await new Promise((resolve) => {
    const timer = setTimeout(() => {
      try { proc.kill('SIGKILL'); } catch { /* ignore */ }
      resolve();
    }, 2000);
    proc.on('exit', () => { clearTimeout(timer); resolve(); });
    try { proc.kill('SIGTERM'); } catch { /* ignore */ }
  });
  try { fs.rmSync(workDir, { recursive: true, force: true }); } catch { /* ignore */ }
}

async function api(method, urlPath, body) {
  const options = { method };
  if (body !== undefined) {
    options.headers = { 'Content-Type': 'application/json' };
    options.body = JSON.stringify(body);
  }
  const res = await fetch(`${BASE}${urlPath}`, options);
  const text = await res.text();
  let json = null;
  try { json = text ? JSON.parse(text) : null; } catch { /* non-JSON */ }
  return { status: res.status, json, text, headers: res.headers };
}

async function uploadHex(name, hexString) {
  const bytes = Buffer.from(hexString, 'hex');
  const res = await fetch(`${BASE}/api/sessions?name=${encodeURIComponent(name)}`, {
    method: 'POST',
    body: bytes,
  });
  const json = await res.json();
  if (!res.ok) throw new Error(`upload ${name} failed: ${res.status} ${JSON.stringify(json)}`);
  return json;
}

function workBinPath(session) {
  return path.join(health.dataDir, 'sessions', session.id, 'work.bin');
}

function readWorkHex(session) {
  return fs.readFileSync(workBinPath(session)).toString('hex');
}

async function rowBytes(session, start, count) {
  const res = await api('GET', `/api/sessions/${session.id}/rows?start=${start}&count=${count}`);
  if (res.status !== 200) throw new Error(`rows failed: ${res.status} ${res.text}`);
  return res.json;
}

// ---------------------------------------------------------------------------
// Group 1 — normal: "12", hex:A then move:right then save.
// The lone first nibble is only a cancelled preview; the saved copy stays 12.
// ---------------------------------------------------------------------------
const normalGroup = {
  name: 'normal',
  async run(c) {
    await ensureServer();

    // The page itself must be served by Go with its two view scripts.
    const page = await api('GET', '/');
    c.equal(page.status, 200, 'GET / serves the training page');
    c.ok(page.text.includes('固件二进制编辑训练台'), 'page title present');
    c.ok(page.text.includes('app.js') && page.text.includes('styles.css'), 'page references app.js and styles.css');
    const coreAsset = await api('GET', '/core.js');
    c.equal(coreAsset.status, 200, 'core.js asset served');
    c.ok((coreAsset.headers.get('content-type') || '').includes('javascript'), 'core.js served as JavaScript MIME');

    // Real Go session from the abstract input bytes "12" (one byte 0x12).
    const session = await uploadHex('normal-case.bin', '12');
    c.equal(session.size, 1, 'normal session size is 1 byte');
    c.ok(fs.existsSync(workBinPath(session)), 'Go created sessions/<id>/work.bin working copy');
    c.equal(readWorkHex(session), '12', 'Go saved working copy starts as 12');

    // Drive the SAME core state machine the browser uses.
    const st = new EditorState(session.size);
    st.setMode('overwrite');
    st.pointerDown(0); // caret on the only byte
    const first = st.pressHexDigit(0xA);
    c.equal(first.type, 'preview', 'first hex digit yields a preview descriptor');
    c.ok(st.pending !== null, 'unfinished nibble state exists after first digit');
    c.equal(st.pending.high, 0xA, 'preview carries high nibble A');
    c.equal(st.pending.offset, 0, 'preview is anchored at caret offset 0');

    // The preview must not have created any server operation or changed bytes.
    const depthBeforeMove = await api('GET', `/api/sessions/${session.id}/undo`);
    c.equal(depthBeforeMove.json.depth, 0, 'preview is not an undoable operation');
    const rowsWhilePreview = await rowBytes(session, 0, 1);
    c.equal(rowsWhilePreview.rows[0].bytes, [0x12], 'server rows still show committed byte 12 during preview');
    c.equal(readWorkHex(session), '12', 'work.bin unchanged while nibble preview is pending');

    // move:right cancels the unfinished nibble (no zero fill, no commit).
    st.moveBy(1);
    c.equal(st.pending, null, 'moving cursor cancels pending nibble');
    c.equal(st.focus, 1, 'caret moved right to EOF offset 1');
    c.equal(readWorkHex(session), '12', 'save after cancel still contains 12');

    // Switching mode must also cancel a pending nibble (spec requirement).
    st.pointerDown(0);
    st.pressHexDigit(0x5);
    c.ok(st.pending !== null, 'second preview armed for mode-switch test');
    st.setMode('insert');
    c.equal(st.pending, null, 'switching mode cancels pending nibble');
    c.equal(readWorkHex(session), '12', 'mode switch did not commit a nibble');

    // The bundled demo sample contains the required special bytes and an
    // incomplete final row, and the ASCII dot mapping is derivable from the
    // same paged rows the two views render.
    const sample = await api('POST', '/api/sessions/sample', { kind: 'firmware' });
    c.equal(sample.status, 201, 'firmware sample session created');
    const sampleSession = sample.json;
    c.equal(sampleSession.size, 20, 'demo sample is 20 bytes');
    const sampleRows = await rowBytes(sampleSession, 0, 2);
    c.equal(sampleRows.totalRows, 2, 'sample has exactly two rows (last incomplete)');
    c.equal(sampleRows.rows[0].bytes.slice(0, 4), [0x00, 0x7f, 0x80, 0xff],
      'sample row0 contains 00 7F 80 FF');
    c.equal(sampleRows.rows[1].bytes.length, 4, 'final row has only 4 bytes (incomplete row)');
    c.equal(sampleRows.rows[1].bytes, [0x30, 0x2e, 0x30, 0x0a], 'final row is "0.0\\n"');
    c.equal(asciiGlyph(0x00), '.', 'NUL renders as dot');
    c.equal(asciiGlyph(0x7f), '.', 'DEL 7F renders as dot');
    c.equal(asciiGlyph(0x80), '.', 'high byte 80 renders as dot');
    c.equal(asciiGlyph(0xff), '.', 'high byte FF renders as dot');
    // Every dot cell still maps to its original offset via the row bytes.
    const firstRow = sampleRows.rows[0].bytes;
    [0, 1, 2, 3].forEach((off) => {
      c.equal(asciiGlyph(firstRow[off]), '.', `offset ${off} special byte shows dot`);
      c.ok(firstRow[off] === [0x00, 0x7f, 0x80, 0xff][off], `dot at offset ${off} still locates original byte`);
    });
    c.equal(hex2(firstRow[0]), '00', 'hex derivation for 00');
  },
};

// ---------------------------------------------------------------------------
// Group 2 — counterexample: bytes "12", caret 1, overwrite, keys A B.
// Result 12AB; one undo restores 12. The two nibbles are ONE byte operation.
// ---------------------------------------------------------------------------
const counterexampleGroup = {
  name: 'counterexample',
  async run(c) {
    await ensureServer();
    const session = await uploadHex('counterexample.bin', '12');

    // Browser core: caret at index 1 (EOF) in overwrite mode.
    const st = new EditorState(session.size);
    st.setMode('overwrite');
    st.moveTo(1);
    c.equal(st.focus, 1, 'caret initialized at 1 (EOF)');

    const keyA = st.pressHexDigit(0xA);
    c.equal(keyA.type, 'preview', 'first key A is preview only');
    c.ok(st.pending !== null && st.pending.high === 0xA, 'A shown as nibble preview');

    // While preview is pending, nothing is committed server-side.
    const midRows = await rowBytes(session, 0, 1);
    c.equal(midRows.rows[0].bytes, [0x12], 'no commit after first nibble');

    const keyB = st.pressHexDigit(0xB);
    c.equal(keyB.type, 'commit-byte', 'second key B completes one byte');
    c.equal(keyB.value, 0xAB, 'completed byte is AB');
    c.equal(keyB.offset, 1, 'byte committed at caret offset 1');
    c.equal(keyB.mode, 'overwrite', 'mode is overwrite');
    c.equal(keyB.grew, true, 'overwrite at EOF is treated as append');
    c.equal(keyB.selBefore, { start: 1, end: 1 }, 'selBefore is caret at 1');

    // Exactly one real server mutation for the complete two-nibble input.
    const commit = await api('POST', `/api/sessions/${session.id}/byte`, {
      offset: keyB.offset,
      value: keyB.value,
      mode: keyB.mode,
      selBefore: keyB.selBefore,
    });
    c.equal(commit.status, 200, 'byte commit API succeeds');
    c.equal(commit.json.size, 2, 'file grew to 2 bytes via EOF overwrite append');
    c.equal(commit.json.op.kind, 'byte', 'recorded as a single byte operation');
    c.equal(commit.json.op.appended, true, 'operation flagged as EOF append');
    c.equal(readWorkHex(session), '12ab', 'Go saved copy is 12AB after the complete input');

    const depth = await api('GET', `/api/sessions/${session.id}/undo`);
    c.equal(depth.json.depth, 1, 'the A+B sequence is exactly ONE undo step (not two)');

    // Both views read the same authoritative row data.
    const afterRows = await rowBytes(session, 0, 1);
    c.equal(afterRows.rows[0].bytes, [0x12, 0xab], 'hex/ASCII row data reflects 12AB');
    c.equal(asciiGlyph(0xab), '.', '0xAB is non-printable in ASCII view (dot)');

    // One undo restores the original bytes AND the pre-operation caret selection.
    const undo = await api('POST', `/api/sessions/${session.id}/undo`, {});
    c.equal(undo.status, 200, 'undo API succeeds');
    c.equal(undo.json.size, 1, 'size restored to 1');
    c.equal(undo.json.op.kind, 'byte', 'undone op is the single byte commit');
    c.equal(undo.json.op.selBefore, { start: 1, end: 1 }, 'undo restores pre-op selection {1,1}');
    c.equal(readWorkHex(session), '12', 'Go saved copy restored to 12 by one undo');

    // Applying the undo response to the browser state restores the caret too.
    st.applyUndoResponse(undo.json);
    c.equal(st.size, 1, 'browser state size restored');
    c.equal(st.selection(), { start: 1, end: 1 }, 'browser selection restored to caret 1');

    // A second undo has nothing to undo and must not change bytes.
    const undoAgain = await api('POST', `/api/sessions/${session.id}/undo`, {});
    c.equal(undoAgain.json.op, null, 'empty undo stack returns null op');
    c.equal(readWorkHex(session), '12', 'bytes still 12 after extra undo');
  },
};

// ---------------------------------------------------------------------------
// Group 3 — recovery: bytes 00112233, selection [1,3), delete.
// Result 0033, selection collapses to 1; undo restores four bytes and the
// original range selection. This group also shuts the server down.
// ---------------------------------------------------------------------------
const recoveryGroup = {
  name: 'recovery',
  async run(c) {
    await ensureServer();
    const session = await uploadHex('recovery.bin', '00112233');

    const st = new EditorState(4);
    st.restoreSelection({ start: 1, end: 3 });
    const plan = st.planDelete();
    c.ok(plan !== null, 'non-collapsed selection produces a delete plan');
    c.equal({ start: plan.start, end: plan.end }, { start: 1, end: 3 }, 'delete range is [1,3)');

    const del = await api('POST', `/api/sessions/${session.id}/delete`, {
      start: plan.start,
      end: plan.end,
      selBefore: plan.selBefore,
    });
    c.equal(del.status, 200, 'delete API succeeds');
    c.equal(del.json.size, 2, 'size after delete is 2');
    c.equal(del.json.op.selAfter, { start: 1, end: 1 }, 'selection collapses to deletion start 1');
    c.equal(readWorkHex(session), '0033', 'Go saved copy after delete is 0033');

    // Both synchronized views derive from the same rows payload.
    const rows = await rowBytes(session, 0, 1);
    c.equal(rows.rows[0].bytes, [0x00, 0x33], 'row bytes are 00 33 in both views');
    c.equal(rows.rows[0].bytes.map(asciiGlyph).join(''), '.3', 'ASCII view shows dot for 00 and 3 for 0x33');

    // Download endpoint serves exactly the saved working copy.
    const dl = await fetch(`${BASE}/api/sessions/${session.id}/download`);
    c.equal(dl.status, 200, 'download endpoint works');
    const dlBuf = Buffer.from(await dl.arrayBuffer());
    c.equal(dlBuf.toString('hex'), '0033', 'downloaded working copy matches work.bin');

    // Undo restores the four original bytes and the pre-delete range selection.
    const undo = await api('POST', `/api/sessions/${session.id}/undo`, {});
    c.equal(undo.status, 200, 'undo after delete succeeds');
    c.equal(undo.json.size, 4, 'size restored to 4');
    c.equal(undo.json.op.selBefore, { start: 1, end: 3 }, 'undo restores original selection [1,3)');
    c.equal(readWorkHex(session), '00112233', 'Go saved copy restored to 00112233');

    const restoredRows = await rowBytes(session, 0, 1);
    c.equal(restoredRows.rows[0].bytes, [0x00, 0x11, 0x22, 0x33], 'both views show restored bytes');
    c.equal(restoredRows.rows[0].bytes.map(asciiGlyph).join(''), '..\"3', 'ASCII dots/printable restored (22 is \")');

    st.applyUndoResponse(undo.json);
    c.equal(st.selection(), { start: 1, end: 3 }, 'browser selection restored to [1,3)');

    // 16 MiB scalability: the paged API returns one row without materializing
    // the whole file server-side per request, and the client virtualizes rows.
    const big = await api('POST', '/api/sessions/sample', { kind: 'large' });
    c.equal(big.status, 201, '16 MiB sample created');
    c.equal(big.json.size, 16 * 1024 * 1024, 'large sample is exactly 16 MiB');
    const last = await rowBytes(big.json, 1048575, 1);
    c.equal(last.totalRows, 1048576, '16 MiB / 16 bytes per row = 1,048,576 rows');
    c.equal(last.rows.length, 1, 'a one-row paged request returns exactly one row');
    c.equal(last.rows[0].bytes.length, 16, 'last row is full (16 MiB is row-aligned)');
    const firstPage = await rowBytes(big.json, 0, 32);
    c.equal(firstPage.rows.length, 32, 'visible window page is 32 rows, not all million rows');

    // Clean up the server this worker started.
    await stopServer();
  },
};

export const checks = [normalGroup, counterexampleGroup, recoveryGroup];
