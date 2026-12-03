import {test} from 'node:test';
import assert from 'node:assert/strict';
import {browser} from '../task_support/browser.mjs';
import {manual} from '../task_support/fixture.mjs';

const APP_URL = new URL('../index.html', import.meta.url).href;
const A = 'OPS/text/a.xhtml', B = 'OPS/text/b.xhtml';
const sleep = ms => new Promise(r => setTimeout(r, ms));

async function waitFor(b, expr, timeout = 15000){
  for(let i = 0; i < timeout / 100; i++){
    if(await b.evaluate(expr)) return;
    await sleep(100);
  }
  throw new Error('timed out waiting for: ' + expr);
}

// Fresh profile per group, so IndexedDB starts empty.
async function start(){
  const b = await browser();
  await b.open(APP_URL);
  const id = await b.evaluate(`(async()=>{
    const encoded = ${JSON.stringify(manual().toString('base64'))};
    const bytes = Uint8Array.from(atob(encoded), c => c.charCodeAt(0));
    const original = new File([bytes], 'manual.epub', {type:'application/epub+zip'});
    window.__originalSize = original.size;
    await importFiles([original]);
    const rec = (await DB.all()).find(x => x.title === 'Offline Manual');
    await openBook(rec.id);
    return rec.id;
  })()`);
  return {b, id};
}

const allBlockKeys = plan => plan.flatMap(c => c.blocks);

