const { app, BrowserWindow, dialog, ipcMain, Menu, net, protocol, screen, shell } = require('electron');
const path = require('node:path');
const { randomUUID } = require('node:crypto');
const fs = require('node:fs/promises');
const fsSync = require('node:fs');
const { pathToFileURL } = require('node:url');
const { checkForUpdates, checkOnStartup, cancelPendingInstall } = require('./updater');

const isMac = process.platform === 'darwin';
const devServer = process.env.JMD_DEV_SERVER;

// A packaged app takes its icon from the bundle; running from source there is
// no bundle, so point at the same master electron-builder uses.
const devIcon = app.isPackaged ? null : path.join(__dirname, '..', 'build', 'icon.png');

// Local images referenced from a document are served through this scheme so
// they load identically whether the page came from the dev server or from disk.
protocol.registerSchemesAsPrivileged([
  { scheme: 'jmd-file', privileges: { standard: true, secure: true, supportFetchAPI: true, bypassCSP: true } },
]);

function registerFileProtocol() {
  protocol.handle('jmd-file', (request) => {
    // jmd-file://local/<absolute path, percent-encoded>
    const url = new URL(request.url);
    let filePath = decodeURIComponent(url.pathname);
    // Windows paths arrive as /C:/… — drop the leading slash before resolving.
    if (process.platform === 'win32' && /^\/[a-zA-Z]:/.test(filePath)) filePath = filePath.slice(1);
    return net.fetch(pathToFileURL(filePath).toString());
  });
}

/** @type {Set<BrowserWindow>} */
const windows = new Set();

/**
 * The background of the theme in use, kept on disk so the next launch can show
 * its window straight away in the right colour instead of waiting for the page
 * to paint. The renderer reports it whenever the theme changes.
 */
const backgroundFile = () => path.join(app.getPath('userData'), 'window-background');
const HEX = /^#[0-9a-f]{6}$/i;
let themeBackground;

function storedBackground() {
  if (themeBackground === undefined) {
    try {
      const value = fsSync.readFileSync(backgroundFile(), 'utf8').trim();
      themeBackground = HEX.test(value) ? value : null;
    } catch {
      themeBackground = null;
    }
  }
  return themeBackground;
}

ipcMain.on('window:set-background', (event, color) => {
  if (typeof color !== 'string' || !HEX.test(color)) return;
  BrowserWindow.fromWebContents(event.sender)?.setBackgroundColor(color);
  if (color === storedBackground()) return;
  themeBackground = color;
  fs.writeFile(backgroundFile(), color).catch(() => {
    /* best effort: the next launch falls back to the system colour */
  });
});

/**
 * When each window was last brought forward. There is no z-order to ask for,
 * and overlapping windows have to be told apart when a tab is dropped over
 * them; the one the user last worked in is the one that was on top.
 * @type {Map<BrowserWindow, number>}
 */
const raisedAt = new Map();

function createWindow(filePath = null, { show = true } = {}) {
  const win = new BrowserWindow({
    width: 1280,
    height: 820,
    minWidth: 600,
    minHeight: 400,
    show: false,
    title: 'jmd',
    ...(devIcon ? { icon: devIcon } : {}),
    // Before any theme has been reported, the default theme's (GitHub Light).
    backgroundColor: storedBackground() ?? '#ffffff',
    titleBarStyle: isMac ? 'hiddenInset' : 'default',
    trafficLightPosition: isMac ? { x: 14, y: 14 } : undefined,
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      spellcheck: true,
    },
  });

  windows.add(win);
  raisedAt.set(win, Date.now());
  win.on('focus', () => raisedAt.set(win, Date.now()));
  win.on('closed', () => {
    windows.delete(win);
    raisedAt.delete(win);
  });
  // Shown before the page has painted: in the theme's own colour an empty frame
  // for a moment reads as the app opening, and it appears a third sooner than
  // waiting for ready-to-show. A caller that still has to place the window
  // (see tab:detach) shows it itself, so it is never seen in the wrong spot.
  if (show) win.show();

  // Pass the file to open (if any) through the query string so the renderer
  // can load it as soon as it boots.
  const query = filePath ? { file: filePath } : undefined;
  if (devServer) {
    const url = new URL(devServer);
    if (filePath) url.searchParams.set('file', filePath);
    win.loadURL(url.toString());
  } else {
    win.loadFile(path.join(__dirname, '..', 'dist', 'index.html'), { query });
  }

  // Never navigate away in-app; open external links in the real browser.
  win.webContents.setWindowOpenHandler(({ url }) => {
    if (/^https?:/.test(url)) shell.openExternal(url);
    return { action: 'deny' };
  });
  win.webContents.on('will-navigate', (event, url) => {
    const current = win.webContents.getURL();
    if (url !== current) {
      event.preventDefault();
      if (/^https?:/.test(url)) shell.openExternal(url);
    }
  });

  return win;
}

