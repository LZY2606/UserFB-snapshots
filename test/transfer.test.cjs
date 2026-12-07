'use strict';
const { group } = require('../task_support/check.cjs');
const L = require('../task_support/lifecycle.cjs');

// The production declarations the scenarios drive. Everything below exercises
// the real main-process registrations, the real preload bridge and these real
// renderer functions; only the host's windows, clocks and dialogs are supplied.
const RENDERER_FUNCS = [
  'transferState', 'isTabTransferring', 'pauseTransferTab', 'resumeTransferTab',
  'makeTransferPage', 'installTransferPage', 'detachTab', 'onTransferSourceMessage',
  'onTransferBegin', 'onTransferCommit', 'onTransferCancel', 'save', 'closeTab',
  'fileChangedOnDisk', 'isTabDirty',
];

/** A controllable clock, injected into the main process and renderers. */
function makeClock() {
  const timers = new Map();
  let now = 0;
  let nextId = 1;
  return {
    now: () => now,
    setTimeout(fn, ms = 0) {
      const id = nextId++;
      timers.set(id, { id, at: now + Number(ms), fn });
      return id;
    },
    clearTimeout(id) {
      timers.delete(id);
    },
    advance(ms) {
      const target = now + ms;
      for (let guard = 0; guard < 100000; guard++) {
        let pick = null;
        for (const timer of timers.values()) {
          if (timer.at > target) continue;
          if (!pick || timer.at < pick.at || (timer.at === pick.at && timer.id < pick.id)) pick = timer;
        }
        if (!pick) break;
        timers.delete(pick.id);
        now = pick.at;
        pick.fn();
      }
      now = target;
    },
    pending: () => timers.size,
  };
}

async function flush(times = 10) {
  for (let i = 0; i < times; i++) await Promise.resolve();
}

let idSeq = 100;
const nextTabId = () => ++idSeq;

/**
 * One window's renderer: a tab model the production functions mutate, a real
 * preload bridge over that webContents, and the production renderer functions
 * wired to the channels the boot code subscribes to.
 *
 * `holdReady` keeps the receiving half from confirming a staged document until
 * the test releases it, so the "still preparing" state can be inspected.
 */
