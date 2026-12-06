// Executes demo/index.html without a physical phone: jsdom provides a real
// DOM/CSSOM and runs the page's classic UMD bundle, while beforeParse fills in
// the two things jsdom intentionally omits - Touch/TouchEvent constructors and
// layout geometry. The page's own self-check writes TOUCH_DEMO_OK:<count> into
// #result, exactly like the real-browser flow driven by task_support/browser.mjs.
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import { fileURLToPath, pathToFileURL } from 'node:url';
import path from 'node:path';

const require = createRequire(import.meta.url);
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

const jsdomRequirePaths = [
  process.env.BSL_TOOLS && path.join(process.env.BSL_TOOLS, 'jsdom'),
  path.resolve(root, '../cache/bsl-tools/node_modules/jsdom'),
  'jsdom',
].filter(Boolean);

let JSDOM;
for (const candidate of jsdomRequirePaths) {
  try {
    ({ JSDOM } = require(candidate));
    break;
  } catch {
    // try the next location
  }
}
if (!JSDOM) throw new Error('jsdom is required to run demo/index.html; set BSL_TOOLS to its install dir');

// Fixed geometry for the layout-less environment, mirroring the demo CSS:
// #innerScroll is a 170px area with overflowing rows; #outerDrawer is a tall
// scrollable drawer that contains it.
const GEOMETRY = {
  innerScroll: { clientHeight: 170, scrollHeight: 500 },
  outerDrawer: { clientHeight: 450, scrollHeight: 800 },
};

const installShims = window => {
  class Touch {
    constructor({ identifier = 0, target = null, clientX = 0, clientY = 0 } = {}) {
      this.identifier = identifier;
      this.target = target;
      this.clientX = clientX;
      this.clientY = clientY;
      this.pageX = clientX;
      this.pageY = clientY;
    }
  }

  class TouchEvent extends window.Event {
    constructor(type, init = {}) {
      super(type, init);
      this.changedTouches = init.changedTouches || [];
      this.touches = init.touches || init.changedTouches || [];
      this.targetTouches = this.touches;
      // jsdom's Event#target is a prototype getter; override per instance.
      Object.defineProperty(this, 'target', {
        configurable: true,
        value: init.target || this.changedTouches[0]?.target || null,
      });
    }
  }

  window.Touch = Touch;
  window.TouchEvent = TouchEvent;

  // Keep preventDefault writable so the page's counting wrapper can install.
  const originalPreventDefault = window.Event.prototype.preventDefault;
  Object.defineProperty(window.Event.prototype, 'preventDefault', {
    configurable: true,
    writable: true,
    value: function preventDefault() {
      return originalPreventDefault.call(this);
    },
  });

  // Prototype-level lazy geometry: available as soon as each element is parsed,
  // before the page's end-of-body self-test runs.
  const proto = window.HTMLElement.prototype;
  Object.defineProperty(proto, 'clientHeight', {
    configurable: true,
    get() {
      return GEOMETRY[this.id]?.clientHeight ?? 0;
    },
  });
  Object.defineProperty(proto, 'scrollHeight', {
    configurable: true,
    get() {
      return GEOMETRY[this.id]?.scrollHeight ?? 0;
    },
  });
  Object.defineProperty(proto, 'scrollTop', {
    configurable: true,
    get() {
      return this.__bslScrollTop ?? 0;
    },
    set(value) {
      Object.defineProperty(this, '__bslScrollTop', {
        value,
        writable: true,
        configurable: true,
      });
    },
  });
};

export const runDemoPage = async () => {
  const htmlPath = path.join(root, 'demo/index.html');
  const html = readFileSync(htmlPath, 'utf8');
  const dom = new JSDOM(html, {
    url: pathToFileURL(htmlPath).href,
    runScripts: 'dangerously',
    resources: 'usable',
    pretendToBeVisual: true,
    beforeParse: installShims,
  });
  const { window } = dom;

  const result = await new Promise((resolve, reject) => {
    const deadline = Date.now() + 15000;
    const timer = setInterval(() => {
      const el = window.document.getElementById('result');
      const text = el?.textContent || 'PENDING';
      if (text !== 'PENDING') {
        clearInterval(timer);
        if (text.startsWith('TOUCH_DEMO_OK:')) {
          resolve({ count: Number(text.slice('TOUCH_DEMO_OK:'.length)), text });
        } else {
          reject(new Error(`Demo page self-check failed: ${text}`));
        }
      } else if (Date.now() > deadline) {
        clearInterval(timer);
        reject(new Error('Demo page self-check timed out'));
      }
    }, 25);
    window.addEventListener('error', event => {
      clearInterval(timer);
      reject(event.error || new Error(event.message));
    });
  });

  window.close();
  return result;
};

// Standalone entry: node task_support/run-demo.mjs
const invokedPath = process.argv[1] ? pathToFileURL(path.resolve(process.argv[1])).href : '';
if (invokedPath === import.meta.url) {
  const result = await runDemoPage();
  console.log(result.text);
  console.log(`DEMO_RUNNER_OK assertions=${result.count}`);
}