/** Ask the focused renderer to run a menu action. */
function send(channel, ...args) {
  const win = BrowserWindow.getFocusedWindow() || [...windows][0];
  if (win) win.webContents.send(channel, ...args);
}

/**
 * Accelerators the renderer told us about, keyed by action id. They are shown
 * in the menu but (on macOS) deliberately not registered: the renderer owns
 * dispatch so the user can rebind them at runtime.
 * @type {Record<string, string>}
 */
let accelerators = {};

/** A menu item that fires a configurable action in the renderer. */
function actionItem(label, id, extra = {}) {
  return {
    label,
    ...(accelerators[id] ? { accelerator: accelerators[id] } : {}),
    registerAccelerator: false,
    click: () => send('menu:action', id),
    ...extra,
  };
}

/** The same links the renderer's About dialog offers. */
const LINKS = {
  repo: 'https://github.com/jojonki/jmd',
  sponsor: 'https://github.com/sponsors/jojonki',
};

/** Sits next to About: the app menu on macOS, the Help menu everywhere else. */
const UPDATE_ITEM = {
  label: 'Check for Updates…',
  click: () => checkForUpdates({ interactive: true }),
};

function buildMenu() {
  // The same list, in the same order, as `THEMES` in src/themes.js.
  const themes = [
    ['github', 'GitHub Light'],
    ['paper', 'Paper'],
    ['solarized-light', 'Solarized Light'],
    ['catppuccin-latte', 'Catppuccin Latte'],
    ['sakura', 'Sakura'],
    ['nord', 'Nord'],
    ['dracula', 'Dracula'],
    ['gruvbox-dark', 'Gruvbox Dark'],
    ['tokyo-night', 'Tokyo Night'],
    ['rose-pine', 'Rosé Pine'],
    ['midnight', 'Midnight'],
    ['synthwave', 'Synthwave'],
  ];

  /** @type {Electron.MenuItemConstructorOptions[]} */
  const template = [
    ...(isMac
      ? [{
          label: app.name,
          submenu: [
            actionItem(`About ${app.name}`, 'app.about'),
            UPDATE_ITEM,
            { type: 'separator' },
            actionItem('Settings…', 'app.settings'),
            { type: 'separator' },
            { role: 'services' },
            { type: 'separator' },
            { role: 'hide' },
            { role: 'hideOthers' },
            { role: 'unhide' },
            { type: 'separator' },
            { role: 'quit' },
          ],
        }]
      : []),
    {
      label: 'File',
      submenu: [
        actionItem('New Tab', 'tab.new'),
        { label: 'New Window', accelerator: 'CmdOrCtrl+N', click: () => createWindow() },
        { label: 'Open…', accelerator: 'CmdOrCtrl+O', click: () => openFileDialog() },
        { type: 'separator' },
        { label: 'Save', accelerator: 'CmdOrCtrl+S', click: () => send('menu:save') },
        { label: 'Save As…', accelerator: 'CmdOrCtrl+Shift+S', click: () => send('menu:save-as') },
        { type: 'separator' },
        { label: 'Export HTML…', click: () => send('menu:export-html') },
        actionItem(isMac ? 'Reveal in Finder' : 'Show in File Manager', 'file.reveal'),
        { type: 'separator' },
        actionItem('Close Tab', 'tab.close'),
        isMac
          ? { role: 'close', label: 'Close Window', accelerator: 'Cmd+Shift+W' }
          : { role: 'quit' },
      ],
    },
    {
      label: 'Edit',
      submenu: [
        { role: 'undo' },
        { role: 'redo' },
        { type: 'separator' },
        { role: 'cut' },
        { role: 'copy' },
        { role: 'paste' },
        { role: 'selectAll' },
        { type: 'separator' },
        { label: 'Find', accelerator: 'CmdOrCtrl+F', click: () => send('menu:find') },
        actionItem('Find in Preview', 'find.preview'),
      ],
    },
    {
      label: 'View',
      submenu: [
        actionItem('Editor Only', 'layout.editor'),
        actionItem('Editor + Preview', 'layout.split'),
        actionItem('Preview Only', 'layout.preview'),
        { type: 'separator' },
        actionItem('Wide Width', 'view.wide'),
        actionItem('Edit In Preview', 'view.wysiwyg'),
        actionItem('Vim Mode', 'editor.vim'),
        { type: 'separator' },
        {
          label: 'Theme',
          submenu: themes.map(([id, label]) => ({
            label,
            click: () => send('menu:theme', id),
          })),
        },
        { type: 'separator' },
        { role: 'resetZoom' },
        { role: 'zoomIn' },
        { role: 'zoomOut' },
        { type: 'separator' },
        { role: 'togglefullscreen' },
        { role: 'toggleDevTools' },
      ],
    },
    {
      role: 'window',
      submenu: [
        actionItem('Next Tab', 'tab.next'),
        actionItem('Previous Tab', 'tab.prev'),
        { type: 'separator' },
        ...(isMac
          ? [{ role: 'minimize' }, { role: 'zoom' }, { type: 'separator' }, { role: 'front' }]
          : [{ role: 'minimize' }, { role: 'close' }]),
      ],
    },
    {
      role: 'help',
      submenu: [
        ...(isMac ? [] : [actionItem(`About ${app.name}`, 'app.about'), UPDATE_ITEM, { type: 'separator' }]),
        { label: 'jmd on GitHub', click: () => shell.openExternal(LINKS.repo) },
        { label: 'Sponsor jmd', click: () => shell.openExternal(LINKS.sponsor) },
      ],
    },
  ];

  Menu.setApplicationMenu(Menu.buildFromTemplate(template));
}

