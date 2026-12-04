import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createDOM } from '../task_support/dom.mjs';
import { scenario } from '../task_support/scenario.mjs';

// One vendored Happy DOM environment for the whole file; every scenario builds its own tree.
const env = createDOM();
const { default: VanillaTree } = await import('../src/vanillatree.ts');

const tick = () => new Promise((resolve) => setTimeout(resolve, 0));

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return { promise, resolve, reject };
}

// A loadChildren stand-in whose pages are manually resolved/rejected per request.
function createPageServer() {
  const calls = [];
  const loadChildren = (id, context) => {
    const d = deferred();
    const call = { id, cursor: context.cursor, signal: context.signal, d };
    calls.push(call);
    return d.promise;
  };
  const byId = (id) => calls.filter((call) => call.id === id);
  const last = (id) => byId(id)[byId(id).length - 1];
  return {
    calls,
    loadChildren,
    byId,
    last,
    resolve(call, page) {
      call.d.resolve(page);
    },
    reject(call, error) {
      call.d.reject(error);
    },
    resolveLast(id, page) {
      const call = last(id);
      if (!call) throw new Error(`no loadChildren call for "${id}"`);
      call.d.resolve(page);
      return call;
    },
    rejectLast(id, error) {
      const call = last(id);
      if (!call) throw new Error(`no loadChildren call for "${id}"`);
      call.d.reject(error);
      return call;
    }
  };
}

const asItems = (items) => items.map((item) => (typeof item === 'string' ? { id: item, label: item } : item));
const page = (items, nextCursor = null) => ({ items: asItems(items), nextCursor });

function mountTree(server, options = {}) {
  const host = document.createElement('div');
  document.body.appendChild(host);
  const tree = new VanillaTree(host, { loadChildren: server.loadChildren, ...options });
  return { host, tree };
}

function press(tree, id, key, init = {}) {
  const event = new KeyboardEvent('keydown', { key, bubbles: true, cancelable: true, ...init });
  tree.getLeaf(id).dispatchEvent(event);
  return event;
}

const focusId = () => document.activeElement?.getAttribute?.('data-vtree-id') ?? null;

const childIds = (tree, id) =>
  [...tree.getChildList(id).children]
    .filter((node) => node.classList.contains('vtree-leaf'))
    .map((node) => node.getAttribute('data-vtree-id'));

test.after(async () => {
  await env.close();
});

