'use strict';

const { group } = require('../task_support/check.cjs');
const {
  loadMain,
  loadPreload,
  rendererFunctions,
  loadTransferCoordinator,
} = require('../task_support/lifecycle.cjs');

// ---------------------------------------------------------------- test host

/**
 * A deterministic clock for the main process: transfer deadlines are driven by
 * `advance(ms)` instead of wall time, so "five seconds without a ready" is a
 * synchronous step and repeated messages can never extend the deadline.
 */
function virtualClock() {
  let now = 0;
  const timers = new Map();
  let seq = 0;
  return {
    setTimeout: (fn, delay) => {
      const id = ++seq;
      timers.set(id, { fn, at: now + delay });
      return id;
    },
    clearTimeout: (id) => timers.delete(id),
    advance(ms) {
      now += ms;
      for (const [id, timer] of [...timers]) {
        if (timer.at <= now) {
          timers.delete(id);
          timer.fn();
        }
      }
    },
    now: () => now,
  };
}

let tabId = 0;
function makeTab({ path = null, text = '', saved = text } = {}) {
  const tab = {
    id: ++tabId,
    path,
    saved,
    text,
    previewScroll: 0,
    editorScroll: 0,
    staged: false,
    transferTicket: null,
  };
  tab.state = { doc: { toString: () => tab.text } };
  return tab;
}

/**
 * Build one renderer page: the production transfer/save/close declarations from
 * src/main.js, executed over a controllable tab model, talking to the real
 * preload bridge (and therefore the real main-process IPC handlers).
 *
 * The receiver's readiness report is held behind a gate so a test can assert the
 * "still preparing" state before it lets the renderer answer the main process.
 */
function makeRenderer(host, win) {
  const bridge = loadPreload(host, win);
  const realTransferReady = bridge.transferReady;
  const heldReady = [];
  bridge.transferReady = (payload) => heldReady.push(payload);

  const tabs = [];
  const stagingTabs = new Set();
  const pendingSaves = new Map();
  const lastWritten = new Map();
  const transfers = loadTransferCoordinator()();
  const model = { active: null, closing: false };

  const editor = {
    locked: false,
    setLocked(v) { this.locked = !!v; },
    // Mirrors the production Editor: the document text always lives behind the
    // state's doc, whether the tab was built here or by the real `newTab`.
    createState: (text) => ({ doc: { toString: () => text } }),
    getValue: () => (model.active
      ? (model.active.state?.doc ? model.active.state.doc.toString() : model.active.text)
      : ''),
  };
  const previewEditor = { enabled: false, setEnabled(v) { this.enabled = !!v; }, commit() {} };
  const preview = { setBasePath() {} };
  const activations = [];
  const flashMessages = [];

  const textOf = (tab) => {
    if (tab === model.active) return editor.getValue();
    return tab.state?.doc ? tab.state.doc.toString() : tab.text;
  };
  const isTabDirty = (tab) => textOf(tab) !== tab.saved;
  const nameOf = (tab) => (tab?.path ? tab.path.split(/[\\/]/).pop() : 'Untitled');
  const flash = (message) => flashMessages.push(message);

  const ctx = rendererFunctions(
    [
      'newTab', 'removeTab', 'discardTab', 'isTabBusy', 'closeTab',
      'detachTab', 'adoptTab', 'commitIncomingTransfer', 'finalizeTransfer',
      'cancelTransfer', 'visibleTabs', 'abortOutgoingForClose', 'confirmThenClose',
      'save', 'fileChangedOnDisk',
    ],
    {
      bridge,
      tabs,
      stagingTabs,
      pendingSaves,
      lastWritten,
      transfers,
      tabSeq: 0,
      editor,
      previewEditor,
      preview,
      settings: { wysiwyg: false },
      textOf,
      isTabDirty,
      nameOf,
      flash,
      activateTab: (tab) => { model.active = tab; activations.push(tab); },
      renderTabs() {},
      refreshChrome() {},
      refreshCounts() {},
      reloadTab: (tab, content) => { tab.text = content; tab.saved = content; },
    },
  );
  // Object spread would have copied these values once; define them as live
  // accessors so the production functions always see the current tab/closing.
  Object.defineProperty(ctx.context, 'active', {
    get: () => model.active, set: (v) => { model.active = v; }, configurable: true,
  });
  Object.defineProperty(ctx.context, 'closing', {
    get: () => model.closing, set: (v) => { model.closing = v; }, configurable: true,
  });

  bridge.onTabAdopt((payload) => ctx.call('adoptTab', payload));
  bridge.onTransferCommit((payload) => ctx.call('commitIncomingTransfer', payload));
  bridge.onTransferFinalize((payload) => ctx.call('finalizeTransfer', payload));
  bridge.onTransferCancel((payload) => ctx.call('cancelTransfer', payload));

  return {
    bridge, ctx, tabs, stagingTabs, pendingSaves, lastWritten, transfers, model,
    editor, previewEditor, activations, flashMessages, heldReady,
    /** Let every readiness report the renderer has staged so far reach main. */
    flushReady() {
      const queued = heldReady.splice(0, heldReady.length);
      for (const payload of queued) realTransferReady(payload);
    },
    /** Send one readiness report immediately, with the real instance id attached. */
    sendReady(ticket) { realTransferReady({ ticket }); },
    addTab(spec) { const tab = makeTab(spec); tabs.push(tab); return tab; },
    textOf, isTabDirty, nameOf,
    isTabBusy: (tab) => ctx.call('isTabBusy', tab),
    /** Change a tab's text the way an edit would: behind its editor state. */
    setText(tab, value) { tab.text = value; tab.state = editor.createState(value); },
    visible: () => tabs.filter((t) => !stagingTabs.has(t)),
  };
}