function makeRig(host, win, clock, { tabs = [], active = null, holdReady = false } = {}) {
  const model = { tabs, active, floors: [], flashes: [], readOnly: false, readyCalls: [] };
  let rig;
  const bridge = L.loadPreload(host, win);
  const textOf = (tab) => (tab ? tab.content : '');
  const nameOf = (tab) => (!tab ? 'Untitled' : tab.path ? tab.path.split(/[\\/]/).pop() : 'Untitled');
  const isTabDirty = (tab) => !tab || textOf(tab) !== tab.saved;

  const editor = {
    setReadOnly(value) {
      model.readOnly = !!value;
    },
    createState(text) {
      return { text };
    },
    setState() {},
    setValue(value) {
      if (model.active) model.active.content = value;
    },
    getValue: () => textOf(model.active),
    stats: () => ({ words: 0, chars: textOf(model.active).length, lines: 1 }),
    focus() {},
    goToLine() {},
    topLine: () => 1,
    scrollToLine() {},
  };
  const previewEditor = {
    commit() {},
    setEnabled(value) {
      model.wysiwygEnabled = !!value;
    },
  };
  const preview = { setBasePath() {}, invalidate() {}, render() {}, syncAtomic() {}, scrollToLine() {}, topLine: () => 1 };

  function setActive(tab) {
    model.active = tab;
    if (rig) rig.context.active = tab;
    const moving = !!tab && (!!tab.transferTicket || !!tab.transferPending);
    editor.setReadOnly(moving);
  }
  function removeTab(tab) {
    const index = tabs.indexOf(tab);
    if (index < 0) return false;
    tabs.splice(index, 1);
    if (model.active === tab) setActive(tabs[Math.min(index, tabs.length - 1)] ?? null);
    return true;
  }
  function newTab({ path = null, content = '', activate = true } = {}) {
    const tab = { id: nextTabId(), path, content, saved: content };
    tabs.push(tab);
    if (activate) setActive(tab);
    return tab;
  }
  function loadDocument(path, content) {
    if (!model.active) return newTab({ path, content });
    model.active.path = path;
    model.active.content = content;
    model.active.saved = content;
    return model.active;
  }
  const isEmptyTab = (tab) => !!tab && !tab.path && textOf(tab) === '';
  const renderTabs = () => {
    const list = tabs.map((tab) => ({
      id: tab.id,
      name: nameOf(tab),
      path: tab.path,
      dirty: isTabDirty(tab),
      moving: !!(tab.transferTicket || tab.transferPending),
    }));
    model.lastStrip = { list, activeId: model.active?.id ?? null };
  };

  const bindings = {
    bridge,
    tabs,
    editor,
    previewEditor,
    preview,
    settings: { wysiwyg: false },
    textOf,
    nameOf,
    isTabDirty,
    isEmptyTab,
    newTab,
    loadDocument,
    activateTab: setActive,
    removeTab,
    renderTabs,
    flash: (message) => model.flashes.push(message),
    refreshChrome() {},
    refreshCounts() {},
    lastWritten: new Map(),
    reloadTab(tab, content) {
      tab.content = content;
      tab.saved = content;
    },
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
  };

  rig = L.rendererFunctions(RENDERER_FUNCS, bindings);
  rig.context.active = model.active;
  if (model.active) model.readOnly = !!model.active.transferTicket || !!model.active.transferPending;

  // The receiving half's confirmation is held until the test lets it go, so
  // "asked but not yet accepted" is observable and each step is controlled.
  const gate = { hold: holdReady, pending: [] };
  const hostReady = bridge.transferReady;
  model.readyCalls = model.readyCalls ?? [];
  bridge.transferReady = (message) => {
    model.readyCalls.push(message);
    gate.pending.push(message);
    if (gate.hold) return Promise.resolve(false);
    return hostReady(message);
  };

  function wireSource() {
    bridge.onTabTransferSource((message) => rig.call('onTransferSourceMessage', message));
  }
  function wireReceiver() {
    bridge.onTabTransferBegin((message) => rig.call('onTransferBegin', message));
    bridge.onTabTransferCommit((message) => rig.call('onTransferCommit', message));
    bridge.onTabTransferCancel((message) => rig.call('onTransferCancel', message));
  }
  function wire() {
    wireSource();
    wireReceiver();
  }
  async function confirmReady() {
    gate.hold = false;
    const messages = gate.pending.splice(0);
    let last = false;
    for (const message of messages) last = await hostReady(message);
    return last;
  }
  async function acceptAll() {
    await confirmReady();
  }

  return {
    bridge,
    model,
    tabs,
    rig,
    wire,
    wireSource,
    wireReceiver,
    confirmReady,
    acceptAll,
    setActive,
    removeTab,
    newTab,
    editor,
    installPage: () => rig.call('installTransferPage', bridge),
    stageBegin: (message) => rig.call('onTransferBegin', message),
    transferState: () => rig.context.transferState(),
    save: (options) => rig.call('save', options),
    closeTab: (tab) => rig.call('closeTab', tab),
    fileChanged: (path, content) => rig.call('fileChangedOnDisk', path, content),
    lastMessage(channel) {
      for (let i = win.messages.length - 1; i >= 0; i--) {
        if (win.messages[i].channel === channel) return win.messages[i];
      }
      return null;
    },
    allMessages: (channel) => win.messages.filter((message) => message.channel === channel),
  };
}

function makeWorld() {
  const clock = makeClock();
  const host = L.loadMain({ setTimeout: clock.setTimeout, clearTimeout: clock.clearTimeout });
  const source = host.createWindow();
  const target = host.createWindow();
  source.bounds = { x: 800, y: 100, width: 500, height: 400 };
  target.bounds = { x: 100, y: 100, width: 500, height: 400 };
  target.focus();
  return { clock, host, source, target };
}

/** Build both window rigs; the target holds readiness so a test can inspect it. */
function makePair(options = {}) {
  const world = makeWorld();
  const { clock, host, source, target } = world;
  const sourceTabs = options.sourceTabs ?? [
    { id: 7, path: '/docs/shared.md', content: 'edited', saved: 'old' },
    { id: 8, path: '/docs/second.md', content: 'second', saved: 'second' },
  ];
  const targetTabs = options.targetTabs ?? [
    { id: 20, path: '/docs/incoming-target.md', content: 'own', saved: 'own' },
  ];
  const sourceRig = makeRig(host, source, clock, {
    tabs: sourceTabs, active: options.sourceActive ?? sourceTabs[0],
  });
  sourceRig.wireSource();
  sourceRig.installPage();
  const targetRig = makeRig(host, target, clock, {
    tabs: targetTabs, active: targetTabs[0], holdReady: true,
  });
  targetRig.installPage();
  return { ...world, sourceRig, targetRig, sourceTabs, targetTabs };
}

const DROP_ON_TARGET = { x: 300, y: 300 };
const DROP_NOTHING = { x: 1500, y: 700 };

const windowCountWithoutTarget = (host, sourceWin, targetWin) =>
  host.instances.filter((win) => win !== sourceWin && win !== targetWin).length;

// ---------------------------------------------------------------------------
// 1. A move only hands the document over after the receiver has accepted it.