const MD_FILTERS = [
  { name: 'Markdown', extensions: ['md', 'markdown', 'mdown', 'mkd', 'txt'] },
  { name: 'All Files', extensions: ['*'] },
];

async function openFileDialog() {
  const win = BrowserWindow.getFocusedWindow();
  const { canceled, filePaths } = await dialog.showOpenDialog(win, {
    properties: ['openFile'],
    filters: MD_FILTERS,
  });
  if (canceled || !filePaths.length) return;
  openPath(filePaths[0]);
}

async function openPath(filePath) {
  const win = BrowserWindow.getFocusedWindow() || [...windows][0];
  if (!win) {
    createWindow(filePath);
    return;
  }
  // A window holds tabs now, so an opened file joins the focused one; the
  // renderer decides whether that means a new tab or an existing one.
  const content = await fs.readFile(filePath, 'utf8');
  win.webContents.send('file:opened', { path: filePath, content });
  win.focus();
}

// ------------------------------------------------------------ file watching

/**
 * One watcher per open file, per window. The renderer says which paths it has
 * open; whenever one of them changes on disk we read it and hand the fresh
 * text over, and the renderer decides whether that means reloading a tab.
 * @type {Map<Electron.WebContents, Map<string, { close: () => void }>>}
 */
const watched = new Map();

