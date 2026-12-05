const assert = require('node:assert/strict');
const {environment} = require('./editor.cjs');
const env = environment();
try {
  const {CodeMirror:CM} = env, P = CM.Pos;
  const text = 'function outer() {\n  function inner() {\n    oldCall();\n  }\n}\ntail();';
  const cm = env.makeEditor(text), doc = cm.getDoc();
  cm.foldCode(1, {rangeFinder:() => ({from:P(1,20), to:P(3,2)}), clearOnEnter:false}, 'fold');
  cm.foldCode(0, {rangeFinder:() => ({from:P(0,18), to:P(4,0)}), clearOnEnter:false}, 'fold');
  const folds = doc.getAllMarks().filter(m => m.__isFold);
  assert.equal(folds.length, 2);
  assert.equal(cm.getWrapperElement().querySelectorAll('.CodeMirror-foldmarker').length, 1);
  const beforeHistory = doc.historySize().undo;
  assert.equal(beforeHistory, 0);
  doc.replaceRange('newCall', P(2,4), P(2,11), 'edit-check');
  assert.equal(doc.getLine(2), '    newCall();');
  assert.equal(doc.getAllMarks().filter(m => m.__isFold).length, 2);
  doc.undo();
  assert.equal(doc.getValue(), text);
  doc.redo();
  assert.equal(doc.getLine(2), '    newCall();');
  doc.replaceRange('// header\n', P(0,0), P(0,0), 'header-check');
  const outer = folds.find(m => m.find().from.line === 1);
  assert.ok(outer);
  assert.equal(outer.find().to.line, 5);
  console.log('BASELINE editor: nested fold render, native mapping and undo/redo PASS');
  if (require.main === module) {
    assert.equal(typeof cm.getFoldChanges, 'undefined');
    assert.equal(typeof cm.revealFoldChange, 'undefined');
    assert.equal('foldReview' in CM.defaults, false);
    console.log('GAP hidden-change review APIs and option absent');
  }
  console.log('SCOPE DOM tree and document model; browser layout unverified');
} finally { env.close(); }
