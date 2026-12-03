import './styles/themes.css';
import './styles/app.css';
import './styles/markdown.css';

import { Editor } from './editor/editor.js';
import { defineVimCommands } from './editor/vim.js';
import { Preview } from './preview/preview.js';
import { PreviewEditor } from './preview/wysiwyg.js';
import { PreviewFind } from './preview/find.js';
import {
  DEFAULT_THEME,
  DEFAULT_WIDTHS,
  THEMES,
  applyTheme,
  applyAccent,
  applyWidth,
  normalizeHex,
  normalizeWidths,
} from './themes.js';
import { exportDocument } from './export.js';
import { upgradeRendered } from './markdown/renderer.js';
import { loadAll, onLoaded } from './markdown/lazy.js';
import { TabBar, TAB_MIME } from './tabs.js';
import { createTransferCoordinator } from './transfer.js';
import { Shortcuts, formatAccel } from './shortcuts.js';
import { createSettingsPanel } from './settings-panel.js';
import { createAboutPanel } from './about-panel.js';

const bridge = window.jmd;
const $ = (id) => document.getElementById(id);

const el = {
  panes: $('panes'),
  editorPane: $('editor-pane'),
  previewPane: $('preview-pane'),
  preview: $('preview'),
  find: $('find'),
  findInput: $('find-input'),
  findCount: $('find-count'),
  findPrev: $('find-prev'),
  findNext: $('find-next'),
  findClose: $('find-close'),
  divider: $('divider'),
  tabbar: $('tabbar'),
  tabs: $('tabs'),
  newTabBtn: $('tab-new'),
  docPath: $('doc-path'),
  docPathText: $('doc-path-text'),
  statusLayout: $('status-layout'),
  statusWidth: $('status-width'),
  settingsBtn: $('btn-settings'),
  statusMode: $('status-mode'),
  statusVim: $('status-vim'),
  statusCounts: $('status-counts'),
  statusCursor: $('status-cursor'),
  statusMsg: $('status-msg'),
};

document.body.dataset.platform = bridge?.platform ?? 'browser';

// ------------------------------------------------------------------ settings

const SETTINGS_KEY = 'jmd.settings';
const settings = {
  theme: DEFAULT_THEME,
  accent: null,
  layout: 'split',
  split: 50,
  wide: false,
  widths: { ...DEFAULT_WIDTHS },
  wysiwyg: true,
  vim: false,
  shortcuts: null,
  settingsSection: 'appearance',
  ...readSettings(),
};

function readSettings() {
  try {
    return JSON.parse(localStorage.getItem(SETTINGS_KEY)) ?? {};
  } catch {
    return {};
  }
}

function saveSettings() {
  try {
    localStorage.setItem(SETTINGS_KEY, JSON.stringify(settings));
  } catch {
    /* storage unavailable; settings are best-effort */
  }
}

const shortcuts = new Shortcuts(settings.shortcuts);

// -------------------------------------------------------------------- render

const preview = new Preview(el.preview, el.previewPane);

const previewFind = new PreviewFind(
  el.preview,
  el.previewPane,
  {
    bar: el.find,
    input: el.findInput,
    count: el.findCount,
    prev: el.findPrev,
    next: el.findNext,
    close: el.findClose,
  },
  { onClose: () => (previewEditor.enabled ? previewEditor.focus() : editor.focus()) },
);

let renderHandle = 0;
function scheduleRender() {
  cancelAnimationFrame(renderHandle);
  renderHandle = requestAnimationFrame(() => {
    preview.render(editor.getValue());
    preview.syncAtomic();
    // A re-render leaves the find ranges pointing at replaced nodes.
    previewFind.reindex();
  });
}

const editor = new Editor(el.editorPane, {
  onChange: () => {
    scheduleRender();
    refreshChrome();
    refreshCounts();
  },
  onScroll: () => syncScroll('editor'),
  onCursor: (state) => refreshCursor(state),
  onVim: (status) => showVimStatus(status),
});

const previewEditor = new PreviewEditor({
  preview,
  editor,
  onCommit: () => {
    refreshChrome();
    refreshCounts();
    previewFind.reindex();
  },
  onAtomicClick: (line) => {
    // Read-only blocks (math, code, raw HTML) are edited in the source pane.
    // Only follow the click when that pane is already on screen: preview-only
    // stays put, and a drag that selected text (to copy it) is left alone.
    if (settings.layout !== 'split') return;
    if (!document.getSelection()?.isCollapsed) return;
    editor.goToLine(line);
    editor.focus();
  },
});

// ---------------------------------------------------------------- documents

/**
 * Open documents. Exactly one is `active`: its text lives in the editor view,
 * every other tab keeps a detached EditorState (so undo history, selection and
 * scroll position all survive a switch).
 * @typedef {{ id: number, path: string|null, saved: string,
 *             state: import('@codemirror/state').EditorState, previewScroll: number,
 *             transferTicket?: string|null, staged?: boolean }} Tab
 */
/** @type {Tab[]} */
const tabs = [];
/** @type {Tab|null} */
let active = null;
let tabSeq = 0;

/**
 * Invisible tabs holding documents a transfer has delivered but the main
 * process has not yet committed. They are excluded from the strip until they
 * either publish (join the real list) or are discarded on cancellation.
 * @type {Set<Tab>}
 */
const stagingTabs = new Set();
/** Transfer tickets this page is currently acting on, in either direction. */
const transfers = createTransferCoordinator();
/**
 * Save / Save As calls still in flight, keyed by the tab that started them.
 * A transfer waits on these, and the receipt is always applied to the tab that
 * asked — never to whichever tab happens to be active when it comes back.
 * @type {Map<Tab, Promise>}
 */
