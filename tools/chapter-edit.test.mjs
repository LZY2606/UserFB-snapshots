import test from 'node:test';
import assert from 'node:assert/strict';
import { browser } from '../task_support/browser.mjs';
import { manual } from '../task_support/fixture.mjs';

/*
 * Chapter editing for Carrel.
 *
 * The four required groups run against the real single-file app in Chrome via
 * task_support/browser.mjs:
 *   partition      — split/split/merge/merge keeps every block exactly once
 *   origin-links   — same-named anchors in two files, fragment-only links and
 *                    a moved relative image all keep their original base
 *   commit-reopen  — invalid trailing ops and injected IDB failure roll the
 *                    whole batch back; the working copy survives reload and
 *                    old records resume from their spine progress
 *   reader-paths   — TOC jumps, in-body clicks, chapter turns and background
 *                    page counts all resolve through the current plan
 */

const INDEX_URL = new URL('../index.html', import.meta.url).href;
const EPUB_B64 = manual().toString('base64');
const A = 'OPS/text/a.xhtml';
const B = 'OPS/text/b.xhtml';
const key = (file, i) => `${file}::${i}`;
const j = JSON.stringify;

let b;
let bookId;

const E = expr => b.evaluate(expr);
const sleep = ms => new Promise(r => setTimeout(r, ms));

async function waitFor(expr, { timeout = 20000, interval = 80, label = expr.slice(0, 80) } = {}) {
  const t0 = Date.now();
  let last;
  for (;;) {
    try { last = await E(expr); } catch (e) { last = undefined; }
    if (last) return last;
    if (Date.now() - t0 > timeout) throw new Error(`waitFor timed out: ${label} (last=${JSON.stringify(last)})`);
    await sleep(interval);
  }
}

test.before(async () => {
  b = await browser();
  await b.open(INDEX_URL);
  const setup = await E(`(async () => {
    const bytes = Uint8Array.from(atob(${j(EPUB_B64)}), c => c.charCodeAt(0));
    await importFiles([new File([bytes], 'manual.epub', { type: 'application/epub+zip' })]);
    const rows = await DB.all();
    const rec = rows.find(x => x.title === 'Offline Manual');
    if (!rec) throw new Error('fixture import did not persist');
    await openBook(rec.id);
    await new Promise(r => setTimeout(r, 400));
    return {
      id: rec.id,
      plan: getChapterPlan(),
      planIndex: R.planIndex,
      frameBlocks: $('#page').contentDocument.querySelectorAll('[data-block-key]').length
    };
  })()`);
  bookId = setup.id;
  assert.equal(setup.plan.length, 2);
  assert.deepEqual(setup.plan.map(c => c.id), [A, B]);
  // Only the opening chapter (a.xhtml, four blocks) is in the visible frame.
  assert.equal(setup.frameBlocks, 4);
});

test.after(async () => {
  if (b) await b.close();
});