group('TransferSuccess', async (check) => {
  {
    // The source tab survives until the target reports readiness, then goes
    // exactly once, and the target publishes exactly once.
    const { host, sourceRig, targetRig, sourceTabs, targetTabs } = makePair();
    const tab = sourceTabs[0];
    targetRig.wireReceiver();
    const moved = await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin');

    check(moved === true, 'detach starts a pending transfer');
    check(begin !== null, 'an existing target under the pointer is asked to stage');
    check(!!begin.args[0].ticket, 'the request carries a main-process ticket');
    check(targetRig.tabs.length === 1, 'nothing is installed before the receiver confirms');
    check(sourceRig.tabs.includes(tab), 'the source tab is still present before confirmation');
    check(sourceRig.tabs.length === 2, 'the source tab was not removed early');
    check(!!tab.transferTicket, 'the source tab is marked as moving');
    check(sourceRig.model.readOnly === true, 'the source editor is paused while preparing');
    check(sourceRig.model.lastStrip.list.some((entry) => entry.id === tab.id && entry.moving),
      'the preparing tab is visibly marked in the strip');
    check(sourceRig.model.flashes.some((message) => /Moving/.test(message)),
      'preparation is announced');
    check(sourceRig.model.readyCalls.length === 0, 'the source does not stage its own document');

    // Only now does the receiver accept the staged document.
    await targetRig.confirmReady();
    check(sourceRig.tabs.includes(tab) === false, 'the source tab is removed after confirmation');
    check(targetRig.lastMessage('tab:transfer-commit') !== null, 'the commit reaches the target');
    check(host.instances.length === 2, 'no extra window was opened for an existing target');
    check(targetRig.tabs.length === 2, 'the target gained one tab, no merge with its own document');
    check(targetRig.tabs[0].content === 'own', 'the target original tab is untouched');
    const added = targetRig.tabs[targetRig.tabs.length - 1];
    check(added.path === '/docs/shared.md', 'the document moved with its path');
    check(added.content === 'edited', 'the document moved with its unsaved text');
    check(added.saved === 'old', 'the document moved with its saved baseline');
    check(targetRig.model.active === added, 'the received tab becomes active in the target');

    // The commit itself publishes the tab.
    await targetRig.acceptAll();
    check(sourceRig.model.readOnly === false, 'the source editor is released by the commit');
    check(targetRig.model.flashes.some((message) => /Received/.test(message)), 'receipt is visible');

    // A duplicate confirmation cannot publish a second tab, and a repeated
    // preparation cannot stage a second copy.
    const readyAgain = await targetRig.bridge.transferReady({
      ticket: begin.args[0].ticket,
      page: targetRig.transferState().page,
      content: 'edited',
    });
    check(readyAgain === false, 'a duplicate confirmation is refused');
    check(targetRig.tabs.length === 2, 'a duplicate confirmation creates no second tab');
    check(targetRig.stageBegin(begin.args[0]) === false, 'a repeated preparation after commit is ignored');
    check(targetRig.tabs.length === 2, 'a repeated preparation creates no second tab');
  }

  {
    // A brand-new window is hidden until its page has loaded, and only then is
    // asked to stage; it becomes a real window once the move commits.
    const { clock, host, source, target, sourceRig, sourceTabs } = makePair({
      sourceTabs: [{ id: 9, path: null, content: 'draft', saved: '' }, { id: 10 }],
    });
    const tab = sourceTabs[0];
    const moved = await sourceRig.rig.call('detachTab', tab, DROP_NOTHING);
    const spawned = host.instances.find((win) => win !== source && win !== target);
    check(moved === true, 'dropping outside opens a pending window');
    check(!!spawned, 'a new window was created');
    check(spawned.messages.length === 0, 'the new window is not asked before it has loaded');
    check(sourceRig.tabs.includes(tab), 'the source tab is still present while the new page loads');

    const spawnedTabs = [{ id: 30, path: null, content: '' }];
    const spawnedRig = makeRig(host, spawned, clock, {
      tabs: spawnedTabs, active: spawnedTabs[0], holdReady: true,
    });
    spawnedRig.installPage();
    spawnedRig.wireReceiver();
    spawned.webContents.emit('did-finish-load');
    await flush();
    check(spawnedRig.lastMessage('tab:transfer-begin') !== null, 'the loaded page is asked to stage');
    check(sourceRig.tabs.includes(tab), 'the source tab survives until the new page accepts');
    await spawnedRig.confirmReady();
    check(sourceRig.tabs.includes(tab) === false, 'the source tab goes after the new page confirms');
    check(spawnedRig.lastMessage('tab:transfer-commit') !== null, 'the commit reaches the new window');
    check(spawned.dead === false, 'the opened window survives a successful move');
    check(spawned.visible === true, 'the opened window is shown');
    spawnedRig.rig.call('onTransferCommit', spawnedRig.lastMessage('tab:transfer-commit').args[0]);
    check(spawnedRig.tabs.length === 1, 'the empty frame becomes the received document');
    check(spawnedRig.tabs[0].content === 'draft', 'the untitled draft moved intact');
    check(spawnedRig.model.active === spawnedRig.tabs[0], 'the received document is active');
  }

  {
    // A window's only tab still joins another window, but it never opens an
    // identical new one in its place.
    const { host, sourceRig } = makePair({
      sourceTabs: [{ id: 11, path: '/docs/only.md', content: 'solo', saved: 'solo' }],
    });
    const tab = sourceRig.tabs[0];
    const before = host.instances.length;
    const moved = await sourceRig.rig.call('detachTab', tab, DROP_NOTHING);
    check(moved === false, 'a lone tab is not moved into a new window');
    check(sourceRig.tabs.includes(tab), 'the lone tab stays put');
    check(host.instances.length === before, 'no empty window is opened for a lone tab');
    check(sourceRig.model.readOnly === false, 'the lone tab is released again');
  }

  {
    // The same path with different content is a different document: it gets
    // its own tab instead of being merged into the target's copy.
    const { sourceRig, targetRig } = makePair({
      sourceTabs: [
        { id: 12, path: '/docs/shared.md', content: 'mine-edited', saved: 'mine-base' },
        { id: 13 },
      ],
      targetTabs: [{ id: 31, path: '/docs/shared.md', content: 'their-copy', saved: 'their-copy' }],
    });
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    const moved = await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    check(moved === true, 'the divergent same-path document moves');
    await targetRig.confirmReady();
    check(targetRig.tabs.length === 2, 'the target keeps its copy and gains a second tab');
    check(targetRig.tabs[0].content === 'their-copy', 'the target copy is not overwritten');
    check(targetRig.tabs[1].content === 'mine-edited', 'the moved copy keeps its own text');
    check(targetRig.tabs[1].saved === 'mine-base', 'the moved copy keeps its own baseline');
    check(sourceRig.tabs.includes(tab) === false, 'the source copy is removed');
  }
});