const pendingSaves = new Map();

const tabBar = new TabBar(el.tabs, {
  onSelect: (id) => activateTab(byId(id)),
  onClose: (id) => closeTab(byId(id)),
  onNew: () => newTab(),
  onReorder: (id, beforeId) => reorderTab(id, beforeId),
  onDetach: (id, at) => detachTab(byId(id), at),
});

el.newTabBtn.addEventListener('click', () => newTab());

function byId(id) {
  return tabs.find((tab) => tab.id === id) ?? null;
}

/** Current text of a tab, wherever it happens to live. */
function textOf(tab) {
  return tab === active ? editor.getValue() : tab.state.doc.toString();
}

function nameOf(tab) {
  const name = bridge?.basename?.(tab.path) ?? (tab.path ? tab.path.split(/[\\/]/).pop() : null);
  return name ?? 'Untitled';
}

function isTabDirty(tab) {
  return textOf(tab) !== tab.saved;
}

/** An untouched blank document — the one tab an opened file may take over. */
function isEmptyTab(tab) {
  return !tab.path && !isTabDirty(tab) && !textOf(tab);
}

function isDirty() {
  return active ? isTabDirty(active) : false;
}

function newTab({ path = null, content = '', activate = true, staged = false } = {}) {
  const tab = {
    id: ++tabSeq,
    path,
    saved: content,
    state: editor.createState(content),
    previewScroll: 0,
    editorScroll: 0,
    staged,
    transferTicket: null,
  };
  tabs.push(tab);
  if (staged) {
    stagingTabs.add(tab);
    return tab; // invisible: never activated, never shown in the strip
  }
  if (activate) activateTab(tab);
  else renderTabs();
  return tab;
}

/** Stash the live editor/preview position back into the active tab. */
function captureActive() {
  if (!active) return;
  active.state = editor.view.state;
  active.previewScroll = el.previewPane.scrollTop;
}

function activateTab(tab) {
  if (!tab || tab === active) return;
  const wasEditing = previewEditor.enabled;
  // Commits any pending in-preview edit into the outgoing document first.
  if (wasEditing) previewEditor.setEnabled(false);
  captureActive();

  active = tab;
  editor.setState(tab.state);
  // A tab frozen mid-transfer keeps its lock when it is shown; a normal tab
  // unlocks the shared editor. The detached state already carries the facet,
  // this keeps the live view in step after programmatic state swaps.
  editor.setLocked(isTabBusy(tab));
  preview.setBasePath(tab.path);
  preview.invalidate();
  preview.render(editor.getValue());
  preview.syncAtomic();
  previewFind.reindex();
  el.previewPane.scrollTop = tab.previewScroll;

  // The preview's editability follows the tab being entered: a frozen transfer
  // tab is never editable, every other tab keeps the global WYSIWYG preference.
  // Driving it from the setting (not the previous tab's state) is what lets the
  // other tabs stay fully editable after a transfer turned this one off.
  const wantEditing = settings.wysiwyg && !isTabBusy(tab);
  if (previewEditor.enabled !== wantEditing) previewEditor.setEnabled(wantEditing);
  renderTabs();
  tabBar.scrollIntoView(tab.id);
  refreshChrome();
  refreshCounts();
  if (previewEditor.enabled) previewEditor.focus();
  else editor.focus();
}

function stepTab(delta) {
  if (tabs.length < 2) return;
  const index = tabs.indexOf(active);
  activateTab(tabs[(index + delta + tabs.length) % tabs.length]);
}

function selectTabIndex(index) {
  if (index >= 0 && index < tabs.length) activateTab(tabs[index]);
}

function reorderTab(id, beforeId) {
  const tab = byId(id);
  if (!tab || isTabBusy(tab)) return;
  tabs.splice(tabs.indexOf(tab), 1);
  const target = beforeId == null ? tabs.length : tabs.findIndex((t) => t.id === beforeId);
  tabs.splice(target < 0 ? tabs.length : target, 0, tab);
  renderTabs();
}

/**
 * Dropping a tab outside the window moves that document — unsaved text and
 * all — to wherever it was let go: onto another jmd window, which takes it
 * over, or onto nothing, which opens a window of its own. The main process
 * owns that decision, since only it knows where the other windows are.
 *
 * The move is acknowledged end to end: this call only freezes the tab and
 * asks the main process to open a transfer. The tab itself is removed later,
 * in `finalizeTransfer`, once the receiver has staged and answered for it. If
 * a save is still in flight the move waits for it, and a failed or cancelled
 * save ends the move with the tab exactly where it was.
 */
async function detachTab(tab, at) {
  if (!tab || !bridge?.detachTab) return false;
  if (transfers.busyTab(tab)) return false;

  // Handing a document over while its bytes are being written would race the
  // receipt. Wait for this tab's own save/Save As to settle first.
  const saveInFlight = pendingSaves.get(tab);
  if (saveInFlight) {
    const saved = await saveInFlight;
    if (!saved) {
      flash(`Move cancelled — ${nameOf(tab)} was not saved`);
      return false;
    }
  }

  const previousActive = active;
  let started;
  try {
    started = await bridge.detachTab({
      path: tab.path,
      content: textOf(tab),
      saved: tab.saved,
      x: at?.x ?? 0,
      y: at?.y ?? 0,
      // A window's only tab can join another window, but pulling it into a new
      // one would just close this window and open an identical one.
      lone: tabs.length < 2,
    });
  } catch {
    return false;
  }
  if (!started || !started.ticket) return false;

  const record = transfers.beginOutgoing(started.ticket, tab, previousActive);
  if (!record) return false;
  tab.transferTicket = started.ticket;
  // Freeze the document for the duration: no editing, saving, closing or
  // second drag. Other tabs in this window keep working normally.
  if (tab === active) editor.setLocked(true);
  if (tab === active && previewEditor.enabled) previewEditor.setEnabled(false);
  renderTabs();
  flash(`Moving ${nameOf(tab)}…`);
  return true;
}