test('partition', async () => {
  const {b} = await start();
  try{
    // ── block extraction: top-level body children, whitespace ignored ──
    const init = await b.evaluate('getChapterPlan()');
    assert.deepEqual(init.map(c => c.id), [A, B]);
    const expectedKeys = [0,1,2,3].map(i => `${A}::${i}`).concat([0,1,2].map(i => `${B}::${i}`));
    assert.deepEqual(allBlockKeys(init), expectedKeys);
    assert.ok(init.every(c => c.blocks.length > 0), 'initial chapters are non-empty');

    // ── split, split again, then merge back together ──
    const plan = await b.evaluate(`(async()=>{
      const ops = [
        {op:'split', chapter:${JSON.stringify(A)}, at:${JSON.stringify(A + '::2')}, newId:'c1', title:'Middle'},
        {op:'split', chapter:'c1', at:${JSON.stringify(A + '::3')}, newId:'c2', title:'Tail'},
        {op:'merge', left:${JSON.stringify(A)}, right:'c1'},
        {op:'merge', left:${JSON.stringify(A)}, right:'c2'}
      ];
      return applyChapterEdits(ops);
    })()`);
    assert.deepEqual(plan.map(c => c.id), [A, B], 'merges keep the left id and title');
    const keys = allBlockKeys(plan);
    assert.equal(keys.length, 7);
    assert.deepEqual([...keys].sort(), [...expectedKeys].sort(), 'every block appears exactly once');
    const live = await b.evaluate('getChapterPlan()');
    assert.deepEqual(live, plan, 'getChapterPlan mirrors the committed working copy');

    // ── keys are stable across a move ──
    const moved = await b.evaluate(`applyChapterEdits([{op:'move', chapter:${JSON.stringify(B)}, before:${JSON.stringify(A)}}])`);
    assert.deepEqual(moved.map(c => c.id), [B, A]);
    assert.deepEqual(allBlockKeys(moved).sort(), [...expectedKeys].sort());

    // ── invalid batches report the failing op subscript and change nothing ──
    const before = await b.evaluate('getChapterPlan()');
    const err1 = await b.evaluate(`(async()=>{
      try{ await applyChapterEdits([{op:'split', chapter:${JSON.stringify(B)}, at:${JSON.stringify(B + '::0')}, newId:'x', title:'X'}]); return null; }
      catch(e){ return {name:e.name, index:e.index}; }
    })()`);
    assert.equal(err1.name, 'ChapterEditError');
    assert.equal(err1.index, 0, 'split at the first block would empty the chapter');

    const err2 = await b.evaluate(`(async()=>{
      try{
        await applyChapterEdits([
          {op:'move', chapter:${JSON.stringify(A)}, before:null},                 // valid
          {op:'merge', left:${JSON.stringify(A)}, right:${JSON.stringify(B)}}      // no longer adjacent
        ]);
        return null;
      }catch(e){ return {name:e.name, index:e.index}; }
    })()`);
    assert.equal(err2.index, 1, 'the second op is the one that fails');
    const after = await b.evaluate('getChapterPlan()');
    assert.deepEqual(after, before, 'a rejected batch leaves the layout untouched');

    const err3 = await b.evaluate(`(async()=>{
      try{ await applyChapterEdits([{op:'split', chapter:${JSON.stringify(A)}, at:'OPS/text/a.xhtml::9', newId:'y', title:'Y'}]); return null; }
      catch(e){ return {index:e.index}; }
    })()`);
    assert.equal(err3.index, 0, 'missing block is reported at its own subscript');

    const err4 = await b.evaluate(`(async()=>{
      try{ await applyChapterEdits([{op:'split', chapter:${JSON.stringify(A)}, at:${JSON.stringify(A + '::1')}, newId:${JSON.stringify(B)}, title:'dup'}]); return null; }
      catch(e){ return {index:e.index}; }
    })()`);
    assert.equal(err4.index, 0, 'newId colliding with a live chapter id is rejected');

    const err5 = await b.evaluate(`(async()=>{
      try{ await applyChapterEdits([{op:'move', chapter:${JSON.stringify(B)}, before:${JSON.stringify(B)}}]); return null; }
      catch(e){ return {index:e.index}; }
    })()`);
    assert.equal(err5.index, 0, 'moving before itself is rejected');

    // ── the panel drives the same validated path ──
    await b.evaluate(`$('#arrangeBtn').click()`);
    await waitFor(b, `document.querySelectorAll('#arrangeList .ach').length === getChapterPlan().length`);
    const cardCount = await b.evaluate(`document.querySelectorAll('#arrangeList .ach').length`);
    assert.equal(cardCount, 2);

    await b.evaluate(`document.querySelectorAll('#arrangeList .ach')[1].querySelector('button[data-act="move-up"]').click()`);
    await waitFor(b, `getChapterPlan()[0].id === ${JSON.stringify(A)}`);
    const panelPlan = await b.evaluate('getChapterPlan()');
    assert.deepEqual(panelPlan.map(c => c.id), [A, B]);

    // split through the panel form: both resulting chapters stay non-empty
    await b.evaluate(`document.querySelector('#arrangeList .ach button[data-act="split"]:not([disabled])').click()`);
    await waitFor(b, `!!document.querySelector('#arrangeList .splitform')`);
    await b.evaluate(`(()=>{ const f=document.querySelector('#arrangeList .splitform'); f.querySelector('input').value='Panel split'; f.querySelector('button[data-act="split-go"]').click(); })()`);
    await waitFor(b, `getChapterPlan().length === 3`);
    const splitPlan = await b.evaluate('getChapterPlan()');
    assert.equal(splitPlan.findIndex(c => c.title === 'Panel split'), 1, 'the new chapter sits right after its source');
    assert.ok(splitPlan.every(c => c.blocks.length > 0));
    assert.deepEqual(allBlockKeys(splitPlan).sort(), [...expectedKeys].sort());

    // merge button rejoins neighbours
    await b.evaluate(`document.querySelector('#arrangeList .ach button[data-act="merge"]').click()`);
    await waitFor(b, `getChapterPlan().length === 2`);
    const mergedPlan = await b.evaluate('getChapterPlan()');
    assert.deepEqual(allBlockKeys(mergedPlan).sort(), [...expectedKeys].sort());
  }finally{
    await b.close();
  }
});

