const {JSDOM} = require('jsdom');
const Terminal = require('../src/term.js');
function environment() {
  const dom = new JSDOM('<!doctype html><html><body></body></html>', {pretendToBeVisual:true});
  return {Terminal, window:dom.window, document:dom.window.document,
    makeTerminal(options={}) {
      const host = dom.window.document.createElement('div');
      dom.window.document.body.appendChild(host);
      const term = new Terminal({cols:8, rows:4, scrollback:20, cursorBlink:false,
        useEvents:false, useFocus:false, ...options});
      term.open(host);
      return term;
    }, close() {dom.window.close();}};
}
module.exports = {environment};