/**
 * Receiver side of a transfer. The document is parked in an invisible staging
 * tab — never an editable, visible tab — and only reported ready once it has
 * been fully installed. Repeated deliveries of the same ticket are ignored.
 */
function adoptTab({ ticket, document }) {
  if (!ticket || !document) return;
  // A repeated delivery for a live ticket must not build a second tab.
  if (transfers.incoming.has(ticket)) return;
  const tab = newTab({
    path: document.path ?? null,
    content: document.content ?? '',
    activate: false,
    staged: true,
  });
  tab.saved = document.saved ?? document.content ?? '';
  tab.transferTicket = ticket;
  const staged = transfers.stageIncoming(ticket, tab, document);
  if (!staged) { // the ticket had already settled — drop the just-made tab
    discardTab(tab);
    return;
  }
  // The whole preparation for this document is now done: the detached editor
  // state, saved baseline and path are installed in the staged tab. Answer for
  // this renderer instance; the main process checks who is answering.
  bridge?.transferReady?.({ ticket });
}

/** Main-process commit: publish the staged tab once and make it active. */
function commitIncomingTransfer({ ticket }) {
  const record = transfers.publishIncoming(ticket);
  if (!record) return;
  const tab = record.tab;
  if (!tabs.includes(tab)) return;
  stagingTabs.delete(tab);
  tab.staged = false;
  tab.transferTicket = null;
  activateTab(tab);
  refreshChrome();
  refreshCounts();
  flash(`Moved ${nameOf(tab)} here`);
}

/**
 * Source-side release. Only when this arrives may the original copy go, and
 * the tab's text, saved baseline, path, dirty and selection have all travelled
 * with the document already.
 */
function finalizeTransfer({ ticket }) {
  const record = transfers.takeOutgoing(ticket);
  if (!record) return;
  const tab = record.tab;
  tab.transferTicket = null;
  removeTab(tab);
}

/**
 * Either side of an aborted move. The receiver drops its invisible staging tab;
 * the source unfreezes its document and restores the tab that was active when
 * the move began, with every byte and bit of state untouched.
 */
function cancelTransfer({ ticket }) {
  const staged = transfers.discardIncoming(ticket);
  if (staged && tabs.includes(staged.tab)) {
    discardTab(staged.tab);
  }
  const outgoing = transfers.cancelOutgoing(ticket);
  if (!outgoing) return;
  const tab = outgoing.tab;
  tab.transferTicket = null;
  if (tab === active) {
    editor.setLocked(false);
    // The freeze switched preview editing off; restore it where the layout uses it.
    if (settings.wysiwyg && !previewEditor.enabled) previewEditor.setEnabled(true);
  }
  renderTabs();
  if (outgoing.previousActive && outgoing.previousActive !== tab && tabs.includes(outgoing.previousActive)) {
    activateTab(outgoing.previousActive);
  }
  refreshChrome();
  flash('Move cancelled');
}

/** Remove a tab without any close prompt — staging tabs were never user-visible. */
function discardTab(tab) {
  const index = tabs.indexOf(tab);
  if (index < 0) return;
  tabs.splice(index, 1);
  stagingTabs.delete(tab);
}

/**
 * Close a tab, asking about unsaved work first. Closing the last tab closes
 * the window, the way every other tabbed macOS app behaves.
 * @returns {Promise<boolean>} whether it actually closed
 */
async function closeTab(tab) {
  if (!tab) return false;
  // A document mid-transfer still has this tab as its only reliable owner;
  // closing it is refused until the move commits or is cancelled.
  if (isTabBusy(tab)) {
    flash('This tab is being moved to another window');
    return false;
  }
  if (isTabDirty(tab)) {
    activateTab(tab);
    const choice = (await bridge?.confirmClose(nameOf(tab))) ?? 'discard';
    if (choice === 'cancel') return false;
    if (choice === 'save' && !(await save())) return false;
  }
  return removeTab(tab);
}

/** Drop a tab from the strip, with no questions asked about its contents. */
function removeTab(tab) {
  const index = tabs.indexOf(tab);
  if (index < 0) return false;
  // Resolve the visible successor before splicing, by position among the tabs
  // the user actually sees — invisible staging tabs must not skew the choice.
  const visibleBefore = tabs.filter((candidate) => !stagingTabs.has(candidate));
  const visibleIndex = visibleBefore.indexOf(tab);
  tabs.splice(index, 1);
  stagingTabs.delete(tab);
  // Staging tabs are invisible occupants; only real tabs count toward closing.
  if (!tabs.some((candidate) => !stagingTabs.has(candidate))) {
    if (bridge) {
      closing = true;
      bridge.closeWindow();
      return true;
    }
    active = null;
    newTab({ content: '' });
    return true;
  }
  if (active === tab) {
    const visibleAfter = tabs.filter((candidate) => !stagingTabs.has(candidate));
    active = null;
    activateTab(visibleAfter[Math.min(Math.max(visibleIndex, 0), visibleAfter.length - 1)]);
  } else {
    renderTabs();
  }
  return true;
}

/** A tab frozen while its document is being handed to another window. */
function isTabBusy(tab) {
  return transfers.busyTab(tab);
}

function renderTabs() {
  syncWatches();
  tabBar.render(
    tabs.filter((tab) => !stagingTabs.has(tab)).map((tab) => ({
      id: tab.id,
      name: nameOf(tab),
      path: tab.path,
      dirty: isTabDirty(tab),
      busy: isTabBusy(tab),
    })),
    active?.id ?? null,
  );
}

