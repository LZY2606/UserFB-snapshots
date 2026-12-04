const test = require('node:test');
const assert = require('node:assert/strict');
const {createWindow, load} = require('./host.cjs');

test('production open, content, footer, veto and close callbacks', () => {
  const w = createWindow();
  try {
    const tingle = load(w);
    let opened = 0, closed = 0, permit = false;
    const m = new tingle.modal({footer:true, onOpen(){opened++}, onClose(){closed++}, beforeClose(){return permit}});
    m.setContent('<input value="alpha">');
    const button = m.addFooterBtn('Save', 'save', () => {});
    assert.equal(button.textContent, 'Save');
    m.open();
    assert.equal(m.isOpen(), true);
    assert.equal(opened, 1);
    assert.equal(m.getContent().querySelector('input').value, 'alpha');
    const node = w.document.createElement('section'); node.textContent = 'replacement';
    m.setContent(node);
    assert.equal(m.getContent().firstChild, node);
    m.close();
    assert.equal(m.isOpen(), true); assert.equal(closed, 0);
    permit = true; m.close();
    assert.equal(m.isOpen(), false); assert.equal(closed, 1);
    assert.equal(w.document.body.classList.contains('tingle-enabled'), false);
    assert.equal(w.scrollRequests.length, 1); // request only, not native scrolling
    m.destroy(); assert.equal(w.document.querySelectorAll('.tingle-modal').length, 0);
    console.log('BASELINE normal-content-footer-veto PASS');
  } finally {w.close();}
});

test('stack: one Escape closes only the top layer and hands focus back', () => {
  const w = createWindow();
  try {
    const api = load(w);
    const launcher = w.document.querySelector('#launch'); launcher.focus();
    const a = new api.modal({stack:true}); const b = new api.modal({stack:true});
    a.setContent('<button>A</button>'); b.setContent('<button>B</button>');
    a.open(); b.open();
    assert.equal(a.isOpen(), true); assert.equal(b.isOpen(), true);
    // the top layer owns keyboard focus (first usable control in DOM order)
    assert.equal(w.document.activeElement, b.modalCloseBtn);
    w.document.dispatchEvent(new w.KeyboardEvent('keydown', {which:27, keyCode:27, key:'Escape', bubbles:true}));
    // a single Escape closes at most one layer
    assert.equal(b.isOpen(), false); assert.equal(a.isOpen(), true);
    // focus returns to the previous layer's first usable control
    assert.equal(w.document.activeElement, a.modalCloseBtn);
    w.document.dispatchEvent(new w.KeyboardEvent('keydown', {which:27, keyCode:27, key:'Escape', bubbles:true}));
    assert.equal(a.isOpen(), false);
    // last layer exits: focus returns to the pre-stack entry
    assert.equal(w.document.activeElement, launcher);
    assert.equal(w.document.body.classList.contains('tingle-enabled'), false);
    a.destroy(); b.destroy();
    console.log('BASELINE stack-escape-focus-handoff PASS');
  } finally {w.close();}
});

test('source starting point: closing child releases body while parent remains open', () => {
  const w = createWindow();
  try {
    const api = load(w); const a = new api.modal(); const b = new api.modal();
    a.open(); b.open(); b.close();
    assert.equal(a.isOpen(), true); assert.equal(b.isOpen(), false);
    assert.equal(w.document.body.classList.contains('tingle-enabled'), false);
    a.destroy(); b.destroy();
    console.log('BASELINE gap-body-lock-not-shared OBSERVED');
  } finally {w.close();}
});