// ---------------------------------------------------------------------------
// pagination: cross-page walking with the arrow keys, shared requests, exhaustion
// ---------------------------------------------------------------------------
scenario('pagination', async ({ check, equal }) => {
  const server = createPageServer();
  const { host, tree } = mountTree(server);
  try {
    tree.add({ id: 'docs', label: 'Docs', lazy: true });
    tree.add({ id: 'outside', label: 'Outside' });
    tree.getLeaf('docs').focus();

    // First ArrowRight on a closed lazy leaf: expand + page one (cursor null); this key only opens.
    const firstKey = press(tree, 'docs', 'ArrowRight');
    check(firstKey.defaultPrevented, 'the ArrowRight key is handled and prevented');
    equal(server.byId('docs').length, 1, 'the first page is requested exactly once');
    equal(server.last('docs').cursor, null, 'the first page uses cursor null');
    equal(tree.getLeaf('docs').getAttribute('aria-busy'), 'true', 'parent is aria-busy while loading');
    equal(tree.getLeaf('docs').getAttribute('aria-expanded'), 'true', 'parent is announced expanded while loading');
    check(tree.getLeaf('docs').classList.contains('vtree-loading'), 'the loading class marks the parent');
    equal(focusId(), 'docs', 'the opening key leaves focus on the parent');
    equal(tree.hasChildren('docs'), false, 'nothing is committed before the page settles');

    server.resolveLast('docs', page(['p1a', 'p1b'], 'c2'));
    await tick();
    equal(childIds(tree, 'docs'), ['p1a', 'p1b'], 'page one items are appended in order');
    equal(tree.getLeaf('docs').getAttribute('aria-busy'), null, 'aria-busy is removed after commit');
    check(!tree.getLeaf('docs').classList.contains('vtree-loading'), 'the loading class is removed after commit');
    equal(tree.getLeaf('docs').getAttribute('aria-expanded'), 'true', 'the branch stays expanded');
    equal(focusId(), 'docs', 'an open-driven first page does not move focus');
    equal(tree.tree.querySelectorAll('[aria-busy="true"]').length, 0, 'no busy treeitem remains');

    // ArrowRight on the populated open parent enters its first child; plain Down walks the page.
    press(tree, 'docs', 'ArrowRight');
    equal(focusId(), 'p1a', 'ArrowRight on an open branch enters the first child');
    press(tree, 'p1a', 'ArrowDown');
    equal(focusId(), 'p1b', 'ArrowDown moves to the next loaded sibling');
    equal(server.byId('docs').length, 1, 'walking inside a loaded page starts no request');

    // ArrowDown at the last loaded descendant reaches the page end: fetch the next page and hold focus.
    press(tree, 'p1b', 'ArrowDown');
    equal(focusId(), 'p1b', 'focus stays on the page-end node while the next page loads');
    equal(server.byId('docs').length, 2, 'the second page is requested');
    equal(server.last('docs').cursor, 'c2', 'the next request uses the returned cursor');
    equal(tree.getLeaf('docs').getAttribute('aria-busy'), 'true', 'busy is shown for the next page');

    server.resolveLast('docs', page(['p2a'], 'c3'));
    await tick();
    equal(focusId(), 'p2a', 'after the page arrives focus enters its first new node');
    equal(childIds(tree, 'docs'), ['p1a', 'p1b', 'p2a'], 'page two is appended after page one');

    // Another page end fetches the terminal page.
    press(tree, 'p2a', 'ArrowDown');
    equal(server.last('docs').cursor, 'c3', 'page three uses cursor c3');
    server.resolveLast('docs', page(['p3a'], null));
    await tick();
    equal(focusId(), 'p3a', 'the terminal page first node receives focus');
    equal(tree.getLeaf('docs').getAttribute('aria-expanded'), 'true', 'a terminal page with items keeps the parent');

    // Exhausted branch: ArrowDown continues to the outer sibling.
    press(tree, 'p3a', 'ArrowDown');
    equal(focusId(), 'outside', 'after exhaustion ArrowDown walks to the outer sibling');
    equal(server.byId('docs').length, 3, 'no request is made after the branch is exhausted');
    equal(tree.tree.querySelectorAll('[tabindex="0"]').length, 1, 'the roving tabindex stays single');
    equal(tree.tree.querySelectorAll('li.vtree-loading, [aria-busy="true"]').length, 0, 'no loading marker remains in the sequence');

    // open, loadMore and the keyboard for the same node/page share one request and one append.
    tree.add({ id: 'dup', label: 'Dup', lazy: true });
    tree.getLeaf('dup').focus();
    const shared = tree.loadMore('dup');
    tree.open('dup');
    press(tree, 'dup', 'ArrowRight');
    equal(server.byId('dup').length, 1, 'all triggers coalesce into a single request');
    server.last('dup').d.resolve(page([{ id: 'd1', label: 'D1' }], null));
    equal(await shared, tree, 'loadMore resolves with the tree after commit');
    await tick();
    equal(childIds(tree, 'dup'), ['d1'], 'the shared page is appended exactly once');
    equal(focusId(), 'd1', 'the keyboard intention refocuses the first child of the shared page');

    equal(await tree.loadMore('docs'), tree, 'loadMore on an exhausted branch resolves the tree');
    equal(server.byId('docs').length, 3, 'repeated loadMore on an exhausted branch never requests');
  } finally {
    tree.destroy();
    host.remove();
  }
});