// ------------------------------------------------------ following the disk

/** The set of paths the main process is currently watching for us. */
let watching = '';

function syncWatches() {
  const paths = [...new Set(
    tabs.filter((tab) => !stagingTabs.has(tab)).map((tab) => tab.path).filter(Boolean),
  )].sort();
  const key = paths.join('\n');
  if (key === watching) return;
  watching = key;
  bridge?.watchFiles?.(paths);
}

/**
 * What this window last wrote to each path. A save is a change to the file
 * like any other, and this is what tells the two apart.
 * @type {Map<string, string>}
 */
const lastWritten = new Map();

/**
 * An open file changed underneath us. A tab with no unsaved work follows the
 * file; one with unsaved work keeps it and says so, because there is no
 * version of "reload" that does not throw the user's own text away.
 *
 * The decision is always made on the tab's *contents*, never on its path
 * alone: two tabs may now share a path (a transferred document is never merged
 * by path), and a disk event must not mark an unrelated unsaved copy as saved.
 * Tabs parked in staging or frozen mid-transfer are not touched at all.
 */
function fileChangedOnDisk(path, content) {
  if (lastWritten.get(path) === content) return; // our own save, coming back
  for (const tab of tabs) {
    if (tab.path !== path) continue;
    if (stagingTabs.has(tab) || isTabBusy(tab)) continue;
    if (textOf(tab) === content) {
      tab.saved = content;
      continue;
    }
    if (isTabDirty(tab)) {
      flash(`${nameOf(tab)} changed on disk — your unsaved version is kept`);
      continue;
    }
    reloadTab(tab, content);
    flash(`Reloaded ${nameOf(tab)}`);
  }
  refreshChrome();
}

/** Replace a tab's text with what is now on disk, keeping the reader in place. */
function reloadTab(tab, content) {
  if (tab !== active) {
    tab.state = editor.createState(content);
    tab.saved = content;
    return;
  }
  const line = editor.topLine();
  const wasEditing = previewEditor.enabled;
  if (wasEditing) previewEditor.setEnabled(false);
  editor.setValue(content, { silent: true });
  tab.saved = content;
  preview.invalidate();
  preview.render(content);
  preview.syncAtomic();
  previewFind.reindex();
  editor.scrollToLine(line);
  preview.scrollToLine(line);
  if (wasEditing) previewEditor.setEnabled(true);
  refreshCounts();
}

/**
 * Show a file: focus the tab that already holds it, take over an untouched
 * blank tab, or open a new one. A tab parked in transfer staging is never a
 * match — an incoming document stays its own independent tab until committed.
 */
function openInTab(path, content) {
  const existing = path
    ? tabs.find((tab) => tab.path === path && !stagingTabs.has(tab))
    : null;
  if (existing) {
    activateTab(existing);
    if (!isTabDirty(existing)) loadDocument(path, content);
    return existing;
  }
  if (active && isEmptyTab(active)) {
    loadDocument(path, content);
    return active;
  }
  return newTab({ path, content });
}

/** Replace the active tab's document. */
function loadDocument(path, content) {
  if (!active) return newTab({ path, content });
  const wasEditing = previewEditor.enabled;
  if (wasEditing) previewEditor.setEnabled(false);
  active.path = path;
  active.saved = content;
  active.previewScroll = 0;
  editor.setState(editor.createState(content));
  preview.setBasePath(path);
  preview.invalidate();
  preview.render(content);
  preview.syncAtomic();
  previewFind.reindex();
  el.previewPane.scrollTop = 0;
  if (wasEditing) previewEditor.setEnabled(true);
  renderTabs();
  refreshChrome();
  refreshCounts();
  return active;
}

/** Open native files dropped anywhere on the window, one document per tab. */
async function openDroppedPaths(paths) {
  const supported = paths.filter((path) => /\.(?:md|markdown|mdown|mkd|txt)$/i.test(path));
  if (!supported.length) {
    flash('Drop a Markdown or text file to open it.');
    return 0;
  }
  let opened = 0;
  for (const path of supported) {
    try {
      const file = await bridge.readFile(path);
      openInTab(file.path, file.content);
      opened++;
    } catch (error) {
      console.error(`Could not open dropped file: ${path}`, error);
      flash(`Could not open ${bridge?.basename?.(path) ?? 'file'}.`);
    }
  }
  return opened;
}

// A tab dragged out of another jmd window can be let go anywhere over this one,
// and the move is answered through the main process. The drop itself must do
// nothing here: left alone, the editable preview would take the drag's text and
// write the tab's id into the document.
window.addEventListener(
  'drop',
  (event) => {
    if (tabBar.draggingId != null) return; // a drag from our own strip
    if (!event.dataTransfer?.types.includes(TAB_MIME)) return;
    event.preventDefault();
    event.stopPropagation();
  },
  true,
);

let fileDragDepth = 0;
window.addEventListener('dragenter', (event) => {
  if (!event.dataTransfer?.types.includes('Files')) return;
  event.preventDefault();
  fileDragDepth++;
  document.body.classList.add('is-file-dragging');
}, true);
window.addEventListener('dragover', (event) => {
  if (!event.dataTransfer?.types.includes('Files')) return;
  event.preventDefault();
  event.dataTransfer.dropEffect = 'copy';
}, true);
window.addEventListener('dragleave', (event) => {
  if (!event.dataTransfer?.types.includes('Files')) return;
  fileDragDepth = Math.max(0, fileDragDepth - 1);
  if (!fileDragDepth) document.body.classList.remove('is-file-dragging');
}, true);
window.addEventListener('drop', (event) => {
  if (!event.dataTransfer?.files.length) return;
  event.preventDefault();
  fileDragDepth = 0;
  document.body.classList.remove('is-file-dragging');
  event.stopPropagation();
  const paths = Array.from(event.dataTransfer.files, (file) => bridge?.droppedFilePath?.(file)).filter(Boolean);
  openDroppedPaths(paths);
}, true);