function watchFile(wc, filePath) {
  let watcher = null;
  let timer = null;

  const arm = () => {
    try {
      // Not persistent: watching a document must not by itself keep the
      // process alive after its window is gone.
      watcher = fsSync.watch(filePath, { persistent: false }, () => schedule());
      watcher.on('error', () => schedule());
    } catch {
      watcher = null; // the file is not there right now; nothing to follow
    }
  };

  // A rename lands as one event and a write as several; wait for the flurry
  // to settle before reading, or the read catches a half-written file.
  const schedule = () => {
    clearTimeout(timer);
    timer = setTimeout(reload, 120);
  };

  const reload = async () => {
    // Most editors save by writing a new file over the old name, which leaves
    // the watch pointing at an inode nothing refers to any more. Re-arming on
    // every event is what keeps the second external save visible.
    try {
      watcher?.close();
    } catch {
      /* already closed */
    }
    arm();
    try {
      const content = await fs.readFile(filePath, 'utf8');
      if (!wc.isDestroyed()) wc.send('file:changed', { path: filePath, content });
    } catch {
      /* deleted, or briefly absent mid-save: there is nothing to report */
    }
  };

  arm();
  return {
    close() {
      clearTimeout(timer);
      try {
        watcher?.close();
      } catch {
        /* already closed */
      }
    },
  };
}

ipcMain.on('files:watch', (event, paths) => {
  const wc = event.sender;
  let byPath = watched.get(wc);
  if (!byPath) {
    byPath = new Map();
    watched.set(wc, byPath);
    wc.once('destroyed', () => {
      for (const entry of byPath.values()) entry.close();
      watched.delete(wc);
    });
  }
  const wanted = new Set((Array.isArray(paths) ? paths : []).filter((p) => typeof p === 'string' && p));
  for (const [filePath, entry] of byPath) {
    if (wanted.has(filePath)) continue;
    entry.close();
    byPath.delete(filePath);
  }
  for (const filePath of wanted) {
    if (!byPath.has(filePath)) byPath.set(filePath, watchFile(wc, filePath));
  }
});

// ---------------------------------------------------------------- IPC

ipcMain.handle('file:read', async (_e, filePath) => {
  const content = await fs.readFile(filePath, 'utf8');
  return { path: filePath, content };
});

ipcMain.handle('file:save', async (event, { path: filePath, content }) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  let target = filePath;
  if (!target) {
    const { canceled, filePath: chosen } = await dialog.showSaveDialog(win, {
      defaultPath: 'untitled.md',
      filters: MD_FILTERS,
    });
    if (canceled || !chosen) return null;
    target = chosen;
  }
  await fs.writeFile(target, content, 'utf8');
  return { path: target };
});

ipcMain.handle('file:save-as', async (event, { path: filePath, content }) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  const { canceled, filePath: chosen } = await dialog.showSaveDialog(win, {
    defaultPath: filePath || 'untitled.md',
    filters: MD_FILTERS,
  });
  if (canceled || !chosen) return null;
  await fs.writeFile(chosen, content, 'utf8');
  return { path: chosen };
});

ipcMain.handle('file:export-html', async (event, { path: filePath, html }) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  const base = filePath ? filePath.replace(/\.[^.]+$/, '') : 'untitled';
  const { canceled, filePath: chosen } = await dialog.showSaveDialog(win, {
    defaultPath: `${base}.html`,
    filters: [{ name: 'HTML', extensions: ['html'] }],
  });
  if (canceled || !chosen) return null;
  await fs.writeFile(chosen, html, 'utf8');
  return { path: chosen };
});

ipcMain.handle('dialog:confirm-close', async (event, name) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  const { response } = await dialog.showMessageBox(win, {
    type: 'warning',
    buttons: ['Save', "Don't Save", 'Cancel'],
    defaultId: 0,
    cancelId: 2,
    message: `Do you want to save the changes made to "${name}"?`,
    detail: "Your changes will be lost if you don't save them.",
  });
  const choice = ['save', 'discard', 'cancel'][response];
  // Cancelling here is also how a restart-to-update is called off: the windows
  // it was closing stay open, so the pending install has to stand down.
  if (choice === 'cancel') cancelPendingInstall();
  return choice;
});