// ---------------------------------------------------------------------------
// nested: page ends inside nested lazy branches; deepest branch wins first
// ---------------------------------------------------------------------------
scenario('nested', async ({ check, equal }) => {
  const server = createPageServer();
  const { host, tree } = mountTree(server);
  try {
    tree.add({ id: 'outer', label: 'Outer', lazy: true });
    tree.add({ id: 'after', label: 'After' });
    tree.getLeaf('outer').focus();

    press(tree, 'outer', 'ArrowRight');
    equal(server.last('outer').cursor, null, 'outer first page cursor null');
    server.resolveLast('outer', page([{ id: 'inner', label: 'Inner', lazy: true }], 'o2'));
    await tick();
    equal(childIds(tree, 'outer'), ['inner'], 'outer page one contains the nested lazy branch');
    equal(tree.getLeaf('inner').getAttribute('aria-expanded'), 'false', 'closed nested lazy leaf is aria-expanded=false');
    check(tree.getLeaf('inner').classList.contains('vtree-has-children'), 'nested lazy leaf shows its toggle');

    tree.getLeaf('inner').focus();
    press(tree, 'inner', 'ArrowRight');
    equal(server.last('inner').cursor, null, 'inner first page cursor null');
    server.resolveLast('inner', page(['n1'], 'i2'));
    await tick();
    equal(tree.getLeaf('inner').getAttribute('aria-expanded'), 'true', 'inner is expanded after its first page');
    press(tree, 'inner', 'ArrowRight');
    equal(focusId(), 'n1', 'ArrowRight enters the nested first child');

    // n1 is the last loaded descendant of both inner (more pages) and outer (only inner loaded so far).
    press(tree, 'n1', 'ArrowDown');
    equal(focusId(), 'n1', 'focus is held at the deepest page end');
    equal(server.last('inner').id, 'inner', 'the deepest branch is handled first');
    equal(server.last('inner').cursor, 'i2', 'inner requests its next cursor');
    equal(server.byId('outer').length, 1, 'the outer branch does not load while the deepest one has a page');

    server.resolveLast('inner', page(['n2'], null));
    await tick();
    equal(focusId(), 'n2', 'the deepest new page first node is focused');
    equal(childIds(tree, 'inner'), ['n1', 'n2'], 'inner page two committed');

    // Inner is exhausted; the same position is now outer's page end.
    press(tree, 'n2', 'ArrowDown');
    equal(server.last('outer').id, 'outer', 'the ancestor branch takes its turn');
    equal(server.last('outer').cursor, 'o2', 'outer resumes its own unconsumed cursor');
    equal(focusId(), 'n2', 'focus stays at the inner last node during the outer request');

    server.resolveLast('outer', page(['o2item'], null));
    await tick();
    equal(focusId(), 'o2item', 'the outer new page node is focused');
    equal(childIds(tree, 'outer'), ['inner', 'o2item'], 'outer page two appended after the nested branch');

    press(tree, 'o2item', 'ArrowDown');
    equal(focusId(), 'after', 'once every nested branch is exhausted Down reaches the outer sibling');
  } finally {
    tree.destroy();
    host.remove();
  }
});

// ---------------------------------------------------------------------------
// focus-intent: async refocus only while the user stays at the waiting position
// ---------------------------------------------------------------------------
scenario('focus-intent', async ({ check, equal }) => {
  const server = createPageServer();
  const { host, tree } = mountTree(server);
  try {
    // A: the ArrowRight-empty intention is superseded by a mouse/focus move during the wait.
    tree.add({ id: 'f', label: 'F', lazy: true });
    tree.add({ id: 'sib', label: 'Sib' });
    tree.getLeaf('f').focus();
    press(tree, 'f', 'ArrowRight'); // first press opens and loads page one without an intent
    press(tree, 'f', 'ArrowRight'); // second press remembers the first-child intention
    equal(server.byId('f').length, 1, 'the intention reuses the in-flight request');
    tree.getLeaf('sib').focus();
    tree.getLeaf('sib').querySelector('a.vtree-leaf-label').dispatchEvent(
      new MouseEvent('click', { bubbles: true, cancelable: true })
    );
    equal(focusId(), 'sib', 'the user moved focus to another leaf (mouse path)');
    server.resolveLast('f', page(['f1', 'f2'], null));
    await tick();
    equal(childIds(tree, 'f'), ['f1', 'f2'], 'the arriving page still updates the tree');
    equal(focusId(), 'sib', 'the stale intention must not steal focus back');

    // B: with focus still on the parent, the intention does move focus to the first child.
    tree.add({ id: 'g', label: 'G', lazy: true });
    tree.getLeaf('g').focus();
    press(tree, 'g', 'ArrowRight');
    press(tree, 'g', 'ArrowRight');
    server.resolveLast('g', page(['g1'], null));
    await tick();
    equal(focusId(), 'g1', 'an undisturbed wait lands focus on the first new child');

    // C: another navigation key cancels the pending intention.
    tree.add({ id: 'prev', label: 'Prev' });
    tree.add({ id: 'h', label: 'H', lazy: true });
    tree.getLeaf('h').focus();
    press(tree, 'h', 'ArrowRight');
    press(tree, 'h', 'ArrowRight');
    press(tree, 'h', 'ArrowUp');
    equal(focusId(), 'prev', 'ArrowUp moves to the previous leaf and starts a new navigation intent');
    server.resolveLast('h', page(['h1'], null));
    await tick();
    equal(childIds(tree, 'h'), ['h1'], 'the page commits after navigation');
    equal(focusId(), 'prev', 'the cancelled intention does not refocus');

    // D: an ArrowDown page-end wait loses its intent when focus leaves the tree entirely.
    tree.add({ id: 'k', label: 'K', lazy: true });
    tree.getLeaf('k').focus();
    press(tree, 'k', 'ArrowRight');
    server.resolveLast('k', page(['k1'], 'k2'));
    await tick();
    press(tree, 'k', 'ArrowRight');
    equal(focusId(), 'k1', 'entered the loaded first child');
    const outsideButton = document.createElement('button');
    outsideButton.textContent = 'Outside';
    document.body.appendChild(outsideButton);
    press(tree, 'k1', 'ArrowDown');
    equal(server.last('k').cursor, 'k2', 'the page-end request for k2 starts');
    outsideButton.focus();
    equal(document.activeElement, outsideButton, 'focus moved outside the tree');
    server.resolveLast('k', page(['k2a'], null));
    await tick();
    equal(childIds(tree, 'k'), ['k1', 'k2a'], 'the page commits even though focus left');
    equal(document.activeElement, outsideButton, 'focus outside the tree is preserved');
    outsideButton.remove();

    // E: loadMore and programmatic open never create a delayed focus intention.
    tree.add({ id: 'anchor', label: 'Anchor' });
    tree.getLeaf('anchor').focus();
    tree.add({ id: 'lm', label: 'LM', lazy: true });
    const loadPromise = tree.loadMore('lm');
    server.resolveLast('lm', page(['lm1'], null));
    await loadPromise;
    await tick();
    equal(focusId(), 'anchor', 'loadMore leaves focus where it was');
    tree.add({ id: 'po', label: 'PO', lazy: true });
    tree.getLeaf('anchor').focus();
    tree.open('po');
    server.resolveLast('po', page(['po1'], null));
    await tick();
    equal(focusId(), 'anchor', 'programmatic open does not manufacture a focus intent');
  } finally {
    tree.destroy();
    host.remove();
  }
});