// ------------------------------------------------------------------- chrome

function refreshChrome() {
  const label = active ? nameOf(active) : 'Untitled';
  const dirty = isDirty();
  renderTabs();
  refreshPath();
  bridge?.setTitle(`${dirty ? '● ' : ''}${label} — jmd`);
  bridge?.setEdited(dirty);
  bridge?.setRepresentedFile(active?.path ?? '');
}

/** The absolute path, sitting quietly in the status bar. */
function refreshPath() {
  const path = active?.path ?? null;
  el.docPath.hidden = !path;
  if (!path) return;
  // Keep the actual absolute path in the document. CSS may ellipsize it when
  // the window is narrow, while the title always exposes the complete value.
  el.docPathText.textContent = path;
  el.docPath.title = `${path}\n${revealLabel()}`;
}

function revealLabel() {
  const where = bridge?.platform === 'darwin' ? 'Finder' : bridge?.platform === 'win32' ? 'Explorer' : 'file manager';
  const accel = shortcuts.primary('file.reveal');
  return `Reveal in ${where}${accel ? ` (${formatAccel(accel)})` : ''}`;
}

function revealActive() {
  if (!active?.path) {
    flash('Save the document first to reveal it.');
    return;
  }
  bridge?.showInFolder(active.path);
}

el.docPath.addEventListener('click', () => revealActive());
el.statusWidth.addEventListener('click', () => setWide(!settings.wide));

let statusTimer = null;
function flash(message) {
  el.statusMsg.textContent = message;
  el.statusMsg.style.opacity = '1';
  clearTimeout(statusTimer);
  statusTimer = setTimeout(() => {
    el.statusMsg.style.opacity = '0';
  }, 2200);
}

function refreshCounts() {
  const { words, chars, lines } = editor.stats();
  el.statusCounts.textContent = `${words} words · ${chars} chars · ${lines} lines`;
}

/**
 * Caret position, refreshed far more often than the counts beside it — every
 * arrow key moves it — so it deliberately does no work over the document.
 * @param {import('@codemirror/state').EditorState} [state]
 */
function refreshCursor(state) {
  const { line, column, selected } = editor.cursor(state);
  const span = selected ? ` (${selected} selected)` : '';
  el.statusCursor.textContent = `Ln ${line}, Col ${column}${span}`;
}

// --------------------------------------------------------------- scroll sync

/**
 * Which pane the user last drove; the other one follows. Deliberately keyed to
 * real interaction rather than hover — otherwise leaving the pointer over the
 * preview would stop it from following what you type in the editor.
 */
let scrollLeader = 'editor';
let syncingUntil = 0;

for (const [pane, name] of [[el.editorPane, 'editor'], [el.previewPane, 'preview']]) {
  const claim = () => {
    scrollLeader = name;
  };
  for (const type of ['wheel', 'keydown', 'mousedown', 'touchstart', 'focusin']) {
    pane.addEventListener(type, claim, { passive: true, capture: true });
  }
}

el.previewPane.addEventListener('scroll', () => syncScroll('preview'), { passive: true });

function syncScroll(source) {
  if (settings.layout !== 'split') return;
  if (source !== scrollLeader) return;
  if (performance.now() < syncingUntil) return;
  syncingUntil = performance.now() + 60;
  if (source === 'editor') preview.scrollToLine(editor.topLine());
  else editor.scrollToLine(preview.topLine());
}

// -------------------------------------------------------------------- layout

function setLayout(layout) {
  settings.layout = layout;
  el.panes.className = `layout-${layout}`;
  el.statusLayout.textContent = ({ editor: 'Editor', split: 'Split', preview: 'Preview' })[layout];
  el.statusLayout.dataset.layout = layout;
  // The preview must be visible for in-preview editing to make sense; with the
  // preview alone on screen, editing it is the only thing the pane is good for.
  if (layout === 'editor') previewFind.hide();
  if (layout === 'editor' && previewEditor.enabled) setWysiwyg(false);
  if (layout === 'preview' && !previewEditor.enabled) setWysiwyg(true);
  refreshVimStatus();
  saveSettings();
  requestAnimationFrame(() => editor.view.requestMeasure());
}

function setSplit(percent) {
  const clamped = Math.min(80, Math.max(20, percent));
  settings.split = clamped;
  el.panes.style.setProperty('--split', `${clamped}%`);
  saveSettings();
}

/**
 * Wide mode. Both panes read `--measure`, so the editor and the preview widen
 * together and the setting outlives the window.
 */
function setWide(wide) {
  settings.wide = !!wide;
  settings.widths = applyWidth({ wide: settings.wide, widths: settings.widths });
  el.statusWidth.textContent = settings.wide ? 'Wide' : 'Normal';
  el.statusWidth.dataset.width = settings.wide ? 'wide' : 'normal';
  saveSettings();
  settingsPanel?.syncAppearance();
  requestAnimationFrame(() => editor.view.requestMeasure());
}

/** Change either stored width; the one in force takes effect immediately. */
function setWidths(widths) {
  settings.widths = applyWidth({ wide: settings.wide, widths: { ...settings.widths, ...widths } });
  saveSettings();
  settingsPanel?.syncAppearance();
  requestAnimationFrame(() => editor.view.requestMeasure());
}

