const {JSDOM} = require('jsdom');
const fs = require('node:fs');
const path = require('node:path');
const root = path.resolve(__dirname, '..');
function createWindow(html = '<button id="launch">Launch</button>') {
  const dom = new JSDOM('<!doctype html><html><body>'+html+'</body></html>', {
    url: 'https://workbench.invalid/', runScripts: 'outside-only', pretendToBeVisual: true
  });
  // JSDOM has no layout or native scrolling. Record requests, never claim physical scrolling.
  dom.window.scrollRequests = [];
  dom.window.scrollTo = (...args) => dom.window.scrollRequests.push(args);
  return dom.window;
}
function load(window) {
  const files = ["src/tingle.js"];
  window.eval(files.map(f => fs.readFileSync(path.join(root, f), 'utf8')).join('\n'));
  return window.tingle;
}
module.exports = {createWindow, load};