// ---------------------------------------------------------------------------
// retry: failures and illegal pages keep state and emit vtree-loaderror
// ---------------------------------------------------------------------------
scenario('retry', async ({ check, equal }) => {
  const server = createPageServer();
  const { host, tree } = mountTree(server);
  const errors = [];
  host.addEventListener('vtree-loaderror', (event) => errors.push(event.detail));
  try {
    // Keyboard-triggered rejection: original error, event detail, preserved state and focus.
    tree.add({ id: 'r', label: 'R', lazy: true });
    tree.getLeaf('r').focus();
    press(tree, 'r', 'ArrowRight');
    const firstError = new Error('disk down');
    server.rejectLast('r', firstError);
    await tick();
    equal(errors.length, 1, 'exactly one vtree-loaderror for the failure');
    equal(errors[0].id, 'r', 'the error detail carries the leaf id');
    equal(errors[0].error, firstError, 'the error detail carries the original rejection');
    equal(tree.getLeaf('r').getAttribute('aria-busy'), null, 'busy is cleared after failure');
    check(!tree.getLeaf('r').classList.contains('vtree-loading'), 'the loading class is cleared after failure');
    equal(tree.getLeaf('r').getAttribute('aria-expanded'), 'true', 'the failed branch stays expanded');
    check(tree.getLeaf('r').classList.contains('vtree-has-children'), 'the lazy branch keeps its expand marker');
    equal(tree.hasChildren('r'), false, 'no partial children exist after failure');
    equal(focusId(), 'r', 'focus remains on the parent for a retry');

    // The next ArrowRight retries the same cursor and its intention lands on the first child.
    press(tree, 'r', 'ArrowRight');
    equal(server.byId('r').length, 2, 'a retry issues a fresh request');
    equal(server.last('r').cursor, null, 'the retry uses the same uncommitted cursor null');
    server.resolveLast('r', page(['r1', 'r2'], null));
    await tick();
    equal(childIds(tree, 'r'), ['r1', 'r2'], 'the retried page commits');
    equal(focusId(), 'r1', 'the retry keyboard intention enters the first child');
    equal(errors.length, 1, 'a successful retry emits no further error');

    // loadMore rejects with the original error; a later loadMore retries and resolves.
    tree.add({ id: 'rerr', label: 'RErr', lazy: true });
    const loadError = new Error('network unavailable');
    const failedLoad = tree.loadMore('rerr');
    server.rejectLast('rerr', loadError);
    await assert.rejects(failedLoad, (error) => error === loadError, 'loadMore rejects with the original error');
    check(errors.some((detail) => detail.id === 'rerr' && detail.error === loadError), 'loadMore failure also emits vtree-loaderror');
    equal(tree.getLeaf('rerr').getAttribute('aria-busy'), null, 'rerr busy cleared after rejection');
    const retryLoad = tree.loadMore('rerr');
    equal(server.byId('rerr').length, 2, 'loadMore retry starts a second request');
    server.resolveLast('rerr', page(['rerr1'], null));
    equal(await retryLoad, tree, 'the retried loadMore resolves the tree');
    equal(childIds(tree, 'rerr'), ['rerr1'], 'the rerr retry page is committed');

    // Illegal page: duplicate ids inside the page reject the whole page atomically.
    tree.add({ id: 'bad', label: 'Bad', lazy: true });
    const duplicateLoad = tree.loadMore('bad');
    server.resolveLast('bad', page([{ id: 'dup', label: 'D1' }, { id: 'dup', label: 'D2' }], null));
    await assert.rejects(duplicateLoad, /duplicate page item id/, 'duplicate ids are rejected');
    equal(errors[errors.length - 1].id, 'bad', 'the invalid page is reported on its branch');
    equal(tree.getLeaf('dup', true), undefined, 'duplicate items are never inserted');
    equal(tree.getLeaf('bad').getAttribute('aria-busy'), null, 'busy cleared after an invalid page');
    const badRetry = tree.loadMore('bad');
    equal(server.last('bad').cursor, null, 'the original cursor is preserved for retry');
    server.resolveLast('bad', page(['ok-bad'], null));
    await badRetry;
    equal(tree.getLeaf('ok-bad', true) != null, true, 'a valid retry after an invalid page commits');

    // Illegal page: an id that already exists in the tree, alongside a fresh id -> no partial insert.
    tree.add({ id: 'taken', label: 'Taken' });
    tree.add({ id: 'atomic', label: 'Atomic', lazy: true });
    const atomicLoad = tree.loadMore('atomic');
    server.resolveLast('atomic', page(['fresh-one', 'taken'], null));
    await assert.rejects(atomicLoad, /already exists in the tree/, 'an existing id invalidates the whole page');
    equal(tree.getLeaf('fresh-one', true), undefined, 'the fresh sibling is not partially inserted');
    equal(tree.getLeaf('taken') != null, true, 'the pre-existing node is untouched');

    // Cursor loop: a nextCursor equal to this request cursor is illegal; the cursor stays retryable.
    tree.add({ id: 'cur', label: 'Cur', lazy: true });
    tree.loadMore('cur');
    server.resolveLast('cur', page(['c1'], 'loop'));
    await tick();
    equal(childIds(tree, 'cur'), ['c1'], 'the valid first cursor page commits');
    const loopLoad = tree.loadMore('cur');
    equal(server.last('cur').cursor, 'loop', 'the second page requests the returned cursor');
    server.resolveLast('cur', page(['c2'], 'loop'));
    await assert.rejects(loopLoad, /equals the cursor of this request/, 'a cursor echo is rejected');
    equal(tree.getLeaf('c2', true), undefined, 'the looping page is not committed');
    const loopRetry = tree.loadMore('cur');
    equal(server.last('cur').cursor, 'loop', 'the consumed-or-current cursor is retained for retry');
    server.resolveLast('cur', page(['c2'], null));
    await loopRetry;
    equal(childIds(tree, 'cur'), ['c1', 'c2'], 'the corrected retry commits both pages');
  } finally {
    tree.destroy();
    host.remove();
  }
});