// ------------------------------------------------------------ tab transfer
//
// A tab dropped outside its window moves in two phases. Nothing is handed over
// until the receiving renderer has put the document in hidden staging and said
// so. A transfer belongs to one source window *and* one source tab; the main
// process mints a ticket for one attempt, binds it to the renderer instance
// that is currently alive in the target (registered per webContents), and
// refuses replies from any other renderer. The source renderer keeps its tab,
// its text and its saved baseline until the commit arrives.

/** In-flight transfers, keyed by ticket. */
const transfers = new Map();
/** At most one running transfer per [source window, source tab]. */
const transfersByIdentity = new Map();
/** The transfer waiting on each target webContents, for outcome reporting. */
const transfersByTarget = new WeakMap();
/** The renderer page currently alive in each webContents (a boot token). */
const rendererPages = new WeakMap();

const TRANSFER_TIMEOUT_MS = 5000;
const identityKey = (windowId, tabId) => `${windowId}:${tabId}`;
const identityOf = (record) => identityKey(record.sourceId, record.tabId);

function safeSend(wc, channel, payload) {
  if (!wc || wc.isDestroyed()) return;
  try {
    wc.send(channel, payload);
  } catch {
    /* the page went away between the check and the send */
  }
}

/** Remove a transfer's timers and map entries; no UI or window side effects. */
function dropTransfer(record) {
  if (record.timer) clearTimeout(record.timer);
  record.timer = null;
  transfers.delete(record.ticket);
  if (transfersByIdentity.get(identityOf(record)) === record) {
    transfersByIdentity.delete(identityOf(record));
  }
  if (transfersByTarget.get(record.target.wc) === record) {
    transfersByTarget.delete(record.target.wc);
  }
  unbindTransfer(record);
}

/** Tell the source renderer whether the document may leave its window. */
function notifySource(record, payload) {
  safeSend(record.source.wc, 'tab:transfer-source', {
    ticket: record.ticket,
    tabId: record.tabId,
    ...payload,
  });
}

/** Take the transfer's temporary target out of service. */
function discardTarget(record) {
  const { win, wc, isNew } = record.target;
  if (isNew) {
    // A window opened only for this move carries no document of the user's
    // yet; it is an empty frame and is closed outright. The source window is
    // never closed from here — that keeps the normal unsaved-close prompt.
    if (!win.isDestroyed()) {
      try {
        win.destroy();
      } catch {
        /* already gone */
      }
    }
  } else {
    safeSend(wc, 'tab:transfer-cancel', { ticket: record.ticket, reason: record.reason });
  }
}

/** Call the move off; the source tab keeps its text, baseline, path and state. */
function cancelTransfer(record, reason, { notify = true, restoreActive = true } = {}) {
  if (!record.active) return false;
  record.active = false;
  record.reason = reason;
  dropTransfer(record);
  discardTarget(record);
  if (notify) {
    notifySource(record, {
      status: 'cancelled',
      reason,
      restoreActive,
    });
  }
  return true;
}

/**
 * Commit the move: the source renderer may drop its tab and the target may
 * publish the staged document exactly once.
 */
function commitTransfer(record) {
  if (!record.active) return false;
  record.active = false;
  dropTransfer(record);
  notifySource(record, { status: 'committed' });
  safeSend(record.target.wc, 'tab:transfer-commit', { ticket: record.ticket });
  return true;
}