/* ── 1. partition: continuous splits then merges, every block once ─────────── */
test('partition', async () => {
  const initial = await E(`getChapterPlan()`);
  assert.deepEqual(initial.map(c => c.id), [A, B]);
  assert.deepEqual(initial[0].blocks, [key(A, 0), key(A, 1), key(A, 2), key(A, 3)]);
  assert.deepEqual(initial[1].blocks, [key(B, 0), key(B, 1), key(B, 2)]);

  // Split a.xhtml at block 2: blocks 2..3 move to the new chapter.
  let plan = await E(`(async () => await applyChapterEdits([
    { op: 'split', chapter: ${j(A)}, at: 2, newId: 'part-a2', title: 'Install extras' }
  ]))()`);
  assert.equal(plan.length, 3);
  assert.deepEqual(plan[0].blocks, [key(A, 0), key(A, 1)]);
  assert.deepEqual(plan[1], {
    id: 'part-a2', title: 'Install extras', blocks: [key(A, 2), key(A, 3)]
  });
  assert.equal(plan[2].id, B);

  // Split the new chapter once more at its block 1: the image block is alone.
  plan = await E(`(async () => await applyChapterEdits([
    { op: 'split', chapter: 'part-a2', at: 1, newId: 'part-a3', title: 'Diagram' }
  ]))()`);
  assert.deepEqual(plan.find(c => c.id === 'part-a2').blocks, [key(A, 2)]);
  assert.deepEqual(plan.find(c => c.id === 'part-a3').blocks, [key(A, 3)]);

  // Merge the two split pieces back (adjacent), then merge with the original.
  plan = await E(`(async () => await applyChapterEdits([
    { op: 'merge', left: 'part-a2', right: 'part-a3' }
  ]))()`);
  assert.deepEqual(plan.find(c => c.id === 'part-a2').blocks, [key(A, 2), key(A, 3)]);
  assert.ok(!plan.some(c => c.id === 'part-a3'));

  plan = await E(`(async () => await applyChapterEdits([
    { op: 'merge', left: ${j(A)}, right: 'part-a2' }
  ]))()`);

  // The layout is byte-for-byte the original plan, and the seven stable keys
  // each occur exactly once.
  assert.deepEqual(plan, initial);
  const allKeys = plan.flatMap(c => c.blocks);
  assert.equal(allKeys.length, 7);
  assert.equal(new Set(allKeys).size, 7);
  for (const k of allKeys) assert.match(k, /^OPS\/text\/[ab]\.xhtml::[0-9]+$/);

  // The organizer panel reflects the committed layout (rendered DOM state).
  const panel = await E(`(() => ({
    rows: document.querySelectorAll('#editorList .ed-row').length,
    chips: document.querySelectorAll('#editorList .ed-blocks li').length,
    status: document.querySelector('#editorStatus').textContent,
    current: document.querySelectorAll('#editorList .ed-row.current').length
  }))()`);
  assert.equal(panel.rows, 2);
  assert.equal(panel.chips, 7);
  assert.match(panel.status, /2 chapters · 7 blocks/);
  assert.equal(panel.current, 1);
});

