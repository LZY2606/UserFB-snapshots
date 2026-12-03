// Runs verify/browser-scenario.js against the esbuild-built library bundle
// (verify/.browser/bundle.js) inside jsdom. This is the same bundle shape the
// headless-Chrome harness uses; jsdom stands in for Chrome here because the
// sandbox blocks Unix-socket binding required by Chrome's ProcessSingleton.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { JSDOM, VirtualConsole } from 'jsdom';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(__dirname, '..');

const errors = [];
const virtualConsole = new VirtualConsole();
virtualConsole.on('jsdomError', (error) => {
  errors.push(error && error.message ? error.message : String(error));
});

const dom = new JSDOM('<!doctype html><html><body></body></html>', {
  runScripts: 'dangerously',
  pretendToBeVisual: true,
  virtualConsole,
  url: 'http://localhost/',
});
const { window } = dom;

// jsdom has no layout; stub rects so tabbable's default 'full' check sees nodes.
window.Element.prototype.getClientRects = function () {
  return [
    {
      x: 0,
      y: 0,
      width: 10,
      height: 10,
      top: 0,
      left: 0,
      right: 10,
      bottom: 10,
    },
  ];
};
window.Element.prototype.getBoundingClientRect = function () {
  return {
    x: 0,
    y: 0,
    width: 10,
    height: 10,
    top: 0,
    left: 0,
    right: 10,
    bottom: 10,
  };
};

const bundle = fs.readFileSync(
  path.join(__dirname, '.browser', 'bundle.js'),
  'utf8'
);
const scenario = fs.readFileSync(
  path.join(__dirname, 'browser-scenario.js'),
  'utf8'
);

window.eval(bundle);
window.eval(scenario);

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

let output = null;
for (let i = 0; i < 300; i += 1) {
  const pre = window.document.getElementById('browser-check-output');
  if (pre && pre.textContent.includes('BROWSER_CHECK_')) {
    output = pre.textContent;
    break;
  }
  await sleep(100);
}

if (!output) {
  console.error('SCENARIO_DID_NOT_FINISH');
  console.error(errors.slice(0, 10).join('\n'));
  process.exit(1);
}

console.log(output);
const failed = output.includes('BROWSER_CHECK_FAIL');
if (errors.length) {
  console.log('\n--- jsdom errors (first 10) ---');
  errors.slice(0, 10).forEach((message) => console.log(message.slice(0, 400)));
}
console.log(failed ? 'JSDOM_SCENARIO_FAIL' : 'JSDOM_SCENARIO_OK');
process.exit(failed ? 1 : 0);
