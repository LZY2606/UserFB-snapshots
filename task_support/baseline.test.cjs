const test = require('node:test');
const assert = require('node:assert/strict');
const {createWindow, load} = require('./host.cjs');

test('production prompt submits the live input through the actual button dispatcher', () => {
  const w = createWindow();
  try {
    const api = load(w); let captured;
    const dialog = api.prompt('Name', 'Release name', 'draft', (_, value) => {captured=value}, undefined);
    const input = dialog.elements.content.querySelector('input');
    assert.equal(input.value, 'draft'); input.value = 'release-42';
    assert.equal(dialog.isOpen(), true);
    dialog.__internal.buttons[0].element.click();
    assert.equal(captured, 'release-42'); assert.equal(dialog.isOpen(), false);
    assert.equal(api.dialog('prompt'), dialog);
    assert.equal(typeof api.flow, 'function');
    console.log('BASELINE prompt-real-button-input PASS; flow API present');
  } finally {w.close();}
});

test('existing synchronous false veto keeps confirm open', () => {
  const w = createWindow();
  try {
    const api = load(w); let calls=0;
    const dialog = api.confirm('Overwrite?', () => {calls++; return false});
    dialog.__internal.buttons[0].element.click();
    assert.equal(calls,1); assert.equal(dialog.isOpen(),true);
    api.closeAll(); assert.equal(dialog.isOpen(),false);
    console.log('BASELINE sync-veto-and-closeAll PASS');
  } finally {w.close();}
});

test('source starting point: callback Promise is a synchronous truthy value', async () => {
  const w = createWindow();
  try {
    const api = load(w); let settle;
    const decision = new Promise(resolve => {settle=resolve});
    const dialog = api.confirm('Continue?', () => decision);
    dialog.__internal.buttons[0].element.click();
    assert.equal(dialog.isOpen(),false);
    settle(false); await decision;
    assert.equal(dialog.isOpen(),false);
    console.log('BASELINE gap-no-async-result-or-resource-lifecycle OBSERVED');
  } finally {w.close();}
});

test('source starting point: onclosing only recognizes literal false', async () => {
  const w = createWindow();
  try {
    const api = load(w); let calls=0;
    const dialog=api.confirm('Close?').set('onclosing',()=>{calls++;return Promise.resolve(false)});
    api.closeAll();
    assert.equal(calls,1); assert.equal(dialog.isOpen(),false);
    await Promise.resolve();
    console.log('BASELINE closeAll-sync-close-path OBSERVED');
  } finally {w.close();}
});