/** Listen for everything that can end an in-flight transfer. */
function bindTransfer(record) {
  const { win: targetWin, wc: targetWc, isNew } = record.target;
  const { win: sourceWin, wc: sourceWc } = record.source;

  const onTargetClosed = () => cancelTransfer(record, 'target-closed');
  const onTargetGone = () => cancelTransfer(record, 'renderer-gone');
  const onTargetReload = () => {
    // The initial load of a brand-new target is its first page, not a reload;
    // every load after that replaced the renderer the request was bound to.
    // On an existing window any load while preparing is a reload.
    if (!record.active) return;
    if (isNew && !record.everLoaded) return;
    cancelTransfer(record, 'renderer-reload');
  };
  const onLoadFailed = () => {
    if (record.active) cancelTransfer(record, 'load-failed');
  };
  const onLoadFinished = () => {
    if (!record.active || record.beginSent) return;
    sendBegin(record);
  };
  const onSourceClosed = () => {
    // Cancel, but tell the renderer too: it has to release the tab it paused
    // so the ordinary unsaved-close prompt can take over. No restore is asked
    // for, because the window is already on its way out.
    cancelTransfer(record, 'source-closed', { restoreActive: false });
  };

  targetWc.once('destroyed', onTargetGone);
  targetWc.on('render-process-gone', onTargetGone);
  targetWc.on('did-start-loading', onTargetReload);
  targetWin.once('closed', onTargetClosed);
  sourceWc.once('destroyed', onSourceClosed);
  sourceWc.on('render-process-gone', onSourceClosed);
  sourceWin.once('close', onSourceClosed);
  sourceWin.once('closed', onSourceClosed);

  if (isNew) {
    targetWc.once('did-finish-load', () => {
      record.everLoaded = true;
      onLoadFinished();
    });
    targetWc.once('did-fail-load', onLoadFailed);
  }

  record.unbind = () => {
    targetWc.removeListener('render-process-gone', onTargetGone);
    targetWc.removeListener('did-start-loading', onTargetReload);
    targetWc.removeListener('did-finish-load', onLoadFinished);
    targetWc.removeListener('did-fail-load', onLoadFailed);
    sourceWc.removeListener('destroyed', onSourceClosed);
    sourceWc.removeListener('render-process-gone', onSourceClosed);
    sourceWin.removeListener('close', onSourceClosed);
    sourceWin.removeListener('closed', onSourceClosed);
    // `once` handlers cannot be removed after they have fired, and removeListener
    // is harmless then.
    targetWc.removeListener('destroyed', onTargetGone);
    targetWin.removeListener('closed', onTargetClosed);
  };
}

function unbindTransfer(record) {
  record.unbind?.();
  record.unbind = null;
}

/** Ask the target renderer to stage the document. */
function sendBegin(record) {
  record.beginSent = true;
  record.targetPage = rendererPages.get(record.target.wc) ?? null;
  safeSend(record.target.wc, 'tab:transfer-begin', {
    ticket: record.ticket,
    sourceId: record.sourceId,
    tabId: record.tabId,
    document: record.document,
  });
}

/**
 * Whether this reply comes from the renderer instance bound to the transfer.
 * The sender is the authority; its boot token is one the main process itself
 * recorded for that webContents. A page that has since reloaded has a new
 * token, so its old instance cannot confirm the move.
 */
function replyIsFromReceiver(record, event, page) {
  if (!record || !record.active) return false;
  if (event.sender !== record.target.wc) return false;
  const current = rendererPages.get(event.sender);
  if (!current || typeof page !== 'string' || page !== current) return false;
  if (record.targetPage && current !== record.targetPage) return false;
  if (!record.targetPage) record.targetPage = current; // bind on first reply
  return true;
}

/**
 * A tab dropped outside its window goes wherever it was let go: into another
 * jmd window under the pointer, or into a new window opened on the spot. The
 * text travels through this call, so unsaved work — and an untitled document —
 * survives the move.
 *
 * The call returns once the target has been asked to stage the document. The
 * source tab is not removed here; that happens when the target confirms.
 *
 * @returns {Promise<{ticket: string|null, status: string, reason?: string}>}
 */
