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
  const files = ["src/js/intro.js", "src/js/event.js", "src/js/dialog/intro.js", "src/js/dialog/commands.js", "src/js/dialog/actions.js", "src/js/dialog/focus.js", "src/js/dialog/transition.js", "src/js/dialog/move.js", "src/js/dialog/resize.js", "src/js/dialog/events.js", "src/js/dialog/dialog.js", "src/js/dialog/outro.js", "src/js/notifier.js", "src/js/alertify.js", "src/js/alert.js", "src/js/confirm.js", "src/js/prompt.js", "src/js/flow.js", "src/js/outro.js"];
  window.eval(files.map(f => fs.readFileSync(path.join(root, f), 'utf8')).join('\n'));
  return window.alertify;
}
module.exports = {createWindow, load};