/* ── 2. origin-links: file-relative identity survives merging and moving ──── */
test('origin-links', async () => {
  // Merge the two spine chapters; both files' #warn anchors now share a frame.
  let plan = await E(`(async () => await applyChapterEdits([
    { op: 'merge', left: ${j(A)}, right: ${j(B)} }
  ]))()`);
  assert.equal(plan.length, 1);
  assert.equal(plan[0].id, A, 'merge keeps the left chapter id');
  assert.equal(plan[0].title, 'Install', 'merge keeps the left title');
  assert.equal(plan[0].blocks.length, 7);

  await waitFor(`document.querySelector('#page').contentDocument
    .querySelectorAll('[data-block-key]').length === 7`, { label: 'merged frame blocks' });

  const frame = await E(`(() => {
    const d = $('#page').contentDocument;
    const aId = R.lastIdMap.get(${j(A + '#warn')});
    const bId = R.lastIdMap.get(${j(B + '#warn')});
    return {
      blocks: d.querySelectorAll('[data-block-key]').length,
      aWarnRendered: aId && d.getElementById(aId) ? aId : null,
      bWarnRendered: bId && d.getElementById(bId) ? bId : null,
      aText: aId && d.getElementById(aId) ? d.getElementById(aId).textContent : null,
      bText: bId && d.getElementById(bId) ? d.getElementById(bId).textContent : null,
      hasInstallText: d.body.textContent.includes('Installation warning'),
      hasOperateText: d.body.textContent.includes('Operation warning')
    };
  })()`);
  assert.equal(frame.blocks, 7);
  assert.ok(frame.aWarnRendered, 'a.xhtml#warn gets a collision-free rendered id');
  assert.ok(frame.bWarnRendered, 'b.xhtml#warn gets a collision-free rendered id');
  assert.notEqual(frame.aWarnRendered, frame.bWarnRendered);
  assert.equal(frame.aText, 'Installation warning');
  assert.equal(frame.bText, 'Operation warning');
  assert.ok(frame.hasInstallText && frame.hasOperateText);

  // Body click: a.xhtml's "Other warning" link is b.xhtml#warn — it must land
  // on b.xhtml's own warning, never on the merged-in a warning of the same name.
  await E(`(() => {
    const d = $('#page').contentDocument;
    const a = d.querySelector('[data-block-key="' + ${j(key(A, 2))} + '"] a[data-jump-file=${j(B)}][data-jump-frag="warn"]');
    if (!a) throw new Error('cross link not found');
    a.click();
  })()`);
  await waitFor(`R.currentBlockKey === ${j(key(B, 1))}`, { label: 'cross -> b warn block' });
  const cross = await E(`(() => {
    const d = $('#page').contentDocument;
    const rid = R.lastIdMap.get(${j(B + '#warn')});
    const el = rid && d.getElementById(rid);
    return {
      key: R.currentBlockKey,
      text: el ? el.textContent : null,
      notice: $('#readerNotice').classList.contains('on')
    };
  })()`);
  assert.equal(cross.key, key(B, 1));
  assert.equal(cross.text, 'Operation warning');
  assert.equal(cross.notice, false);

  // Fragment-only link (#warn inside a.xhtml) resolves against the block's own
  // file even though the chapters were merged. Scope to data-jump-file=A so the
  // sibling #cross link (which targets b.xhtml#warn) is not picked first.
  await E(`(() => {
    const d = $('#page').contentDocument;
    const a = d.querySelector('[data-block-key="' + ${j(key(A, 2))} + '"] a[data-jump-file=${j(A)}][data-jump-frag="warn"]');
    if (!a) throw new Error('fragment-only link not found');
    a.click();
  })()`);
  await waitFor(`R.currentBlockKey === ${j(key(A, 1))}`, { label: 'local -> a warn block' });
  const local = await E(`(() => {
    const d = $('#page').contentDocument;
    const rid = R.lastIdMap.get(${j(A + '#warn')});
    const el = rid && d.getElementById(rid);
    const link = d.querySelector('[data-block-key="' + ${j(key(A, 2))} + '"] a[data-jump-file=${j(A)}][data-jump-frag="warn"]');
    return { key: R.currentBlockKey, text: el ? el.textContent : null,
      jumpFile: link ? link.getAttribute('data-jump-file') : null };
  })()`);
  assert.equal(local.key, key(A, 1));
  assert.equal(local.text, 'Installation warning');
  assert.equal(local.jumpFile, A);

  // A fragment that does not exist in that original file must show a visible
  // notice and leave the reader on the current block — never jump to a
  // same-named id in another file.
  const missing = await E(`(() => {
    const d = $('#page').contentDocument;
    const beforeKey = R.currentBlockKey;
    const bad = d.createElement('a');
    bad.setAttribute('data-jump-file', ${j(A)});
    bad.setAttribute('data-jump-frag', 'does-not-exist');
    bad.textContent = 'bad target';
    d.getElementById('__flow').appendChild(bad);
    bad.click();
    return { beforeKey, notice: $('#readerNotice').textContent, noticeOn: $('#readerNotice').classList.contains('on') };
  })()`);
  await waitFor(`$('#readerNotice').classList.contains('on') && /找不到锚点/.test($('#readerNotice').textContent)`,
    { label: 'missing-target notice' });
  const missingAfter = await E(`(() => ({
    key: R.currentBlockKey,
    planIndex: R.planIndex,
    noticeOn: $('#readerNotice').classList.contains('on'),
    noticeText: $('#readerNotice').textContent
  }))()`);
  assert.equal(missingAfter.key, key(A, 1), 'reader stays on the previous block');
  assert.equal(missingAfter.planIndex, 0);
  assert.equal(missingAfter.noticeOn, true);
  assert.match(missingAfter.noticeText, /找不到锚点/);

  // Move the block holding ../img/x.svg (A::3) into a brand-new chapter. The
  // image must still be inlined from OPS/img/x.svg via the ORIGINAL base.
  plan = await E(`(async () => await applyChapterEdits([
    { op: 'split', chapter: ${j(A)}, at: 3, newId: 'moved-img', title: 'Moved diagram' }
  ]))()`);
  assert.deepEqual(plan.find(c => c.id === 'moved-img').blocks,
    [key(A, 3), key(B, 0), key(B, 1), key(B, 2)]);

  const img = await E(`(async () => {
    const ci = R.plan.findIndex(c => c.id === 'moved-img');
    await gotoPlan(ci, { blockKey: ${j(key(A, 3))} });
    const d = $('#page').contentDocument;
    const im = d.querySelector('img');
    let decoded = '';
    try { decoded = atob(im.src.split(',')[1]); } catch (_) {}
    return {
      srcPrefix: im ? im.src.slice(0, 22) : null,
      isDataSvg: !!im && im.src.startsWith('data:image/svg+xml;base64,'),
      marker: im && im.closest('[data-block-key]') && im.closest('[data-block-key]').getAttribute('data-block-key'),
      srcFile: im && im.closest('[data-src-file]') && im.closest('[data-src-file]').getAttribute('data-src-file'),
      hasRedRect: decoded.includes('fill="red"')
    };
  })()`);
  assert.equal(img.isDataSvg, true, 'relative SVG was inlined as a data URL');
  assert.equal(img.marker, key(A, 3));
  assert.equal(img.srcFile, A, 'image keeps the moved block original file base');
  assert.ok(img.hasRedRect, 'the original OPS/img/x.svg bytes are rendered');
});