ipcMain.handle(
  'tab:transfer',
  async (event, { tabId, path: filePath, content, saved, x, y, lone } = {}) => {
    const source = BrowserWindow.fromWebContents(event.sender);
    if (!source) return { ticket: null, status: 'cancelled', reason: 'no-source' };
    if (!Number.isInteger(tabId)) {
      return { ticket: null, status: 'cancelled', reason: 'bad-identity' };
    }
    const sourceId = source.id;
    const identity = identityKey(sourceId, tabId);

    // A repeated request returns the ticket already running; it must not give
    // the attempt a fresh deadline.
    const running = transfersByIdentity.get(identity);
    if (running?.active) return { ticket: running.ticket, status: 'pending' };

    if (typeof content !== 'string') {
      return { ticket: null, status: 'cancelled', reason: 'bad-document' };
    }
    const document = { path: filePath ?? null, content, saved: saved ?? content };

    const under = windowAt(x, y, source);
    let target;
    if (under) {
      target = { win: under, wc: under.webContents, isNew: false };
      under.focus();
    } else {
      // A window's only tab can join another window, but pulling it into a new
      // window would just close one window and open an identical one.
      if (lone) return { ticket: null, status: 'cancelled', reason: 'lone-tab' };
      const win = createWindow(null, { show: false });
      placeAt(win, x, y);
      win.show();
      target = { win, wc: win.webContents, isNew: true };
    }

    const record = {
      ticket: randomUUID(),
      sourceId,
      tabId,
      source: { win: source, wc: event.sender },
      target,
      document,
      active: true,
      beginSent: false,
      everLoaded: false,
      targetPage: null,
      timer: null,
      unbind: null,
      reason: null,
    };
    record.timer = setTimeout(() => cancelTransfer(record, 'timeout'), TRANSFER_TIMEOUT_MS);

    transfers.set(record.ticket, record);
    transfersByIdentity.set(identity, record);
    transfersByTarget.set(target.wc, record);
    bindTransfer(record);

    // The staging request goes out only once the target has a page that has
    // announced itself. A brand-new window has none yet, so it waits for the
    // load below; an existing window normally has one already. Either way the
    // five-second deadline above is the only clock.
    if (rendererPages.has(target.wc) && !target.isNew) sendBegin(record);

    return { ticket: record.ticket, status: 'pending' };
  },
);

// The currently alive renderer in a webContents announces itself at boot.
ipcMain.on('tab:transfer-page', (event, page) => {
  if (typeof page !== 'string' || !page) return;
  const wc = event.sender;
  const previous = rendererPages.get(wc);
  rendererPages.set(wc, page);
  const record = transfersByTarget.get(wc);
  if (!record?.active) return;
  // A different page on the same target means the one expected is gone.
  if (previous && previous !== page && record.beginSent) {
    cancelTransfer(record, 'renderer-reload');
    return;
  }
  // An existing window can be asked as soon as its page is up. A brand-new
  // window waits for the load to finish (see bindTransfer), because its page
  // is not ready to stage until it has booted fully.
  if (!record.beginSent && !record.target.isNew) sendBegin(record);
});

// The receiver has staged the document and is ready to show it. The row is
// removed before the commit, so a duplicate confirmation finds nothing and
// cannot publish a second tab.
ipcMain.handle('tab:transfer-ready', (event, message = {}) => {
  const record = transfers.get(message.ticket);
  if (!record) return false;
  if (typeof message.page !== 'string') return false;
  if (!replyIsFromReceiver(record, event, message.page)) return false;
  if (message.content !== record.document.content) {
    cancelTransfer(record, 'mismatch');
    return false;
  }
  return commitTransfer(record);
});

// The receiver declines, or its installation failed.
ipcMain.handle('tab:transfer-reject', (event, message = {}) => {
  const record = transfers.get(message.ticket);
  if (!record) return false;
  if (typeof message.page !== 'string') return false;
  if (!replyIsFromReceiver(record, event, message.page)) return false;
  return cancelTransfer(record, 'rejected');
});

