// Three-layer drawing-tool keyboard example.
//
// Layer model (context stack, global at the bottom):
//   global  - the editor canvas; ctrl+s saves the document
//   panel   - a tool panel opened over the editor; reuses ctrl+s for
//             "duplicate selection", ctrl+p opens the command popover
//   popover - a command popover; reuses ctrl+s for "run focused command",
//             escape closes it and returns focus to the panel
//
// The same physical combo (ctrl+s) is bound in every layer; only the topmost
// layer holding it ever responds. Opening or closing a layer while keys are
// held never fakes a key release. The text field demonstrates IME input:
// composition events quarantine keys so Chinese typing cannot run commands.

import keyboardJS from '../index.js';

const stackEl    = document.getElementById('stack');
const logEl      = document.getElementById('log');
const openPanel  = document.getElementById('open-panel');
const closePanel = document.getElementById('close-panel');
const openPop    = document.getElementById('open-popover');
const closePop   = document.getElementById('close-popover');
const imeField   = document.getElementById('ime-field');

function render(message) {
  stackEl.textContent = keyboardJS.getContextStack().join(' > ');
  const line = document.createElement('div');
  line.textContent = '[' + stackEl.textContent + '] ' + message;
  logEl.insertBefore(line, logEl.firstChild);
}

// ---- global: editor bindings -------------------------------------------------

keyboardJS.bind(
  'ctrl + s',
  (e) => { e.preventDefault?.(); render('global: save document (press)'); },
  (e) => render('global: save gesture released with keyup keyCode=' + e.keyCode)
);
keyboardJS.bindPress('ctrl + l', () => render('global: toggle layer grid'));

// ---- panel layer -------------------------------------------------------------

keyboardJS.withContext('panel', () => {
  // Same combo string as global, structurally the same KeyCombo: this binding
  // shadows the editor's save command while the panel is open.
  keyboardJS.bind(
    'ctrl+s',
    () => render('panel: duplicate selection (press)'),
    () => render('panel: duplicate released on the real keyup')
  );
  keyboardJS.bindPress('ctrl+p', () => {
    render('panel: opening command popover');
    openPopover();
  });
  keyboardJS.bindPress('escape', () => render('panel: escape (no popover open)'));
});

// ---- popover layer -----------------------------------------------------------

keyboardJS.withContext('popover', () => {
  keyboardJS.bind(
    'ctrl+s',
    null,
    () => render('popover: release-only binding still shadows global save')
  );
  keyboardJS.bindPress('enter', () => render('popover: run focused command'));
  keyboardJS.bindPress('escape', () => closePopover());
});

// A command whose callback changes the stack mid-input: ctrl+d inside the
// popover applies a command and closes the popover in the same gesture.
keyboardJS.withContext('popover', () => {
  keyboardJS.bindPress('ctrl+d', () => {
    render('popover: apply-and-close; the panel never sees this gesture');
    closePopover();
  });
});

function openPanelLayer() {
  keyboardJS.pushContext('panel');
  openPanel.disabled = true;
  closePanel.disabled = false;
  render('tool panel opened');
}

function closePanelLayer() {
  if (keyboardJS.getContext() === 'popover') { closePopover(); }
  keyboardJS.popContext();
  openPanel.disabled = false;
  closePanel.disabled = true;
  render('tool panel closed');
}

function closePopover() {
  if (keyboardJS.getContext() !== 'popover') { return; }
  keyboardJS.popContext();
  openPop.disabled = false;
  closePop.disabled = true;
  render('command popover closed');
}

function openPopover() {
  if (keyboardJS.getContext() !== 'panel') { return; }
  keyboardJS.pushContext('popover');
  openPop.disabled = true;
  closePop.disabled = false;
  render('command popover opened');
}

openPanel.addEventListener('click', openPanelLayer);
closePanel.addEventListener('click', closePanelLayer);
openPop.addEventListener('click', openPopover);
closePop.addEventListener('click', closePopover);

// Make the IME lifecycle visible. While composing, keys are quarantined and
// cannot trigger ctrl+s or any other drawing command.
imeField.addEventListener('compositionstart', () => render('IME compositionstart: commands suspended'));
imeField.addEventListener('compositionend', () =>
  render('IME compositionend: held keys stay quarantined until their real keyup'));

keyboardJS.watch(window, document);
render('ready');