// ---------------------------------------------------------------------------
// 2. Every way a move can fail leaves the source exactly as it was.

group('TransferFailure', async (check) => {
  {
    // Receiver refuses: the source keeps text, baseline, path and its place,
    // and an existing target's tabs are untouched.
    const { sourceRig, targetRig, sourceTabs, targetTabs } = makePair({
      sourceTabs: [
        { id: 40, path: '/docs/draft.md', content: 'unsaved text', saved: 'base' },
        { id: 41, path: '/docs/other.md', content: 'other', saved: 'other' },
      ],
    });
    const tab = sourceTabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin').args[0];
    check(sourceRig.tabs.includes(tab), 'preparing keeps the source tab');
    // The user moves to the window's other tab while the move is in flight.
    sourceRig.setActive(sourceTabs[1]);
    targetRig.bridge.transferReject({
      ticket: begin.ticket,
      page: targetRig.transferState().page,
      reason: 'refused',
    });
    await flush();
    check(sourceRig.tabs.includes(tab), 'a refusal leaves the source tab in place');
    check(tab.content === 'unsaved text', 'a refusal keeps the unsaved text');
    check(tab.saved === 'base', 'a refusal keeps the saved baseline');
    check(tab.path === '/docs/draft.md', 'a refusal keeps the path');
    check(sourceRig.rig.call('isTabDirty', tab) === true, 'a refused tab is still dirty');
    check(!!tab.transferTicket === false, 'a refused tab is no longer marked moving');
    check(sourceRig.model.readOnly === false, 'a refusal releases the editor');
    check(sourceRig.model.active === tab, 'a refusal restores the original active tab');
    check(targetTabs.length === 1 && targetRig.tabs[0].content === 'own',
      'a failed existing target keeps its original tabs');
    check(targetRig.transferState().staging.size === 0, 'the target staging is discarded');
  }

  {
    // Five seconds without readiness: cancel, keep the source, free the target.
    // Repeated requests do not restart the clock.
    const { clock, host, source, sourceRig, targetRig } = makePair();
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    const started = await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const first = targetRig.lastMessage('tab:transfer-begin').args[0];
    clock.advance(2600);
    // A second drag attempt by the renderer is refused while the move runs.
    const again = await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    check(started === true, 'the first request is pending');
    check(again === false, 'a repeated drag is refused by the source while moving');
    // A hand-rolled repeat request to the main process reuses the ticket.
    const repeat = await host.invoke('tab:transfer', source.webContents, {
      tabId: tab.id, path: tab.path, content: tab.content, saved: tab.saved,
      x: DROP_ON_TARGET.x, y: DROP_ON_TARGET.y, lone: false,
    });
    check(repeat.status === 'pending', 'a repeated main-process request stays pending');
    check(repeat.ticket === first.ticket, 'a repeated request reuses the ticket');
    clock.advance(2400); // 5000ms total from acceptance
    await flush();
    const cancel = sourceRig.lastMessage('tab:transfer-source');
    check(!!cancel, 'the move is cancelled at the five-second deadline');
    check(cancel.args[0].reason === 'timeout', 'the cancellation reason is the deadline');
    check(sourceRig.tabs.includes(tab), 'a timed-out move keeps the source tab');
    check(tab.content === 'edited' && tab.saved === 'old', 'a timed-out move keeps text and baseline');
    check(sourceRig.model.active === tab, 'a timed-out move restores the source active tab');
    check(targetRig.tabs.length === 1, 'a timed-out move leaves the target tabs alone');
    check(clock.pending() === 0, 'no timer is left dangling after the deadline');
    // Not extended to 7.6s by the repeat: no second cancellation is sent.
    clock.advance(2600);
    check(sourceRig.allMessages('tab:transfer-source').length === 1,
      'the deadline is not extended by repeated requests');
  }

  {
    // A confirmation that arrives after the deadline must not pull the
    // document back to the target.
    const { clock, sourceRig, targetRig } = makePair();
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin').args[0];
    clock.advance(5000);
    await flush();
    const late = await targetRig.bridge.transferReady({
      ticket: begin.ticket, page: targetRig.transferState().page, content: 'edited',
    });
    await flush();
    check(late === false, 'a late confirmation is refused');
    check(sourceRig.tabs.includes(tab), 'a late confirmation cannot remove the source tab');
    check(targetRig.tabs.length === 1, 'a late confirmation creates no target tab');
    check(targetRig.transferState().staging.size === 0, 'no staging survives the deadline');
  }

  {
    // A stale ticket cannot confirm or reject a move that has already been
    // committed: nothing migrates back after success.
    const { sourceRig, targetRig, sourceTabs } = makePair();
    const tab = sourceTabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin').args[0];
    await targetRig.confirmReady();
    const commit = targetRig.lastMessage('tab:transfer-commit');
    targetRig.rig.call('onTransferCommit', commit.args[0]);
    const installed = targetRig.tabs[targetRig.tabs.length - 1];
    check(sourceRig.tabs.includes(tab) === false, 'the source tab is gone after the commit');
    check(targetRig.tabs.length === 2, 'the target published its single tab');
    // A stale failure (a reject for the settled ticket) and a stale timeout
    // must leave the installed document exactly where it is.
    const staleReject = await targetRig.bridge.transferReject({
      ticket: begin.ticket, page: targetRig.transferState().page, reason: 'late',
    });
    check(staleReject === false, 'a stale rejection is ignored');
    check(targetRig.tabs.includes(installed), 'the committed target tab is not removed');
    check(installed.content === 'edited', 'the committed text is not changed');
    check(sourceRig.tabs.some((t2) => t2.id === tab.id) === false, 'the document does not migrate back');
    // An unrelated old ticket is refused outright.
    const oldReply = await targetRig.bridge.transferReady({
      ticket: 'ticket-from-an-earlier-attempt',
      page: targetRig.transferState().page,
      content: 'edited',
    });
    check(oldReply === false, 'a reply for an old ticket advances nothing');
  }

  {
    // Replies from another window are ignored even when they know the ticket.
    const pair = makePair();
    const host = pair.host;
    const sourceRig = pair.sourceRig;
    const targetRig = pair.targetRig;
    const other = pair.host.createWindow();
    other.bounds = { x: 1400, y: 100, width: 400, height: 300 };
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin').args[0];
    const forged = await host.invoke('tab:transfer-ready', other.webContents, {
      ticket: begin.ticket, page: targetRig.transferState().page, content: 'edited',
    });
    check(forged === false, 'a confirmation from another window is refused');
    check(sourceRig.tabs.includes(tab), 'a forged confirmation leaves the source tab');
    check(targetRig.tabs.length === 1, 'a forged confirmation creates no target tab');
    // The genuine receiver can still complete it.
    await targetRig.confirmReady();
    await targetRig.acceptAll();
    check(sourceRig.tabs.includes(tab) === false, 'the genuine receiver can still confirm');
    check(targetRig.tabs.length === 2, 'the genuine confirmation installs one tab');
  }

  {
    // A page that has been replaced (reload) is no longer the expected
    // receiver; an old page's reply cannot advance the move.
    const { target, sourceRig, targetRig } = makePair();
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    const pageA = targetRig.transferState().page;
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin').args[0];
    // The target renderer begins loading a new page, which invalidates the
    // instance that was asked to stage.
    target.webContents.emit('did-start-loading');
    await flush();
    check(sourceRig.tabs.includes(tab), 'a target reload leaves the source tab in place');
    const cancel = sourceRig.lastMessage('tab:transfer-source');
    check(!!cancel && cancel.args[0].reason === 'renderer-reload', 'the reload cancels the move');
    // The old page's reply, even with a correct-looking ticket and token, is
    // refused by the main process now that its page is gone.
    const oldPageReply = await targetRig.bridge.transferReady({
      ticket: begin.ticket, page: pageA, content: 'edited',
    });
    check(oldPageReply === false, 'a reply from the replaced page is refused');
    check(sourceRig.tabs.includes(tab), 'the replaced page cannot remove the source tab');
    check(targetRig.tabs.length === 1, 'the replaced page cannot install a target tab');
  }

  {
    // Closing the target window mid-preparation cancels the move.
    const { target, sourceRig, targetRig } = makePair();
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    target.destroy();
    await flush();
    check(target.dead === true, 'the target window is closed');
    check(sourceRig.tabs.includes(tab), 'a closed target leaves the source tab');
    check(sourceRig.model.active === tab, 'a closed target restores the source active tab');
    check(tab.content === 'edited' && tab.saved === 'old', 'a closed target keeps the document');
  }

  {
    // A target renderer crash cancels the move.
    const { target, sourceRig, targetRig } = makePair();
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    target.webContents.emit('render-process-gone');
    await flush();
    const cancel = sourceRig.lastMessage('tab:transfer-source');
    check(!!cancel && cancel.args[0].reason === 'renderer-gone', 'a target crash cancels the move');
    check(sourceRig.tabs.includes(tab), 'a target crash keeps the source tab');
    check(targetRig.tabs.length === 1, 'a target crash leaves the target tabs alone');
  }

  {
    // A new window that cannot load is closed, and the source is untouched.
    const { host, source, target, sourceRig } = makePair({
      sourceTabs: [
        { id: 62, path: '/docs/load-fail.md', content: 'unsaved', saved: 'base' },
        { id: 63 },
      ],
    });
    const tab = sourceRig.tabs[0];
    await sourceRig.rig.call('detachTab', tab, DROP_NOTHING);
    const spawned = host.instances.find((win) => win !== source && win !== target);
    check(!!spawned, 'a new window was opened for the move');
    spawned.webContents.emit('did-fail-load', {}, -2, 'failed', true);
    await flush();
    const cancel = sourceRig.lastMessage('tab:transfer-source');
    check(!!cancel && cancel.args[0].reason === 'load-failed', 'a failed load cancels the move');
    check(sourceRig.tabs.includes(tab), 'a failed load keeps the source tab');
    check(tab.content === 'unsaved' && tab.saved === 'base', 'a failed load keeps text and baseline');
    check(spawned.dead === true, 'the empty window opened for the move is closed');
  }

  {
    // The source window closes while preparing: the move is called off first,
    // and the ordinary unsaved-close prompt is still what runs.
    const { source, sourceRig, targetRig } = makePair({
      sourceTabs: [
        { id: 64, path: '/docs/source-close.md', content: 'unsaved close', saved: 'base' },
        { id: 65 },
      ],
    });
    const tab = sourceRig.tabs[0];
    targetRig.wireReceiver();
    await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    const begin = targetRig.lastMessage('tab:transfer-begin');
    source.close();
    await flush();
    check(source.dead === false, 'the source window is not force-destroyed');
    const cancelled = sourceRig.lastMessage('tab:transfer-source');
    check(!!cancelled && cancelled.args[0].status === 'cancelled' &&
      cancelled.args[0].reason === 'source-closed', 'the move is cancelled before the close');
    check(cancelled.args[0].restoreActive === false,
      'a closing source is not asked to restore selection');
    check(sourceRig.tabs.includes(tab), 'the source tab is still held by the closing window');
    check(sourceRig.model.readOnly === false, 'the paused source tab is released for the close');
    check(targetRig.transferState().staging.size === 0, 'the target staging is discarded');
    // The normal unsaved-close path still runs: the tab was not force-closed.
    check(sourceRig.tabs.includes(tab), 'the source tab is still present after the close request');
    check(sourceRig.rig.call('isTabDirty', tab) === true, 'the source document is still dirty');
    // A close that asks about unsaved work still gets its answer: cancel
    // leaves the document, and nothing here bypasses that prompt.
    let asked = 0;
    sourceRig.bridge.confirmClose = async () => {
      asked++;
      return 'cancel';
    };
    const closed = await sourceRig.closeTab(tab);
    check(asked === 1, 'the ordinary unsaved-close prompt is still shown: asked='+asked+', dirty='+sourceRig.rig.call('isTabDirty',tab)+', transferCancelled='+(sourceRig.lastMessage('tab:transfer-source')?.args?.[0]?.reason));
    check(closed === false, 'a cancelled prompt keeps the dirty source tab');
    check(sourceRig.tabs.includes(tab), 'a cancelled prompt keeps the source tab');
    check(sourceRig.model.windowClosed !== true, 'the transfer did not force-close the window');
    check(!!begin, 'the move had been prepared before the source closed');
  }
});