// A receiver whose staging has already been dropped says so. By then the
// transfer is settled, so this only silences a close timer.
ipcMain.handle('tab:transfer-cancelled', (event, message = {}) => {
  const record = transfers.get(message.ticket);
  if (!record) return false;
  if (!replyIsFromReceiver(record, event, message.page)) return false;
  return true;
});

// ------------------------------------------------------------ windows/placement

/** The jmd window under a screen point, if the drop landed on one. */
function windowAt(x, y, exclude) {
  if (!Number.isFinite(x) || !Number.isFinite(y) || (!x && !y)) return null;
  const under = [...windows].filter((win) => {
    if (win === exclude || win.isDestroyed() || win.isMinimized() || !win.isVisible()) return false;
    const { x: left, y: top, width, height } = win.getBounds();
    return x >= left && x < left + width && y >= top && y < top + height;
  });
  return under.sort((a, b) => (raisedAt.get(b) ?? 0) - (raisedAt.get(a) ?? 0))[0] ?? null;
}

/** Put a new window under the pointer, without pushing it off the display. */
function placeAt(win, x, y) {
  if (!Number.isFinite(x) || !Number.isFinite(y) || (!x && !y)) return;
  const area = screen.getDisplayNearestPoint({ x: Math.round(x), y: Math.round(y) }).workArea;
  const [width, height] = win.getSize();
  const left = Math.min(Math.max(Math.round(x) - 80, area.x), area.x + area.width - width);
  const top = Math.min(Math.max(Math.round(y) - 16, area.y), area.y + area.height - height);
  win.setPosition(left, top);
}

ipcMain.on('window:set-title', (event, title) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  if (win) win.setTitle(title);
});

ipcMain.on('window:set-edited', (event, edited) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  if (win && isMac) win.setDocumentEdited(edited);
});

ipcMain.on('window:set-represented-file', (event, filePath) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  if (win && isMac) win.setRepresentedFilename(filePath || '');
});

ipcMain.on('window:close', (event) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  if (win) win.destroy();
});

ipcMain.handle('shell:open-external', async (_e, url) => {
  if (/^https?:/.test(url)) await shell.openExternal(url);
});

ipcMain.handle('shell:show-item', (_e, filePath) => {
  if (typeof filePath === 'string' && filePath) shell.showItemInFolder(filePath);
});

// The renderer owns the key bindings; the menu just mirrors them.
ipcMain.on('menu:accelerators', (_e, map) => {
  if (!map || typeof map !== 'object') return;
  const next = JSON.stringify(map);
  if (next === JSON.stringify(accelerators)) return;
  accelerators = map;
  buildMenu();
});

// ---------------------------------------------------------------- lifecycle

// macOS "Open with" / dock drop
const pendingFiles = [];
app.on('open-file', (event, filePath) => {
  event.preventDefault();
  if (app.isReady()) openPath(filePath);
  else pendingFiles.push(filePath);
});

app.whenReady().then(() => {
  registerFileProtocol();
  buildMenu();
  if (isMac && devIcon) app.dock.setIcon(devIcon);
  const cliFile = process.argv.slice(devServer ? 2 : 1).find((a) => /\.(md|markdown|mdown|mkd|txt)$/i.test(a));
  let first;
  if (pendingFiles.length) {
    // One window, one tab per file.
    first = createWindow(pendingFiles[0]);
    const rest = pendingFiles.slice(1);
    if (rest.length) {
      first.webContents.once('did-finish-load', () => rest.forEach((f) => openPath(f)));
    }
  } else {
    first = createWindow(cliFile || null);
  }

  // Development affordance: run a script against the freshly created window
  // (used by `npm run smoke` to drive the UI and capture screenshots).
  if (process.env.JMD_SMOKE) {
    require(path.resolve(process.env.JMD_SMOKE))(first, { app });
  }

  app.on('activate', () => {
    if (BrowserWindow.getAllWindows().length === 0) createWindow();
  });

  checkOnStartup();
});

app.on('window-all-closed', () => {
  if (!isMac) app.quit();
});