// ---------------------------------------------------------------------------
// lifecycle: close/reopen cursor continuation, remove subtree invalidation,
// same-id rebuild isolation and destroy cleanup
// ---------------------------------------------------------------------------
scenario('lifecycle', async ({ check, equal }) => {
  const server = createPageServer();
  const { host, tree } = mountTree(server);
  try {
    // Close aborts the in-flight page, keeps committed pages and reuses the uncommitted cursor on reopen.
    tree.add({ id: 'lc', label: 'LC', lazy: true });
    tree.open('lc');
    equal(server.last('lc').cursor, null, 'open requests the first cursor');
    server.resolveLast('lc', page(['a1', 'a2'], 'c2'));
    await tick();
    equal(childIds(tree, 'lc'), ['a1', 'a2'], 'committed page survives on the branch');

    const pageTwo = tree.loadMore('lc');
    const pageTwoCall = server.last('lc');
    equal(pageTwoCall.cursor, 'c2', 'the next page uses c2');
    tree.close('lc');
    check(tree.getLeaf('lc').classList.contains('closed'), 'close restores the closed class');
    equal(tree.getLeaf('lc').getAttribute('aria-expanded'), 'false', 'closed lazy branch is aria-expanded=false');
    equal(tree.getLeaf('lc').getAttribute('aria-busy'), null, 'close clears busy');
    check(pageTwoCall.signal.aborted, 'close aborts the in-flight request signal');
    equal(await pageTwo, tree, 'a loadMore waiter resolves with the tree when close invalidates');
    equal(childIds(tree, 'lc'), ['a1', 'a2'], 'successful pages are retained after close');

    // The aborted request settles later: its result is silently dropped.
    pageTwoCall.d.resolve(page(['STALE'], null));
    await tick();
    equal(tree.getLeaf('STALE', true), undefined, 'the aborted page result never commits');

    tree.open('lc');
    equal(server.byId('lc').length, 3, 'reopen starts a continuation request');
    const reopenCall = server.last('lc');
    equal(reopenCall.cursor, 'c2', 'reopen continues with the never-committed cursor');
    check(!reopenCall.signal.aborted, 'the continuation gets a fresh signal');
    reopenCall.d.resolve(page(['b1'], null));
    await tick();
    equal(childIds(tree, 'lc'), ['a1', 'a2', 'b1'], 'the continued page commits after reopen');

    // Remove invalidates the node and every lazy descendant; waiters resolve and late pages are dropped.
    tree.add({ id: 'rm', label: 'RM', lazy: true });
    tree.add({ id: 'kid', label: 'Kid', lazy: true, parent: 'rm' });
    const rmLoad = tree.loadMore('rm');
    const kidLoad = tree.loadMore('kid');
    const rmCall = server.last('rm');
    const kidCall = server.last('kid');
    equal(rmCall.cursor, null);
    equal(kidCall.cursor, null);
    tree.remove('rm');
    equal(tree.getLeaf('rm', true), undefined, 'the removed node is gone');
    equal(tree.getLeaf('kid', true), undefined, 'the lazy descendant is removed together with its parent');
    check(rmCall.signal.aborted && kidCall.signal.aborted, 'both subtree requests are aborted');
    equal(await rmLoad, tree, 'removed node loadMore resolves the tree');
    equal(await kidLoad, tree, 'removed descendant loadMore resolves the tree');
    rmCall.d.resolve(page(['rm-old'], null));
    kidCall.d.resolve(page(['kid-old'], null));
    await tick();
    equal(tree.getLeaf('rm-old', true), undefined, 'old rm promise cannot write after removal');
    equal(tree.getLeaf('kid-old', true), undefined, 'old kid promise cannot write after removal');

    // Rebuilding the same id creates an isolated branch; the old promise still cannot write it.
    tree.add({ id: 'rm', label: 'RM rebuilt', lazy: true });
    const rebuildLoad = tree.loadMore('rm');
    const rebuildCall = server.last('rm');
    equal(rebuildCall.cursor, null, 'the rebuilt node starts from the first cursor');
    check(rebuildCall !== rmCall, 'the rebuilt branch owns a new request');
    rebuildCall.d.resolve(page(['rm-new'], null));
    equal(await rebuildLoad, tree, 'the rebuilt loadMore resolves the tree');
    await tick();
    equal(tree.getLeaf('rm-new', true) != null, true, 'the rebuilt node receives its own page');
    equal(tree.getParent('rm-new'), 'rm', 'the new page is attached to the rebuilt rm');
    equal(tree.getLeaf('rm-old', true), undefined, 'the old result still cannot reach the rebuilt node');

    // Destroy invalidates pending requests and never commits.
    const second = mountTree(server);
    const tree2 = second.tree;
    tree2.add({ id: 'dz', label: 'DZ', lazy: true });
    const destroyLoad = tree2.loadMore('dz');
    const dzCall = server.last('dz');
    tree2.destroy();
    equal(await destroyLoad, tree2, 'destroyed tree loadMore resolves its instance');
    check(dzCall.signal.aborted, 'destroy aborts pending requests');
    dzCall.d.resolve(page(['dz-new'], null));
    await tick();
    equal(tree2.getLeaf('dz', true), undefined, 'destroyed tree no longer owns nodes');
    equal(second.host.querySelector('ul.vtree'), null, 'the tree list is removed from the host');
    second.host.remove();
  } finally {
    tree.destroy();
    host.remove();
  }
});