function setWysiwyg(enabled) {
  if (enabled && settings.layout === 'editor') setLayout('split');
  previewEditor.setEnabled(enabled);
  settings.wysiwyg = enabled;
  el.statusMode.textContent = enabled ? 'Preview editing' : 'Source';
  saveSettings();
  if (enabled) el.preview.focus();
}

/**
 * Vim mode, which belongs to the source pane. Turning it on hands the caret
 * back to the editor: keys typed in the preview are the preview's, so leaving
 * the user there would make the setting look broken.
 */
function setVim(enabled, { announce = true } = {}) {
  settings.vim = !!enabled;
  editor.setVim(settings.vim);
  saveSettings();
  settingsPanel?.syncEditor();
  refreshVimStatus();
  if (!announce) return;
  if (settings.vim) {
    // Preview-only hides the source pane outright, and in-preview editing takes
    // the keyboard away from it; vim needs it on screen and in charge.
    if (settings.layout === 'preview') setLayout('split');
    if (previewEditor.enabled) setWysiwyg(false);
    editor.focus();
  }
  flash(`Vim mode ${settings.vim ? 'on' : 'off'}`);
}

/** Last reading from the editor, kept so the layout can hide and restore it. */
let vimStatus = null;

function showVimStatus(status) {
  vimStatus = status;
  refreshVimStatus();
}

/**
 * The vim reading in the status bar. It describes the source pane, so it goes
 * away with that pane rather than reporting a mode nothing is listening in.
 */
function refreshVimStatus() {
  const showing = !!vimStatus && settings.layout !== 'preview';
  el.statusVim.hidden = !showing;
  if (!showing) return;
  el.statusVim.textContent = vimStatus.pending
    ? `${vimStatus.label} ${vimStatus.pending}`
    : vimStatus.label;
  el.statusVim.dataset.mode = vimStatus.kind;
}

// Divider drag
{
  let dragging = false;
  const onMove = (event) => {
    if (!dragging) return;
    const rect = el.panes.getBoundingClientRect();
    setSplit(((event.clientX - rect.left) / rect.width) * 100);
  };
  el.divider.addEventListener('mousedown', (event) => {
    dragging = true;
    event.preventDefault();
    document.body.style.cursor = 'col-resize';
  });
  window.addEventListener('mousemove', onMove);
  window.addEventListener('mouseup', () => {
    if (!dragging) return;
    dragging = false;
    document.body.style.cursor = '';
    editor.view.requestMeasure();
  });
  el.divider.addEventListener('dblclick', () => setSplit(50));
  el.divider.addEventListener('keydown', (event) => {
    if (event.key === 'ArrowLeft') setSplit(settings.split - 2);
    if (event.key === 'ArrowRight') setSplit(settings.split + 2);
  });
}

// ----------------------------------------------------------------- skin

function setTheme(id) {
  settings.theme = applyTheme(id);
  bridge?.setBackground?.(getComputedStyle(document.documentElement).getPropertyValue('--bg').trim());
  saveSettings();
  settingsPanel?.syncAppearance();
}

function setAccent(color) {
  settings.accent = applyAccent(normalizeHex(color));
  saveSettings();
  settingsPanel?.syncAppearance();
}

// ------------------------------------------------------------------ finding

/**
 * ⌘F searches whichever pane the user is working in: the rendered document
 * when the preview has focus (or is all there is on screen), the source
 * otherwise.
 */
function openFind() {
  const previewIsWhereTheUserIs =
    settings.layout === 'preview' ||
    (settings.layout === 'split' && el.previewPane.contains(document.activeElement));
  if (previewIsWhereTheUserIs) previewFind.show();
  else editor.openSearch();
}

/** Search the rendered document explicitly, whichever pane has focus. */
function findInPreview() {
  if (settings.layout === 'editor') setLayout('split');
  previewFind.show();
}

// ---------------------------------------------------------- preview affordances

// Links open in the real browser rather than navigating the app.
el.preview.addEventListener('click', (event) => {
  const anchor = event.target.closest?.('a[href]');
  if (!anchor) return;
  const href = anchor.getAttribute('href');
  if (href?.startsWith('#')) return; // let in-document anchors work
  event.preventDefault();
  if (/^https?:/i.test(href)) bridge?.openExternal(href);
});

// Toggling a task checkbox rewrites the source line.
el.preview.addEventListener('change', (event) => {
  const box = event.target;
  if (!box.classList?.contains('task-checkbox')) return;
  const line = Number(box.dataset.line);
  if (!Number.isFinite(line) || line < 0) return;
  const text = editor.getLines(line, line + 1);
  const updated = box.checked
    ? text.replace(/^(\s*(?:[-*+]|\d+[.)])\s+)\[ \]/, '$1[x]')
    : text.replace(/^(\s*(?:[-*+]|\d+[.)])\s+)\[[xX]\]/, '$1[ ]');
  if (updated === text) return;
  editor.replaceLines(line, line + 1, updated, { silent: false });
});

// Clicking preview text in source mode jumps the editor caret to that block.
el.preview.addEventListener('dblclick', (event) => {
  if (previewEditor.enabled) return;
  let node = event.target;
  while (node && node !== el.preview && !node.hasAttribute?.('data-line')) node = node.parentElement;
  const line = Number(node?.getAttribute?.('data-line'));
  if (!Number.isFinite(line)) return;
  editor.goToLine(line);
  editor.focus();
});

// ---------------------------------------------------------------- file access

/**
 * Save (or Save As) the given tab. The tab that *asks* is the tab the receipt
 * is applied to: switching to another tab while the native dialog or write is
 * in flight never moves the new path/saved baseline onto the now-active tab.
 * `saved` is exactly the bytes that were written, so anything typed while
 * waiting stays dirty. A tab frozen mid-transfer cannot be saved.
 */