test('origin-links', async () => {
  const {b} = await start();
  try{
    // Merge the two source files into one chapter so name collisions are real.
    await b.evaluate(`applyChapterEdits([{op:'merge', left:${JSON.stringify(A)}, right:${JSON.stringify(B)}}])`);

    // ── cross-file fragment: b.xhtml#warn must reach B's warn, not A's ──
    await b.evaluate(`$('#page').contentDocument.querySelector('#cross').click()`);
    await waitFor(b, `R.anchorBlock === ${JSON.stringify(B + '::1')}`);
    let st = await b.evaluate(`(()=>({
      anchor: R.anchorBlock, chapter: R.chapterIndex,
      target: !!$('#page').contentDocument.querySelector('[data-block=${JSON.stringify(B + '::1')}].__target'),
      text: $('#page').contentDocument.body.textContent
    }))()`);
    assert.equal(st.anchor, B + '::1');
    assert.equal(st.chapter, 0, 'both files now live in the merged chapter');
    assert.ok(st.target, 'the original b.xhtml element is highlighted');
    assert.match(st.text, /Operation warning/);

    // ── bare fragment from a.xhtml stays inside a.xhtml ──
    await b.evaluate(`$('#page').contentDocument.querySelector('#local').click()`);
    await waitFor(b, `R.anchorBlock === ${JSON.stringify(A + '::1')}`);
    st = await b.evaluate(`(()=>({
      anchor: R.anchorBlock,
      target: !!$('#page').contentDocument.querySelector('[data-block=${JSON.stringify(A + '::1')}].__target')
    }))()`);
    assert.equal(st.anchor, A + '::1', 'a.xhtml #warn never resolves to b.xhtml #warn');
    assert.ok(st.target);

    // ── TOC fragment follows the same origin rule ──
    await b.evaluate(`buildToc()`);
    await b.evaluate(`(()=>{ const a=[...document.querySelectorAll('#tocList a')].find(x=>x.textContent==='Operate warning'); a.click(); })()`);
    await waitFor(b, `R.anchorBlock === ${JSON.stringify(B + '::1')}`);
    assert.equal(await b.evaluate('R.anchorBlock'), B + '::1');

    // ── a file link without a fragment lands on that file's first block ──
    await b.evaluate(`$('#page').contentDocument.querySelector('#plain').click()`);
    await waitFor(b, `R.anchorBlock === ${JSON.stringify(B + '::0')}`);
    assert.equal(await b.evaluate('R.anchorBlock'), B + '::0');

    // ── unknown targets show a visible notice and keep the reader in place ──
    const beforeAnchor = await b.evaluate('R.anchorBlock');
    await b.evaluate(`(()=>{
      const d = $('#page').contentDocument;
      const a = d.createElement('a');
      a.href = 'javascript:void 0';
      a.setAttribute('data-from', ${JSON.stringify(A)});
      a.setAttribute('data-target', 'OPS/text/missing.xhtml');
      d.body.appendChild(a); a.click();
    })()`);
    await waitFor(b, `document.querySelector('#linkNote').classList.contains('on')`);
    assert.equal(await b.evaluate('R.anchorBlock'), beforeAnchor, 'a missed link does not move the reader');
    assert.match(await b.evaluate(`document.querySelector('#linkNote').textContent`), /target/);

    // unknown fragment in an existing file also misses instead of jumping to a same-named id
    const direct = await b.evaluate(`resolveLinkTarget(${JSON.stringify(A)}, ${JSON.stringify(B)}, 'no-such-id')`);
    assert.equal(direct, null);
    const cross = await b.evaluate(`resolveLinkTarget(${JSON.stringify(A)}, ${JSON.stringify(B)}, 'warn')`);
    assert.equal(cross, B + '::1', 'the fragment only matches inside its own original file');
    const bare = await b.evaluate(`resolveLinkTarget(${JSON.stringify(A)}, null, 'warn')`);
    assert.equal(bare, A + '::1', 'a bare fragment resolves against the linking file');

    // ── relative images keep the ORIGINAL file base after a move/split ──
    await b.evaluate(`applyChapterEdits([
      {op:'split', chapter:${JSON.stringify(A)}, at:${JSON.stringify(A + '::3')}, newId:'imgchap', title:'Images'}
    ])`);
    const imgState = await b.evaluate(`(async()=>{
      await gotoBlock(${JSON.stringify(A + '::3')});
      const block = R.model.blockByKey.get(${JSON.stringify(A + '::3')});
      const img = $('#page').contentDocument.querySelector('img');
      return {
        base: block.base,
        path: block.path,
        src: img ? img.getAttribute('src') : null,
        loaded: img ? (img.complete && img.naturalWidth > 0) : false
      };
    })()`);
    assert.equal(imgState.base, 'OPS/text/', 'base is still the original a.xhtml directory');
    assert.match(imgState.src, /^data:image\/svg\+xml;base64,/, 'no chapter-name-based resource URL');
    assert.ok(imgState.loaded, 'the moved relative image still decodes');
  }finally{
    await b.close();
  }
});