/** Two renderer pages (source + existing target) over one real main process. */
function makeWorld() {
  const clock = virtualClock();
  const host = loadMain({ setTimeout: clock.setTimeout, clearTimeout: clock.clearTimeout });
  const sourceWin = host.createWindow();
  const targetWin = host.createWindow();
  sourceWin.bounds = { x: 0, y: 0, width: 100, height: 100 };
  targetWin.bounds = { x: 100, y: 100, width: 600, height: 500 };
  targetWin.focus();
  const source = makeRenderer(host, sourceWin);
  const target = makeRenderer(host, targetWin);
  return { clock, host, sourceWin, targetWin, source, target };
}

const DROP_ON_TARGET = { x: 200, y: 200 };
const DROP_IN_EMPTY = { x: 1500, y: 800 };

// ============================================================== TransferSuccess

group('TransferSuccess', async (check) => {
  // 1. An acknowledged move into an existing window keeps the source until the
  //    receiver has staged and the main process has committed exactly once.
  {
    const { source, target } = makeWorld();
    const tab = source.addTab({ path: '/docs/shared.md', text: 'edited', saved: 'old' });
    source.model.active = tab;
    const other = source.addTab({ path: '/docs/keep.md', text: 'kept', saved: 'kept' });

    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    const ticket = tab.transferTicket;
    check(typeof ticket === 'string' && ticket.length > 0, 'main process returned a ticket');
    check(source.tabs.includes(tab), 'source tab still present while preparing');
    check(source.editor.locked === true, 'source document is locked while preparing');
    check(target.stagingTabs.size === 1, 'receiver holds one invisible staging tab');
    check(target.visible().length === 0, 'staged document is not a visible tab yet');
    check(target.textOf(target.tabs[0]) === 'edited' && target.tabs[0].saved === 'old',
      'staged tab carries content and saved baseline with the document');
    check(target.model.active !== target.tabs[0], 'staged tab is not an editable active tab');
    check(target.heldReady.length === 1, 'the receiver prepared exactly one readiness report');

    // Release the readiness report: the main process verifies sender + instance,
    // commits once, finalizes the source and publishes the target.
    target.flushReady();
    check(!source.tabs.includes(tab), 'source removed only after the commit/finalize');
    check(source.tabs.includes(other), 'the other source tab is untouched');
    check(target.stagingTabs.size === 0, 'staging tab was published');
    check(target.visible().length === 1, 'receiver now shows one real tab');
    check(target.model.active === target.tabs[0], 'target published tab becomes active');
    check(target.tabs[0].path === '/docs/shared.md', 'path travels with the document');
    check(target.textOf(target.tabs[0]) === 'edited' && target.tabs[0].saved === 'old',
      'content and saved baseline arrive intact');
    check(source.editor.locked === false || source.model.active !== tab,
      'the lock no longer applies once the source tab is gone');
  }

  // 2. A brand-new window receives nothing until it has loaded; once it loads,
  //    the same acknowledgement flow runs and the empty window stays open.
  {
    const { clock, host, source } = makeWorld();
    const tab = source.addTab({ path: null, text: 'draft', saved: '' });
    source.addTab({ path: '/docs/companion.md', text: 'companion', saved: 'companion' });
    source.model.active = tab;
    const before = host.instances.length;

    await source.ctx.call('detachTab', tab, DROP_IN_EMPTY);
    const newWin = host.instances[host.instances.length - 1];
    check(host.instances.length === before + 1, 'dropping on empty space opens a window');
    check(newWin.messages.filter((m) => m.channel === 'tab:adopt').length === 0,
      'nothing is delivered before did-finish-load');
    check(source.tabs.includes(tab), 'source waits while the new window loads');

    // The preload (and therefore its renderer instance) exists before the load
    // event in the real app; attach it, then signal the finished load.
    const fresh = makeRenderer(host, newWin);
    newWin.webContents.emit('did-finish-load');
    check(newWin.messages.some((m) => m.channel === 'tab:adopt'),
      'document delivered after did-finish-load');
    check(fresh.stagingTabs.size === 1, 'new window staged the document invisibly');
    check(source.tabs.includes(tab), 'source still present while the new window prepares');

    fresh.flushReady();
    check(!newWin.dead, 'the new window stays open through a successful move');
    check(!source.tabs.includes(tab), 'source released once the new window committed');
    check(fresh.model.active === fresh.tabs[0], 'new window makes the moved tab active');
    clock.advance(6000); // well past the deadline: nothing should fire post-commit
    check(!source.tabs.includes(tab), 'no late timeout resurrects the moved document');
  }

  // 3. A window's lone tab cannot be split into a new window on empty space.
  {
    const { host, source } = makeWorld();
    const lone = source.addTab({ path: '/only.md', text: 'solo', saved: 'solo' });
    source.model.active = lone;
    const windowsBefore = host.instances.length;
    const result = await source.ctx.call('detachTab', lone, DROP_IN_EMPTY);
    check(result === false, 'detaching the only tab into empty space is refused');
    check(host.instances.length === windowsBefore, 'no window was created for a lone tab');
    check(source.tabs.includes(lone), 'lone tab stays put');
  }

  // 4. Repeated preparation and repeated confirmation cannot duplicate work.
  {
    const { targetWin, source, target } = makeWorld();
    const tab = source.addTab({ path: '/docs/once.md', text: 'once', saved: 'once' });
    source.model.active = tab;
    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    const ticket = tab.transferTicket;

    // A second delivery of the same ticket builds no second tab.
    const adoptMsg = targetWin.messages.find((m) => m.channel === 'tab:adopt');
    target.ctx.call('adoptTab', adoptMsg.args[0]);
    target.ctx.call('adoptTab', adoptMsg.args[0]);
    check(target.tabs.length === 1, 'duplicate adopt does not create a second tab');

    // A second readiness report and a second commit publish nothing extra.
    target.flushReady();
    target.sendReady(ticket); // duplicate, after the ticket has already committed
    check(targetWin.messages.filter((m) => m.channel === 'tab:transfer-commit').length === 1,
      'duplicate readiness produces only one commit');
    target.ctx.call('commitIncomingTransfer', { ticket });
    check(target.visible().length === 1, 'duplicate commit publishes the tab only once');
  }

  // 5. A same-path document with different content is always an independent tab.
  {
    const { source, target } = makeWorld();
    target.addTab({ path: '/docs/dup.md', text: 'version A', saved: 'version A' });
    const tab = source.addTab({ path: '/docs/dup.md', text: 'version B', saved: 'version B' });
    source.model.active = tab;
    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    target.flushReady();
    check(target.tabs.length === 2, 'no path-based merge: a second independent tab is created');
    const texts = target.tabs.map((t) => target.textOf(t)).sort();
    check(texts[0] === 'version A' && texts[1] === 'version B',
      'the divergent copy keeps its own content');
    check(target.tabs.every((t) => t.path === '/docs/dup.md'), 'both tabs independently hold the path');
  }
});