// ---------------------------------------------------------------------------
// 3. Saving and moving are ordered, and a save receipt stays with its tab.

group('SaveIsolation', async (check) => {
  {
    // A save receipt goes to the tab that asked, even after the user switched.
    let release;
    const pending = new Promise((resolve) => {
      release = resolve;
    });
    const clock = makeClock();
    const host = L.loadMain({ setTimeout: clock.setTimeout, clearTimeout: clock.clearTimeout });
    const win = host.createWindow();
    const a = { id: 70, path: '/docs/a.md', content: 'written-a', saved: 'old-a' };
    const b = { id: 71, path: '/docs/b.md', content: 'b-text', saved: 'old-b' };
    const rig = makeRig(host, win, clock, { tabs: [a, b], active: a });
    rig.bridge.save = () => pending;
    rig.bridge.saveAs = () => pending;
    rig.bridge.basename = (path) => path;
    const saving = rig.save();
    rig.setActive(b); // the user switches while the write is in flight
    a.content = 'written-a plus more'; // and keeps typing in the saving tab
    release({ path: '/docs/a.md' });
    await saving;
    await flush();
    check(a.path === '/docs/a.md', 'the save receipt lands on the requesting tab path');
    check(a.saved === 'written-a', 'the saved baseline is the content written, not what is active');
    check(rig.rig.call('isTabDirty', a) === true, 'text typed during the write stays dirty');
    check(b.path === '/docs/b.md', 'the active tab keeps its own path');
    check(b.saved === 'old-b', 'the active tab keeps its own saved baseline');
    check(b.content === 'b-text', 'the active tab is not overwritten');
  }

  {
    // A cancelled Save As ends a move that was waiting for it, and the source
    // tab stays put with its text and baseline.
    let release;
    const pending = new Promise((resolve) => {
      release = resolve;
    });
    const clock = makeClock();
    const host = L.loadMain({ setTimeout: clock.setTimeout, clearTimeout: clock.clearTimeout });
    const win = host.createWindow();
    const tab = { id: 72, path: '/docs/cancel-as.md', content: 'draft', saved: 'base' };
    const rig = makeRig(host, win, clock, {
      tabs: [tab, { id: 73, path: '/docs/x.md', content: 'x', saved: 'x' }], active: tab,
    });
    let detachCalls = 0;
    rig.bridge.detachTab = () => {
      detachCalls++;
      return Promise.resolve({ ticket: null, status: 'cancelled', reason: 'unused' });
    };
    rig.bridge.saveAs = () => pending;
    const saving = rig.save({ as: true });
    const moving = rig.rig.call('detachTab', tab, DROP_NOTHING);
    release(null); // the Save As dialog was cancelled
    await saving;
    const moved = await moving;
    check(moved === false, 'a cancelled Save As cancels the move');
    check(detachCalls === 0, 'no transfer was started after a cancelled Save As');
    check(rig.tabs.includes(tab), 'a cancelled Save As keeps the source tab');
    check(tab.content === 'draft' && tab.saved === 'base', 'a cancelled Save As keeps the document');
    check(!!tab.transferTicket === false && !!tab.transferPending === false, 'the tab is not paused');
  }

  {
    // A successful save is awaited; the move then carries the freshly written
    // path and written baseline, while text typed during the save stays dirty.
    let release;
    const pending = new Promise((resolve) => {
      release = resolve;
    });
    const { clock, host, source, target } = makeWorld();
    const sourceTabs = [
      { id: 74, path: '/docs/waiting.md', content: 'before', saved: 'base' },
      { id: 75, path: '/docs/other.md', content: 'other', saved: 'other' },
    ];
    const tab = sourceTabs[0];
    const sourceRig = makeRig(host, source, clock, { tabs: sourceTabs, active: tab });
    sourceRig.wireSource();
    sourceRig.installPage();
    const targetRig = makeRig(host, target, clock, {
      tabs: [{ id: 76, path: '/docs/wait-t.md', content: 'ownt', saved: 'ownt' }],
      active: null, holdReady: true,
    });
    targetRig.setActive(targetRig.tabs[0]);
    targetRig.installPage();
    targetRig.wireReceiver();
    sourceRig.bridge.save = () => pending;
    sourceRig.bridge.basename = (path) => path;
    const saving = sourceRig.save();
    tab.content = 'before plus typed';
    const moving = sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    check(!!tab.savePromise === true, 'the move waits for the pending save');
    release({ path: '/docs/waiting.md' });
    await saving;
    await moving;
    const begin = targetRig.lastMessage('tab:transfer-begin').args[0];
    check(begin.document.path === '/docs/waiting.md', 'the moved document has the saved path');
    check(begin.document.content === 'before plus typed', 'the moved text includes typing during the save');
    check(begin.document.saved === 'before', 'the moved baseline is the bytes actually written');
    await targetRig.confirmReady();
    check(sourceRig.tabs.includes(tab) === false, 'the source tab goes after the confirmed move');
    const added = targetRig.tabs[targetRig.tabs.length - 1];
    check(added.saved === 'before', 'the target baseline is the written content');
    check(targetRig.rig.call('isTabDirty', added) === true, 'typing during the save is still dirty');
  }

  {
    // A preparing tab is paused, but its window's other tabs still save.
    const { source, target, clock, host, sourceTabs } = makePair({
      sourceTabs: [
        { id: 80, path: '/docs/moving.md', content: 'moving-text', saved: 'base' },
        { id: 81, path: '/docs/other-save.md', content: 'other-text', saved: 'other-old' },
      ],
    });
    const tab = sourceTabs[0];
    const other = sourceTabs[1];
    const sourceRig = makeRig(host, source, clock, { tabs: sourceTabs, active: tab });
    sourceRig.wireSource();
    sourceRig.installPage();
    const targetRig = makeRig(host, target, clock, {
      tabs: [{ id: 82, path: '/docs/move-t.md', content: 'ownm', saved: 'ownm' }],
      active: null, holdReady: true,
    });
    targetRig.setActive(targetRig.tabs[0]);
    targetRig.installPage();
    targetRig.wireReceiver();
    const moved = await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET);
    check(moved === true, 'the preparing move started');
    check(await sourceRig.save() === false, 'a preparing tab cannot save');
    check(await sourceRig.closeTab(tab) === false, 'a preparing tab cannot close');
    check(await sourceRig.rig.call('detachTab', tab, DROP_ON_TARGET) === false,
      'a preparing tab cannot be dragged again');
    // The other tab in the same window is fully usable.
    sourceRig.setActive(other);
    check(sourceRig.model.readOnly === false, 'the other tab is editable during the move');
    sourceRig.bridge.save = async ({ path }) => ({ path });
    sourceRig.bridge.basename = (path) => path;
    check(await sourceRig.save() === true, 'the other tab can save during the move');
    check(other.saved === 'other-text', 'the other tab records what it wrote');
    // Finish the move to prove the window was never wholesale disabled.
    await targetRig.confirmReady();
    check(sourceRig.tabs.includes(tab) === false, 'the move completes while another tab saved');
    check(sourceRig.tabs.includes(other), 'the other tab is still open');
  }

  {
    // A disk change never raises the baseline of an unsaved copy that shares
    // its path with a copy in another window.
    const clock = makeClock();
    const host = L.loadMain({ setTimeout: clock.setTimeout, clearTimeout: clock.clearTimeout });
    const win = host.createWindow();
    const dirty = { id: 90, path: '/docs/shared.md', content: 'my unsaved text', saved: 'disk-old' };
    const clean = { id: 91, path: '/docs/clean.md', content: 'same-as-disk', saved: 'same-as-disk' };
    const rig = makeRig(host, win, clock, { tabs: [dirty, clean], active: dirty });
    rig.fileChanged('/docs/shared.md', 'disk-new');
    check(dirty.saved === 'disk-old', 'an unsaved copy keeps its baseline on a disk change');
    check(dirty.content === 'my unsaved text', 'an unsaved copy keeps its text on a disk change');
    check(rig.rig.call('isTabDirty', dirty) === true, 'an unsaved copy stays dirty on a disk change');
    check(rig.model.flashes.some((message) => /unsaved/.test(message)),
      'the conflict is reported instead of silently saving');
    rig.fileChanged('/docs/clean.md', 'disk-new');
    check(clean.content === 'disk-new', 'an untouched copy follows the disk');
    check(clean.saved === 'disk-new', 'an untouched copy takes the disk as its baseline');
    check(rig.rig.call('isTabDirty', clean) === false, 'an untouched copy stays clean');
  }
});