test('commit-reopen', async () => {
  const {b, id} = await start();
  try{
    const originalSize = await b.evaluate('window.__originalSize');
    const committed = await b.evaluate(`applyChapterEdits([
      {op:'split', chapter:${JSON.stringify(A)}, at:${JSON.stringify(A + '::2')}, newId:'c1', title:'Middle'},
      {op:'move', chapter:'c1', before:null}
    ])`);

    // ── exactly one book record holds the working copy; the Blob is untouched ──
    const stored = await b.evaluate(`(async()=>{
      const rec = await DB.get(${JSON.stringify(id)});
      const zip = await openZip(rec.file);
      return {
        plan: rec.plan,
        fileSize: rec.file.size,
        mimetype: await zip.text('mimetype'),
        aStillThere: await zip.text('OPS/text/a.xhtml') !== null
      };
    })()`);
    assert.deepEqual(stored.plan, committed);
    assert.equal(stored.fileSize, originalSize, 'original EPUB blob bytes are preserved');
    assert.equal(stored.mimetype, 'application/epub+zip');
    assert.ok(stored.aStillThere);

    // ── invalid later op: whole batch rolls back, screen and store ──
    const before = await b.evaluate('getChapterPlan()');
    const rolled = await b.evaluate(`(async()=>{
      let err = null;
      try{
        await applyChapterEdits([
          {op:'move', chapter:${JSON.stringify(A)}, before:null},            // valid
          {op:'merge', left:${JSON.stringify(A)}, right:'c1'},               // not adjacent now
          {op:'split', chapter:'ghost', at:'x::0', newId:'z', title:'Z'}     // never reached
        ]);
      }catch(e){ err = {index:e.index, name:e.name}; }
      const rec = await DB.get(${JSON.stringify(id)});
      return {err, live: getChapterPlan(), storedPlan: rec.plan, chapter: R.chapterIndex};
    })()`);
    assert.equal(rolled.err.name, 'ChapterEditError');
    assert.equal(rolled.err.index, 1);
    assert.deepEqual(rolled.live, before);
    assert.deepEqual(rolled.storedPlan, before);

    // ── IndexedDB write failure: nothing changes either ──
    await b.evaluate('new Promise(r => setTimeout(r, 450))');   // flush debounced progress saves
    const failState = await b.evaluate(`(async()=>{
      const snap = getChapterPlan();
      const origPut = DB.put.bind(DB);
      DB.put = (rec) => {
        if(rec && rec.plan) return Promise.reject(new DOMException('quota exceeded','QuotaExceededError'));
        return origPut(rec);
      };
      let message = '';
      try{
        // a VALID edit so validation passes and the failure happens in the write itself
        await applyChapterEdits([{op:'merge', left:${JSON.stringify(B)}, right:'c1'}]);
      }catch(e){ message = e.message; }
      DB.put = origPut;
      const rec = await DB.get(${JSON.stringify(id)});
      return {message, live: getChapterPlan(), storedPlan: rec.plan, snap};
    })()`);
    assert.match(failState.message, /IndexedDB write failed/);
    assert.deepEqual(failState.live, failState.snap);
    assert.deepEqual(failState.storedPlan, failState.snap);

    // ── close and reopen: working copy and reading position survive ──
    const anchor = await b.evaluate('R.anchorBlock');
    await b.evaluate('closeBook()');
    await b.evaluate(`openBook(${JSON.stringify(id)})`);
    await waitFor(b, `R.id === ${JSON.stringify(id)}`);
    const reopened = await b.evaluate(`(()=>({ plan: getChapterPlan(), anchor: R.anchorBlock,
      rendered: !!$('#page').contentDocument.querySelector('[data-block='+JSON.stringify(R.anchorBlock)+']') }))()`);
    assert.deepEqual(reopened.plan, committed);
    assert.equal(reopened.anchor, anchor, 'the reader returns to the block in view before closing');
    assert.ok(reopened.rendered);

    // ── a record from the old build (spine index only, no plan) still restores ──
    await b.evaluate('closeBook()');
    await b.evaluate(`(async()=>{
      const rec = await DB.get(${JSON.stringify(id)});
      delete rec.plan;
      rec.progress = {spine:1, frac:0};
      await DB.put(rec);
    })()`);
    await b.evaluate(`openBook(${JSON.stringify(id)})`);
    await waitFor(b, `R.anchorBlock === ${JSON.stringify(B + '::0')}`);
    const expectChapter = await b.evaluate(`getChapterPlan().findIndex(c => c.blocks.includes(${JSON.stringify(B + '::0')}))`);
    const legacy = await b.evaluate(`(()=>({ anchor: R.anchorBlock, chapter: R.chapterIndex,
      text: $('#page').contentDocument.body.textContent }))()`);
    assert.equal(legacy.anchor, B + '::0', 'old spine-based progress maps to the file’s first block');
    assert.equal(legacy.chapter, expectChapter);
    assert.match(legacy.text, /Operate/);
  }finally{
    await b.close();
  }
});