// ============================================================== TransferFailure

group('TransferFailure', async (check) => {
  // 1. The five-second deadline cancels the move and keeps the source whole; a
  //    confirmation arriving afterwards cannot move the document any more.
  {
    const { clock, targetWin, source, target } = makeWorld();
    const tab = source.addTab({ path: '/docs/slow.md', text: 'unsaved words', saved: 'baseline' });
    tab.state.selection = { anchor: 7 };
    source.model.active = tab;
    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    const ticket = tab.transferTicket;

    clock.advance(4999);
    check(source.tabs.includes(tab), 'source retained just before the deadline');
    check(target.stagingTabs.size === 1, 'receiver still staging just before the deadline');
    clock.advance(1);
    check(source.tabs.includes(tab), 'source still present after the timeout fires');
    check(target.stagingTabs.size === 0, 'staging is discarded on timeout');
    check(target.tabs.length === 0, 'receiver holds no tab for the cancelled move');
    check(tab.path === '/docs/slow.md' && tab.text === 'unsaved words' && tab.saved === 'baseline',
      'path, text and saved baseline are all retained');
    check(source.isTabDirty(tab), 'dirty state is retained after timeout');
    check(tab.state.selection.anchor === 7, 'selection state is retained');
    check(source.editor.locked === false, 'source document is editable again');
    check(source.flashMessages.some((m) => /cancel/i.test(m)), 'cancellation is surfaced in the UI');

    // A late, otherwise-valid confirmation must not hand the document over.
    target.sendReady(ticket);
    check(source.tabs.includes(tab), 'late ready after timeout does not remove the source');
    check(target.tabs.length === 0, 'late ready after timeout does not publish a tab');
    check(targetWin.messages.filter((m) => m.channel === 'tab:transfer-commit').length === 0,
      'main process never committed the expired ticket');
  }

  // 2. An active rejection by the receiver cancels the move.
  {
    const { source, target } = makeWorld();
    const tab = source.addTab({ path: '/docs/r.md', text: 'reject me', saved: 'reject me' });
    source.model.active = tab;
    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    const ticket = tab.transferTicket;
    target.bridge.transferReject({ ticket, reason: 'busy' });
    check(source.tabs.includes(tab), 'rejected move keeps the source tab');
    check(target.stagingTabs.size === 0 && target.tabs.length === 0, 'receiver drops its staging');
    check(tab.text === 'reject me' && tab.saved === 'reject me', 'source content is intact');
    check(source.editor.locked === false, 'source is unlocked after rejection');
  }

  // 2b. Cancelling a move started from a non-active tab restores the tab that
  //     was active before the move, rather than leaving focus on nothing.
  {
    const { source, target } = makeWorld();
    const activeTab = source.addTab({ path: '/docs/active.md', text: 'active', saved: 'active' });
    const moved = source.addTab({ path: '/docs/moved.md', text: 'moved', saved: 'moved' });
    source.model.active = activeTab; // the dragged tab is not the active one
    await source.ctx.call('detachTab', moved, DROP_ON_TARGET);
    check(source.editor.locked === false, 'the visible (other) tab is not locked');
    check(source.isTabBusy(moved), 'the dragged non-active tab is still frozen');
    target.bridge.transferReject({ ticket: moved.transferTicket });
    check(source.tabs.includes(moved), 'the non-active source tab is retained');
    check(source.model.active === activeTab, 'the previously active tab is restored on cancel');
    check(!source.isTabBusy(moved), 'the moved tab is unfrozen after cancellation');
  }

  // 3. The target window closing, a reload, or a crash all cancel cleanly.
  {
    const world = makeWorld();
    const { host, targetWin, source, target } = world;
    const tab = source.addTab({ path: '/docs/c.md', text: 'crash', saved: 'crash' });
    source.model.active = tab;
    const resident = target.addTab({ path: '/docs/resident.md', text: 'resident', saved: 'resident' });
    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);

    targetWin.destroy(); // receiver window closed mid-preparation
    check(source.tabs.includes(tab), 'target close keeps the source tab');
    check(tab.saved === 'crash' && tab.text === 'crash', 'source bytes survive target close');
    check(target.tabs.includes(resident), 'existing target tabs are not modified');

    // Reload of a fresh new-window target created just for the move.
    const tab2 = source.addTab({ path: '/docs/rl.md', text: 'reload', saved: 'reload' });
    source.addTab({ path: '/docs/companion2.md', text: 'companion2', saved: 'companion2' });
    await source.ctx.call('detachTab', tab2, DROP_IN_EMPTY);
    const reloadWin = host.instances[host.instances.length - 1];
    const reloadRenderer = makeRenderer(host, reloadWin);
    reloadWin.webContents.emit('did-finish-load');
    check(reloadRenderer.stagingTabs.size === 1, 'the new window staged before the reload');
    reloadWin.webContents.emit('did-start-loading'); // a second load = reload
    check(reloadWin.dead, 'the empty new window for the failed move is closed');
    check(source.tabs.includes(tab2), 'reload keeps the source tab');

    // Renderer crash on an existing target window.
    const world2 = makeWorld();
    const tab3 = world2.source.addTab({ path: '/docs/g.md', text: 'gone', saved: 'gone' });
    world2.source.model.active = tab3;
    const resident2 = world2.target.addTab({ path: '/docs/r2.md', text: 'r2', saved: 'r2' });
    await world2.source.ctx.call('detachTab', tab3, DROP_ON_TARGET);
    world2.targetWin.webContents.emit('render-process-gone');
    check(world2.source.tabs.includes(tab3), 'crash keeps the source tab');
    check(!world2.targetWin.dead, 'an existing target window is not closed on crash');
    check(world2.target.tabs.includes(resident2), 'the existing target keeps its own tabs');
    check(tab3.saved === 'gone' && tab3.text === 'gone', 'source content survives the crash');

    // The source renderer crashing or reloading aborts the move too; the
    // receiver staging is torn down and the existing target window stays open.
    const world3 = makeWorld();
    const tab4 = world3.source.addTab({ path: '/docs/sg.md', text: 'source-crash', saved: 'source-crash' });
    world3.source.model.active = tab4;
    const resident3 = world3.target.addTab({ path: '/docs/r3.md', text: 'r3', saved: 'r3' });
    await world3.source.ctx.call('detachTab', tab4, DROP_ON_TARGET);
    world3.sourceWin.webContents.emit('render-process-gone');
    check(world3.target.stagingTabs.size === 0, 'a source crash tears down receiver staging');
    check(world3.target.tabs.includes(resident3) && !world3.targetWin.dead,
      'the existing target window and its own tabs are untouched');

    const world4 = makeWorld();
    const tab5 = world4.source.addTab({ path: '/docs/sr.md', text: 'source-reload', saved: 'source-reload' });
    world4.source.model.active = tab5;
    await world4.source.ctx.call('detachTab', tab5, DROP_ON_TARGET);
    world4.sourceWin.webContents.emit('did-start-loading'); // the source page reloaded
    check(world4.target.stagingTabs.size === 0, 'a source reload tears down receiver staging');
    check(!world4.targetWin.dead, 'the existing target survives a source reload');
  }

  // 4. A failed new window (load failure) closes; the source is untouched.
  {
    const { host, source } = makeWorld();
    const tab = source.addTab({ path: '/docs/f.md', text: 'fail-load', saved: 'fail-load' });
    source.addTab({ path: '/docs/companion3.md', text: 'companion3', saved: 'companion3' });
    await source.ctx.call('detachTab', tab, DROP_IN_EMPTY);
    const win = host.instances[host.instances.length - 1];
    makeRenderer(host, win);
    win.webContents.emit('did-fail-load');
    check(win.dead, 'the failed empty window is closed');
    check(source.tabs.includes(tab), 'source retained after load failure');
    check(tab.saved === 'fail-load' && tab.path === '/docs/f.md', 'source baseline and path retained');
  }

  // 5. Replies from the wrong window or an old renderer instance never advance
  //    the operation; the main process only trusts event.sender.
  {
    const { host, sourceWin, targetWin, source, target } = makeWorld();
    const tab = source.addTab({ path: '/docs/auth.md', text: 'auth', saved: 'auth' });
    source.model.active = tab;
    await source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    const ticket = tab.transferTicket;

    // A different web contents claims the ticket (the payload carries no window
    // id at all — sender identity is checked in the main process).
    host.send('tab:transfer-ready', sourceWin.webContents,
      { ticket, instance: source.bridge.instanceId });
    check(targetWin.messages.filter((m) => m.channel === 'tab:transfer-commit').length === 0,
      'a ready from the source window cannot commit');
    check(source.tabs.includes(tab), 'source retained after a wrong-sender reply');

    // The correct window but a stale/unknown renderer instance id.
    host.send('tab:transfer-ready', targetWin.webContents,
      { ticket, instance: 'renderer-some-old-instance' });
    check(targetWin.messages.filter((m) => m.channel === 'tab:transfer-commit').length === 0,
      'a ready from an old renderer instance cannot commit');
    check(source.tabs.includes(tab), 'source retained after an old-instance reply');

    // The genuine receiver still can complete it.
    target.flushReady();
    check(!source.tabs.includes(tab), 'the legitimate receiver still completes the move');
  }

  // 6. Closing the source window aborts the move first, then runs the ordinary
  //    unsaved-changes flow — never a forced destroy.
  {
    const { source, target } = makeWorld();
    const busy = source.addTab({ path: '/docs/busy.md', text: 'dirty text', saved: 'clean' });
    source.model.active = busy;
    await source.ctx.call('detachTab', busy, DROP_ON_TARGET);
    check(source.transfers.outgoing.size === 1, 'one outgoing move is registered');

    await source.ctx.call('abortOutgoingForClose');
    check(source.transfers.outgoing.size === 0, 'closing aborts the outgoing move first');
    check(source.tabs.includes(busy), 'the source document remains owned by its tab');
    check(source.editor.locked === false, 'the document is unlocked for the close prompt');
    check(target.stagingTabs.size === 0, 'the receiver staging was torn down');

    // The normal prompt path runs afterwards and only closes when every dirty
    // tab has been answered for; a cancel leaves the window alive.
    source.bridge.confirmClose = async () => 'cancel';
    await source.ctx.call('confirmThenClose');
    check(source.model.closing === false, 'cancelling the prompt keeps the window open');
    source.bridge.confirmClose = async () => 'discard';
    await source.ctx.call('confirmThenClose');
    check(source.model.closing === true, 'answering the prompts closes through the normal path');
  }
});