async function save({ as = false, tab = active } = {}) {
  if (!tab) return false;
  if (isTabBusy(tab)) return false;
  // A second save on the same tab joins the one already in flight instead of
  // racing its receipt (and the transfer wait in detachTab).
  const inFlight = pendingSaves.get(tab);
  if (inFlight) return inFlight;

  const wasActive = tab === active;
  if (wasActive) previewEditor.commit({ rerender: true });
  const content = textOf(tab);

  const request = (async () => {
    const result = as
      ? await bridge?.saveAs({ path: tab.path, content })
      : await bridge?.save({ path: tab.path, content });
    if (!result) return false; // write failed, or the Save As dialog was cancelled
    // Apply to the requesting tab only — `active` may be a different tab now.
    tab.path = result.path;
    tab.saved = content;
    lastWritten.set(result.path, content);
    if (tab === active) preview.setBasePath(result.path);
    refreshChrome();
    flash(`Saved ${bridge?.basename?.(result.path) ?? ''}`);
    return true;
  })();

  pendingSaves.set(tab, request);
  try {
    return await request;
  } finally {
    pendingSaves.delete(tab);
  }
}

function buildExportHtml() {
  previewEditor.commit({ rerender: true });
  return exportDocument({
    title: (bridge?.basename?.(active?.path) ?? 'Untitled').replace(/\.[^.]+$/, ''),
    bodyHtml: el.preview.innerHTML,
    theme: settings.theme,
    // The export reads the way the document does on screen, wide mode included.
    width: settings.wide ? settings.widths.wide : settings.widths.normal,
  });
}

async function exportHtml() {
  // An export is read without jmd, so it must not carry the plain-text stand-ins.
  await loadAll();
  upgradeRendered(el.preview);
  const html = buildExportHtml();
  const result = await bridge?.exportHtml({ path: active?.path, html });
  if (result) flash(`Exported ${bridge?.basename?.(result.path) ?? ''}`);
}

/**
 * The `:` line acts on the document in front of you: `:w` saves it, `:q` closes
 * its tab (and, as the last one, the window), `!` skips the questions.
 */
defineVimCommands({
  write: (name) => {
    if (name) flash(`":w ${name}" is not supported — use Save As`);
    else save();
  },
  writeQuit: async () => {
    if (await save()) removeTab(active);
  },
  quit: (force) => {
    // Even a forced quit cannot drop a tab whose transfer has not committed.
    if (active && isTabBusy(active)) {
      flash('This tab is being moved to another window');
      return;
    }
    return force ? removeTab(active) : closeTab(active);
  },
  quitAll: (force) => {
    if (active && isTabBusy(active)) {
      flash('This tab is being moved to another window');
      return;
    }
    if (!force) return confirmThenClose();
    closing = true;
    bridge?.closeWindow();
  },
});

// ----------------------------------------------------------------- settings UI

const settingsPanel = createSettingsPanel({
  shortcuts,
  settings,
  onTheme: (id) => setTheme(id),
  onAccent: (color) => setAccent(color),
  onLayout: (layout) => setLayout(layout),
  onWide: (wide) => setWide(wide),
  onWidths: (widths) => setWidths(widths),
  onVim: (enabled) => setVim(enabled),
  onShortcuts: () => {
    settings.shortcuts = shortcuts.toJSON();
    saveSettings();
    publishShortcuts();
  },
  onSection: (section) => {
    if (settings.settingsSection === section) return;
    settings.settingsSection = section;
    saveSettings();
  },
});

el.settingsBtn.addEventListener('click', () => settingsPanel.toggle());

const aboutPanel = createAboutPanel({
  openExternal: (url) => bridge?.openExternal(url),
  versions: bridge?.versions,
});

// ------------------------------------------------------------------ actions

/** Everything a shortcut or a menu item can trigger, by action id. */
const ACTIONS = {
  'tab.new': () => newTab(),
  'tab.close': () => closeTab(active),
  'tab.next': () => stepTab(1),
  'tab.prev': () => stepTab(-1),
  'tab.last': () => selectTabIndex(tabs.length - 1),
  'layout.editor': () => setLayout('editor'),
  'layout.split': () => setLayout('split'),
  'layout.preview': () => setLayout('preview'),
  'view.wide': () => setWide(!settings.wide),
  'view.wysiwyg': () => setWysiwyg(!previewEditor.enabled),
  'editor.vim': () => setVim(!settings.vim),
  'find.preview': () => findInPreview(),
  'file.reveal': () => revealActive(),
  'app.settings': () => settingsPanel.toggle(),
  'app.about': () => aboutPanel.toggle(),
};
for (let i = 1; i <= 8; i++) ACTIONS[`tab.${i}`] = () => selectTabIndex(i - 1);

// The menu and the keyboard can both deliver the same action (on Windows and
// Linux a menu accelerator really is registered); ignore the echo.
let lastRun = { id: null, at: -1e9 };

function runAction(id) {
  const handler = ACTIONS[id];
  if (!handler) return false;
  const now = performance.now();
  if (lastRun.id === id && now - lastRun.at < 80) return true;
  lastRun = { id, at: now };
  handler();
  return true;
}

// Capture phase: shortcuts win over CodeMirror's own keymap.
window.addEventListener(
  'keydown',
  (event) => {
    if ((settingsPanel.isOpen || aboutPanel.isOpen) && event.key === 'Escape') return;
    const id = shortcuts.match(event);
    if (!id || !ACTIONS[id]) return;
    event.preventDefault();
    event.stopPropagation();
    runAction(id);
  },
  true,
);