test('reader-paths', async () => {
  const {b, id} = await start();
  try{
    // Three working chapters while the spine still has two files.
    await b.evaluate(`applyChapterEdits([
      {op:'split', chapter:${JSON.stringify(A)}, at:${JSON.stringify(A + '::2')}, newId:'c1', title:'Middle'}
    ])`);
    const plan = await b.evaluate('getChapterPlan()');
    assert.equal(plan.length, 3);

    // ── TOC is built from the working layout, not the spine ──
    await b.evaluate('buildToc()');
    const toc = await b.evaluate(`[...document.querySelectorAll('#tocList a')].map(a=>({
      label:a.textContent, chapter:+a.dataset.chapter
    }))`);
    const install = toc.find(t => t.label === 'Install');
    const operate = toc.find(t => t.label === 'Operate');
    const warn = toc.find(t => t.label === 'Operate warning');
    assert.equal(install.chapter, 0);
    assert.equal(operate.chapter, 2, 'b.xhtml now sits after the split chapter');
    assert.equal(warn.chapter, 2);

    // ── in-text click routes through the same layout ──
    // #cross lives in a.xhtml::2, which the split moved into the middle chapter
    await b.evaluate(`gotoBlock(${JSON.stringify(A + '::2')})`);
    await waitFor(b, `R.chapterIndex === 1`);
    await b.evaluate(`$('#page').contentDocument.querySelector('#cross').click()`);
    await waitFor(b, `R.chapterIndex === 2 && R.anchorBlock === ${JSON.stringify(B + '::1')}`);

    // ── previous/next chapter walk the working chapters in order ──
    const seq = [];
    await b.evaluate('gotoChapter(0, 0)');
    seq.push(await b.evaluate('R.chapterIndex'));
    // advance to the last page of chapter 0 so the next turn crosses a boundary
    await b.evaluate('R.page = R.pages - 1; paint();');
    for(let i = 0; i < 2; i++){
      await b.evaluate('turn(1)');
      await waitFor(b, `R.chapterIndex === ${i + 1}`);
      seq.push(await b.evaluate('R.chapterIndex'));
      if(i < 1) await b.evaluate('R.page = R.pages - 1; paint();');
    }
    assert.deepEqual(seq, [0,1,2], 'next crosses the working chapters in reading order');
    // turning past the end stays in the last chapter
    await b.evaluate('turn(1)');
    assert.equal(await b.evaluate('R.chapterIndex'), 2);

    // turning back retraces the same chapters, landing on each previous chapter
    for(const expect of [1,0]){
      await b.evaluate('turn(-1)');
      await waitFor(b, `R.chapterIndex === ${expect}`);
    }
    assert.equal(await b.evaluate('R.chapterIndex'), 0, 'turning back returns through the same chapters');
    await b.evaluate('turn(-1)');
    assert.equal(await b.evaluate('R.chapterIndex'), 0, 'cannot move before the first chapter');

    // ── background pagination counts the working chapters ──
    await waitFor(b, `R.pageCounts && R.pageCounts.length === getChapterPlan().length`);
    await waitFor(b, `(async()=>{ const r = await DB.get('__pages__'+R.id);
      return r && r.planVersion === R.planVersion && r.counts.length === 3; })()`);
    const pg = await b.evaluate(`(()=>({
      counts: R.pageCounts, total: R.pagesTotal, planLen: R.model.plan.length
    }))()`);
    assert.equal(pg.counts.length, 3, 'one count per working chapter, not per spine file');
    assert.equal(pg.total, pg.counts.reduce((a,c)=>a+c,0));
    assert.ok(pg.total >= 3);
    const cache = await b.evaluate(`(async()=>{ const r = await DB.get('__pages__'+${JSON.stringify(id)}); return r; })()`);
    assert.equal(cache.counts.length, 3);
    assert.ok(cache.planVersion >= 1, 'the page cache is versioned against the working layout');
    assert.match(await b.evaluate(`document.querySelector('#loc').textContent`), /Page \d+ of \d+/);

    // after another edit the stale cache is invalidated and recount follows the new layout
    await b.evaluate(`applyChapterEdits([{op:'merge', left:${JSON.stringify(A)}, right:'c1'}])`);
    await waitFor(b, `R.pageCounts && R.pageCounts.length === 2`);
    assert.equal(await b.evaluate('R.model.plan.length'), 2);
  }finally{
    await b.close();
  }
});