// ================================================================ SaveIsolation

group('SaveIsolation', async (check) => {
  // 1. The save receipt is applied to the tab that requested it, even after the
  //    user switches to another tab while the write/dialog is in flight.
  {
    const { source } = makeWorld();
    const a = source.addTab({ path: '/docs/a.md', text: 'written-a', saved: 'old-a' });
    const b = source.addTab({ path: '/docs/b.md', text: 'written-b', saved: 'old-b' });
    source.model.active = a;

    let resolveSave;
    source.bridge.save = () => new Promise((resolve) => { resolveSave = resolve; });
    const saving = source.ctx.call('save');
    check(source.pendingSaves.has(a), 'the save is tracked against tab a');

    source.model.active = b; // switch tabs while waiting
    resolveSave({ path: '/docs/a.md' });
    const ok = await saving;

    check(ok === true, 'the save resolves successfully');
    check(a.path === '/docs/a.md' && a.saved === 'written-a',
      'receipt updates the requesting tab path and saved baseline');
    check(b.path === '/docs/b.md' && b.saved === 'old-b',
      'the now-active tab is not touched by the other tab receipt');
    check(!source.pendingSaves.has(a), 'the in-flight entry is cleared');
    check(source.lastWritten.get('/docs/a.md') === 'written-a',
      'lastWritten records the bytes actually written');
  }

  // 2. `saved` is exactly the written content; text typed while waiting stays
  //    dirty instead of being silently marked as saved.
  {
    const { source } = makeWorld();
    const tab = source.addTab({ path: '/docs/e.md', text: 'v1', saved: 'v0' });
    source.model.active = tab;
    let resolveSave;
    source.bridge.save = () => new Promise((resolve) => { resolveSave = resolve; });
    const saving = source.ctx.call('save');

    source.setText(tab, 'v1 plus typing'); // edits made during the write
    resolveSave({ path: '/docs/e.md' });
    await saving;

    check(tab.saved === 'v1', 'saved baseline is the content that was written, not the newer text');
    check(source.isTabDirty(tab), 'text typed while waiting remains dirty');
  }

  // 3. A cancelled Save As (null result) fails the save and changes nothing.
  {
    const { source } = makeWorld();
    const tab = source.addTab({ path: null, text: 'draft', saved: '' });
    source.model.active = tab;
    source.bridge.saveAs = async () => null; // dialog cancelled
    const ok = await source.ctx.call('save', { as: true });
    check(ok === false, 'a cancelled Save As reports failure');
    check(tab.path === null && tab.saved === '', 'the tab keeps its original path and baseline');
    check(source.pendingSaves.size === 0, 'no in-flight save lingers after cancellation');
  }

  // 4. A transfer waits for an in-flight save; a failed save ends the move and
  //    keeps the source tab in place.
  {
    const { source } = makeWorld();
    const tab = source.addTab({ path: '/docs/w.md', text: 'w', saved: 'w' });
    source.model.active = tab;
    let resolveSave;
    source.bridge.save = () => new Promise((resolve) => { resolveSave = resolve; });
    const saving = source.ctx.call('save');

    let detachReturned = false;
    const detaching = source.ctx.call('detachTab', tab, DROP_ON_TARGET).then((r) => {
      detachReturned = true;
      return r;
    });
    check(detachReturned === false, 'the transfer does not start while the save is pending');
    check(source.transfers.outgoing.size === 0, 'no ticket is taken while saving');

    resolveSave(null); // write failed
    const moved = await detaching;
    await saving;
    check(moved === false, 'a failed save ends the transfer without moving the tab');
    check(source.tabs.includes(tab), 'the source tab is retained after save failure');
    check(source.transfers.outgoing.size === 0, 'no outgoing transfer remains');
  }

  // 5. A Save As cancellation likewise aborts a waiting transfer.
  {
    const { source } = makeWorld();
    const tab = source.addTab({ path: null, text: 'd', saved: '' });
    source.model.active = tab;
    let resolveAs;
    source.bridge.saveAs = () => new Promise((resolve) => { resolveAs = resolve; });
    const saving = source.ctx.call('save', { as: true });
    const detaching = source.ctx.call('detachTab', tab, DROP_ON_TARGET);
    resolveAs(null); // user cancelled Save As
    const moved = await detaching;
    await saving;
    check(moved === false, 'a cancelled Save As aborts the waiting transfer');
    check(source.tabs.includes(tab) && tab.path === null, 'untitled tab stays untitled and in place');
  }

  // 6. While one tab is mid-transfer, the other tabs in the same window can
  //    still be edited and saved; the frozen tab cannot save, close or re-drag.
  {
    const { source } = makeWorld();
    const busy = source.addTab({ path: '/docs/busy.md', text: 'frozen', saved: 'frozen' });
    const free = source.addTab({ path: '/docs/free.md', text: 'free', saved: 'free' });
    source.model.active = busy;
    await source.ctx.call('detachTab', busy, DROP_ON_TARGET);
    check(source.isTabBusy(busy) === true, 'busy tab reports its frozen state');

    // Frozen tab: save and close refused, and a second drag cannot start.
    check(await source.ctx.call('save', { tab: busy }) === false, 'saving the frozen tab is refused');
    check(await source.ctx.call('closeTab', busy) === false, 'closing the frozen tab is refused');
    check(await source.ctx.call('detachTab', busy, DROP_ON_TARGET) === false,
      'starting a second transfer on the frozen tab is refused');

    // Other tab keeps working and saves through the real bridge.
    source.model.active = free;
    source.bridge.save = async () => ({ path: '/docs/free.md' });
    check(await source.ctx.call('save', { tab: free }) === true, 'the other tab can still save');
    check(free.saved === 'free', 'the other tab save receipt is applied normally');
    source.setText(free, 'edited freely');
    check(source.isTabDirty(free), 'the other tab remains fully editable');
  }

  // 7. A disk change on a shared path must never mark an unsaved divergent copy
  //    as saved, and never touches staging or frozen tabs.
  {
    const { source, target } = makeWorld();
    const local = source.addTab({ path: '/docs/shared.md', text: 'my unsaved version', saved: 'on-disk-v1' });
    source.model.active = local;
    source.ctx.call('fileChangedOnDisk', '/docs/shared.md', 'on-disk-v2');
    check(local.saved === 'on-disk-v1', 'a same-path disk event does not re-baseline the unsaved copy');
    check(source.isTabDirty(local), 'the divergent unsaved copy stays dirty');
    check(source.flashMessages.some((m) => /kept/i.test(m)), 'the user is told their version is kept');

    // A clean tab whose text matches the new content follows the file normally.
    const clean = source.addTab({ path: '/docs/clean.md', text: 'on-disk-v2', saved: 'on-disk-v2' });
    source.ctx.call('fileChangedOnDisk', '/docs/clean.md', 'on-disk-v2');
    check(clean.saved === 'on-disk-v2', 'matching content still reconciles against the disk event');

    // Frozen and staging tabs are left alone by disk events.
    const busy = source.addTab({ path: '/docs/locked.md', text: 'locked text', saved: 'locked text' });
    source.model.active = busy;
    await source.ctx.call('detachTab', busy, DROP_ON_TARGET);
    source.ctx.call('fileChangedOnDisk', '/docs/locked.md', 'something else');
    check(busy.saved === 'locked text' && busy.text === 'locked text',
      'a frozen tab is not modified by a disk change');
    check(target.stagingTabs.size === 1, 'the receiver staging is unaffected by disk events');
  }
});
