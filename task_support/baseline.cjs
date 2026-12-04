const {JSDOM} = require('./runtime/node_modules/jsdom');
const fs = require('node:fs');
const assert = require('node:assert/strict');
const path = require('node:path');
const files = ['intro','Constants','TreeWalker','Node','Range','KeyHandlers','Clean','Clipboard','Editor','exports','outro'];
const dom = new JSDOM('<!doctype html><div id="editor" contenteditable="true"></div>', {pretendToBeVisual:true,runScripts:'outside-only'});
const win = dom.window;
win.eval(files.map(name => fs.readFileSync(path.join('source',name+'.js'),'utf8')).join('\n'));
const root = win.document.querySelector('#editor');
const editor = new win.Squire(root);
const settle = () => new Promise(resolve => win.setTimeout(resolve, 0));
const select = (node, from, to) => { const r=win.document.createRange();r.setStart(node,from);r.setEnd(node,to);editor.setSelection(r);return r; };
(async () => {
  editor.setHTML('<div>甲中文乙</div>');
  await settle();
  select(root.firstChild.firstChild,1,3);
  editor.bold();
  await settle();
  assert.equal(root.textContent,'甲中文乙');
  assert.equal(root.querySelector('b').textContent,'中文');
  assert(editor.hasFormat('B',{},select(root.querySelector('b').firstChild,0,2)));
  editor.undo(); await settle();
  assert.equal(root.querySelector('b'),null);
  assert.equal(root.textContent,'甲中文乙');
  editor.redo(); await settle();
  assert.equal(root.querySelector('b').textContent,'中文');
  console.log('FORMAT_BASELINE_OK text=甲中文乙 bold=中文 undo=plain redo=bold');
  // Gap witness: assertions of the original behavior, not the requested behavior.
  if (process.argv.includes('--witness')) {
  editor.setHTML('<div>甲中乙</div>'); await settle();
  select(root.firstChild.firstChild,1,2);
  root.dispatchEvent(new win.CompositionEvent('compositionstart',{bubbles:true,data:''}));
  editor.italic(); await settle();
  assert.equal(root.querySelector('i').textContent,'中');
  root.dispatchEvent(new win.CompositionEvent('compositionend',{bubbles:true,data:'中'}));
  console.log('UPSTREAM_GAP_CONFIRMED inline_command_mutates_during_composition');
  }
  editor.destroy();dom.window.close();
})().catch(error=>{console.error(error);dom.window.close();process.exitCode=1;});