/* ── 3. commit-reopen: batch validation, storage failure, persistence ───── */
test('commit-reopen', async () => {
  const before = await E(`getChapterPlan()`);
  assert.equal(before.length, 2);
  assert.ok(before.some(c => c.id === 'moved-img'));

  // A valid first op followed by an impossible adjacency merge: the whole
  // batch must be rejected and the error must name the second op (index 1).
  const badBatch = await E(`(async () => {
    try {
      await applyChapterEdits([
        { op: 'split', chapter: ${j(A)}, at: 1, newId: 'cr-split', title: 'CR split' },
        { op: 'merge', left: ${j(A)}, right: 'moved-img' }
      ]);
      return { threw: false };
    } catch (e) {
      return { threw: true, name: e.name, opIndex: e.opIndex, message: e.message };
    }
  })()`);
  assert.equal(badBatch.threw, true);
  assert.equal(badBatch.opIndex, 1);
  assert.match(badBatch.message, /op #1/);
  assert.match(badBatch.message, /not adjacent/);

  const afterBad = await E(`getChapterPlan()`);
  assert.deepEqual(afterBad, before, 'invalid batch leaves the committed layout untouched');
  assert.ok(!afterBad.some(c => c.id === 'cr-split'));
  const storedAfterBad = await E(`(async () => (await DB.get(${j(bookId)})).plan)()`);
  assert.deepEqual(storedAfterBad, before, 'invalid batch writes nothing to the record');

  // IndexedDB write failure on a valid batch: one failed write, no memory or
  // storage change — the pre-call layout is fully preserved.
  const storageFail = await E(`(async () => {
    const orig = DB.put;
    DB.put = async () => { throw new Error('injected IndexedDB failure'); };
    try {
      await applyChapterEdits([{ op: 'move', chapter: 'moved-img', before: null }]);
      return { threw: false };
    } catch (e) {
      return { threw: true, message: e.message };
    } finally {
      DB.put = orig;
    }
  })()`);
  assert.equal(storageFail.threw, true);
  assert.match(storageFail.message, /injected IndexedDB failure/);
  assert.deepEqual(await E(`getChapterPlan()`), before);
  assert.deepEqual(await E(`(async () => (await DB.get(${j(bookId)})).plan)()`), before);

  // A successful commit with a distinctive marker, then a full page reload
  // (close and reopen the app): the working copy must survive.
  const marker = `reopened-${Date.now()}`;
  const committed = await E(`(async () => await applyChapterEdits([
    { op: 'split', chapter: 'moved-img', at: 1, newId: ${j(marker)}, title: 'Reopened Marker' }
  ]))()`);
  assert.ok(committed.some(c => c.id === marker && c.title === 'Reopened Marker'));

  await b.open(INDEX_URL);
  await waitFor(`typeof openBook === 'function' && document.readyState === 'complete'`,
    { label: 'reloaded app' });
  const reopened = await E(`(async () => {
    await openBook(${j(bookId)});
    await new Promise(r => setTimeout(r, 500));
    return { plan: getChapterPlan(), index: R.planIndex,
      img: !!$('#page').contentDocument.querySelector('img') };
  })()`);
  assert.deepEqual(reopened.plan, committed, 'working-copy plan persists across reopen');
  assert.equal(reopened.img, true, 'reader renders the restored working copy');

  const markerText = await E(`(async () => {
    const ci = R.plan.findIndex(c => c.id === ${j(marker)});
    await gotoPlan(ci, { blockKey: R.plan[ci].blocks[0] });
    await new Promise(r => setTimeout(r, 200));
    return $('#page').contentDocument.body.textContent;
  })()`);
  assert.match(markerText, /Operation warning/, 'reopened marker chapter is readable');

  // An OLD record (no plan field, spine index + fraction progress) still
  // resumes at the same spine chapter on first open.
  const legacy = await E(`(async () => {
    const bytes = Uint8Array.from(atob(${j(EPUB_B64)}), c => c.charCodeAt(0));
    const file = new File([bytes], 'legacy-manual.epub', { type: 'application/epub+zip' });
    await DB.put({
      id: 'legacy-manual', file, cover: null, title: 'Legacy Manual', author: 'Documentation',
      language: 'en', publisher: '', published: '', description: '', identifier: 'legacy',
      size: bytes.length, rating: 0, added: Date.now(), lastOpened: 0,
      progress: { spine: 1, frac: 0.25 }
    });
    await openBook('legacy-manual');
    await new Promise(r => setTimeout(r, 600));
    const rec = await DB.get('legacy-manual');
    return { plan: getChapterPlan(), index: R.planIndex,
      text: $('#page').contentDocument.body.textContent, materialized: !!rec.plan };
  })()`);
  assert.equal(legacy.plan.length, 2);
  assert.deepEqual(legacy.plan.map(c => c.id), [A, B], 'initial ids are the spine paths');
  assert.equal(legacy.index, 1, 'old spine progress restores chapter index 1');
  assert.match(legacy.text, /Operation warning/);
  assert.equal(legacy.materialized, true, 'opening materializes the plan on the old record');
});

/* ── 4. reader-paths: TOC, clicks, turns and page counts share the plan ──── */
test('reader-paths', async () => {
  // commit-reopen left the reader on the legacy book with its initial [a, b]
  // plan and restored position at chapter b.
  await waitFor(`R && R.plan && R.plan.length === 2 && R.id === 'legacy-manual'`,
    { label: 'legacy book active' });

  // TOC lists the package entries (including the b.xhtml#warn fragment).
  await E(`$('#tocBtn').click()`);
  await waitFor(`$('#toc').classList.contains('on')`, { label: 'toc open' });
  const toc = await E(`(() => ({
    count: document.querySelectorAll('#tocList a').length,
    labels: [...document.querySelectorAll('#tocList a')].map(a => a.textContent)
  }))()`);
  assert.equal(toc.count, 3);
  assert.deepEqual(toc.labels, ['Install', 'Operate', 'Operate warning']);

  // TOC jump to the plain "Install" entry -> chapter a, first block.
  await E(`document.querySelectorAll('#tocList a')[0].click()`);
  await waitFor(`R.planIndex === 0 && R.currentBlockKey === ${j(key(A, 0))}`,
    { label: 'toc install jump' });
  assert.equal(await E(`$('#toc').classList.contains('on')`), false, 'TOC closes after jump');

  // TOC fragment entry "Operate warning" routes to b.xhtml#warn in the plan.
  await E(`$('#tocBtn').click()`);
  await E(`document.querySelectorAll('#tocList a')[2].click()`);
  await waitFor(`R.planIndex === 1 && R.currentBlockKey === ${j(key(B, 1))}`,
    { label: 'toc fragment jump' });
  const tocFrag = await E(`(() => {
    const d = $('#page').contentDocument;
    const rid = R.lastIdMap.get(${j(B + '#warn')});
    const el = rid && d.getElementById(rid);
    return { text: el ? el.textContent : null, chap: $('#chapName').textContent };
  })()`);
  assert.equal(tocFrag.text, 'Operation warning');
  assert.equal(tocFrag.chap, 'Operate');

  // In-body click on b's "Back to install" link (a.xhtml#warn) crosses back to a.
  await E(`(() => {
    const d = $('#page').contentDocument;
    const a = d.querySelector('[data-block-key="' + ${j(key(B, 2))} + '"] a[data-jump-frag="warn"]');
    if (!a) throw new Error('back link not found');
    a.click();
  })()`);
  await waitFor(`R.planIndex === 0 && R.currentBlockKey === ${j(key(A, 1))}`,
    { label: 'body back-link click' });
  const bodyBack = await E(`(() => {
    const d = $('#page').contentDocument;
    const rid = R.lastIdMap.get(${j(A + '#warn')});
    const el = rid && d.getElementById(rid);
    return el ? el.textContent : null;
  })()`);
  assert.equal(bodyBack, 'Installation warning');

  // Chapter turn forward crosses the plan boundary a -> b.
  await E(`(async () => { await turn(1); })()`);
  await waitFor(`R.planIndex === 1`, { label: 'turn next chapter' });
  const turned = await E(`({ index: R.planIndex, chap: $('#chapName').textContent,
    loc: $('#loc').textContent })()`);
  assert.equal(turned.index, 1);
  assert.equal(turned.chap, 'Operate');
  assert.match(turned.loc, /Page \d+ of \d+/);

  // Turn back lands on the previous plan chapter.
  await E(`(async () => { await turn(-1); })()`);
  await waitFor(`R.planIndex === 0`, { label: 'turn prev chapter' });

  // Background whole-book page count is computed from the SAME plan and cached
  // with a plan signature; the location line uses those counts.
  const counts = await waitFor(
    `(R.pageCounts && R.pageCounts.length === R.plan.length) ? R.pageCounts : null`,
    { timeout: 25000, label: 'background page counts' });
  assert.equal(counts.length, 2);
  assert.ok(counts.every(n => Number.isInteger(n) && n >= 1));
  const cache = await waitFor(`(async () => {
    const c = await DB.get('__pages__' + R.id);
    return (c && c.counts.length === R.plan.length && c.planSig === planSignature(R.plan)) ? c : null;
  })()`, { timeout: 15000, label: 'plan-bound page cache' });
  assert.equal(cache.counts.length, 2);
  assert.equal(cache.planSig, planSignature(await E(`getChapterPlan()`)), 'cache is bound to the current plan');
  await waitFor(`!$('#loc').classList.contains('est')`, { timeout: 10000, label: 'exact loc paint' });
  const locExact = await E(`$('#loc').textContent`);
  assert.match(locExact, /^Page \d+ of \d+$/);
  assert.equal(await E(`$('#loc').classList.contains('est')`), false, 'exact count is shown');

  // The panel buttons themselves drive applyChapterEdits: move the first
  // chapter down (a -> end), then move the now-second row (a) back up.
  await E(`$('#editBtn').click()`);
  await waitFor(`$('#editor').classList.contains('on') && document.querySelectorAll('#editorList .ed-row').length === 2`,
    { label: 'editor open' });
  await E(`document.querySelector('#editorList .ed-row[data-chapter-id="${A}"] button[data-act="down"]').click()`);
  await waitFor(`getChapterPlan().map(c => c.id).join(',') === ${j(B + ',' + A)}`,
    { label: 'panel move down' });
  assert.equal(await E(`document.querySelector('#editorError').hidden`), true);

  // Re-rendered rows: the second row is now a; click its Up button.
  await E(`document.querySelectorAll('#editorList .ed-row')[1].querySelector('button[data-act="up"]').click()`);
  await waitFor(`getChapterPlan().map(c => c.id).join(',') === ${j(A + ',' + B)}`,
    { label: 'panel move up' });

  // Panel split then panel merge also traverse the same path.
  await E(`document.querySelector('#editorList .ed-row[data-chapter-id="${A}"] button[data-act="split"]').click()`);
  await waitFor(`getChapterPlan().length === 3`, { label: 'panel split' });
  await E(`document.querySelector('#editorList .ed-row[data-chapter-id="${A}"] button[data-act="merge"]').click()`);
  await waitFor(`getChapterPlan().length === 2`, { label: 'panel merge' });
  const finalPlan = await E(`getChapterPlan()`);
  assert.deepEqual(finalPlan.map(c => c.id), [A, B]);
  assert.equal(finalPlan[0].blocks.length, 4, 'panel merge restored all of a.xhtml blocks');
});