/** Push the current bindings to the menu and to the buttons' tooltips. */
function publishShortcuts() {
  bridge?.setMenuAccelerators?.(shortcuts.menuAccelerators());
  const hint = (id) => {
    const accel = shortcuts.primary(id);
    return accel ? ` (${formatAccel(accel)})` : '';
  };
  el.settingsBtn.title = `Settings${hint('app.settings')}`;
  el.newTabBtn.title = `New tab${hint('tab.new')}`;
  el.statusWidth.title = `Toggle wide width${hint('view.wide')}`;
  refreshPath();
}

// ------------------------------------------------------------------ menu wiring

bridge?.onFileOpened(({ path, content }) => openInTab(path, content));
bridge?.onTabAdopt?.((payload) => adoptTab(payload));
bridge?.onTransferCommit?.((payload) => commitIncomingTransfer(payload));
bridge?.onTransferFinalize?.((payload) => finalizeTransfer(payload));
bridge?.onTransferCancel?.((payload) => cancelTransfer(payload));
bridge?.onFileChanged?.(({ path, content }) => fileChangedOnDisk(path, content));
bridge?.onMenuSave(() => save());
bridge?.onMenuSaveAs(() => save({ as: true }));
bridge?.onMenuExportHtml(() => exportHtml());
bridge?.onMenuFind(() => openFind());
bridge?.onMenuTheme((theme) => setTheme(theme));
bridge?.onMenuAction?.((id) => runAction(id));

// ------------------------------------------------------------- close handling

let closing = false;

/** Tabs the user actually owns; invisible staging tabs never prompt or count. */
function visibleTabs() {
  return tabs.filter((tab) => !stagingTabs.has(tab));
}

/**
 * Closing while a move is preparing aborts the move first. The source
 * documents are unfrozen and retained, then the ordinary unsaved-changes
 * prompt runs — nothing here destroys a window on the main process's behalf.
 */
function abortOutgoingForClose() {
  if (!transfers.outgoing.size) return;
  for (const record of [...transfers.outgoing.values()]) {
    bridge?.requestTransferCancel?.({ ticket: record.ticket });
    const local = transfers.cancelOutgoing(record.ticket);
    if (local) local.tab.transferTicket = null;
  }
  if (active) editor.setLocked(false);
  renderTabs();
}

window.addEventListener('beforeunload', (event) => {
  if (closing) return;
  abortOutgoingForClose();
  if (!visibleTabs().some(isTabDirty)) return;
  event.preventDefault();
  event.returnValue = '';
  confirmThenClose();
});

async function confirmThenClose() {
  for (const tab of visibleTabs()) {
    if (!isTabDirty(tab)) continue;
    activateTab(tab);
    const choice = await bridge?.confirmClose(nameOf(tab));
    if (choice === 'cancel') return;
    if (choice === 'save' && !(await save())) return;
    tab.saved = textOf(tab); // answered for; don't ask again on the way out
  }
  closing = true;
  bridge?.closeWindow();
}

// ------------------------------------------------------------------ debug hooks

// Surfaced for the smoke harness in test/smoke.cjs, and handy in devtools.
window.__jmdErrors = [];
window.addEventListener('error', (event) => window.__jmdErrors.push(String(event.message)));
window.addEventListener('unhandledrejection', (event) => window.__jmdErrors.push(String(event.reason)));
window.__jmd = {
  editor,
  preview,
  previewEditor,
  previewFind,
  openFind,
  setWysiwyg,
  setVim,
  setLayout,
  setWide,
  setWidths,
  setTheme,
  setAccent,
  loadDocument,
  fileChangedOnDisk,
  openInTab,
  openDroppedPaths,
  newTab,
  closeTab,
  detachTab,
  adoptTab,
  activateTab,
  syncScroll,
  save,
  exportHtml,
  buildExportHtml,
  settings,
  themes: THEMES,
  shortcuts,
  settingsPanel,
  aboutPanel,
  runAction,
  tabs,
  get activeTab() {
    return active;
  },
};

// ----------------------------------------------------------------- boot

// Math and code highlighting load after the first paint (see markdown/lazy.js).
// Whatever was rendered without them is brought up to date where it stands.
onLoaded(() => {
  if (upgradeRendered(el.preview)) previewFind.reindex();
});

setTheme(settings.theme);
setAccent(settings.accent);
setSplit(settings.split);
settings.widths = normalizeWidths(settings.widths);
setWide(settings.wide);
setLayout(['editor', 'split', 'preview'].includes(settings.layout) ? settings.layout : 'split');
// The boot sequence below decides where the caret lands, so no announcement.
setVim(settings.vim, { announce: false });
publishShortcuts();

(async () => {
  const initial = new URLSearchParams(location.search).get('file');
  if (initial && bridge) {
    try {
      const { path, content } = await bridge.readFile(initial);
      newTab({ path, content });
    } catch (error) {
      newTab({ content: `# Could not open file\n\n\`\`\`\n${String(error)}\n\`\`\`\n` });
    }
  } else {
    newTab({ content: '' });
  }
  if (settings.wysiwyg) setWysiwyg(true);
  else el.statusMode.textContent = 'Source';
  if (settings.wysiwyg) {
    previewEditor.focus();
    // Electron may activate the BrowserWindow just after renderer startup,
    // moving focus back to the web contents itself. Reassert the intended
    // empty-document caret once the first frame has been presented.
    requestAnimationFrame(() => previewEditor.focus());
  } else editor.focus();
  // Fetch them anyway once the window is up and idle, so the first fence or
  // formula typed is already highlighted.
  requestAnimationFrame(() => requestIdleCallback(() => loadAll(), { timeout: 2000 }));
})();
