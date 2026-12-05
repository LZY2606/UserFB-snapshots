const fs = require('node:fs');
const path = require('node:path');
const {JSDOM} = require('jsdom');
const esbuild = require('esbuild-wasm');
const root = path.resolve(__dirname, '..');
function environment() {
  const dom = new JSDOM('<!doctype html><html><body></body></html>', {
    pretendToBeVisual: true, runScripts: 'outside-only'
  });
  // JSDOM has no layout engine. These geometry shims permit model/render-tree
  // checks, not assertions about browser pixel layout or pointer hit testing.
  dom.window.Range.prototype.getBoundingClientRect = () => ({left:0, right:0, top:0, bottom:0, width:0, height:0});
  dom.window.Range.prototype.getClientRects = () => [];
  const result = esbuild.buildSync({entryPoints:[path.join(root, 'src/codemirror.js')],
    bundle:true, format:'iife', globalName:'CodeMirrorModule', write:false});
  dom.window.eval(result.outputFiles[0].text + '\nwindow.CodeMirror = CodeMirrorModule.default;');
  for (const name of ['foldcode.js', 'brace-fold.js', 'foldgutter.js', 'foldreview.js']) {
    const file = path.join(root, 'addon/fold', name);
    if (fs.existsSync(file)) dom.window.eval(fs.readFileSync(file, 'utf8'));
  }
  const CodeMirror = dom.window.CodeMirror;
  return {CodeMirror, window:dom.window, document:dom.window.document,
    makeEditor(value, options={}) {
      const host = dom.window.document.createElement('div');
      dom.window.document.body.appendChild(host);
      return CodeMirror(host, {value, lineNumbers:true, ...options});
    }, close() { dom.window.close(); }};
}
module.exports = {environment};
