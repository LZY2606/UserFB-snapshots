// Runs the hx-submit-context mocha tests in Node against jsdom.
// The sandbox blocks real browsers (Chrome's ProcessSingleton socket is denied,
// playwright downloads are refused, local port binding is off), so this harness
// exercises the same test file with jsdom + sinon's fake XHR instead.
// Requires jsdom, e.g.: npm install --no-save jsdom
// Usage: node task_support/run-submit-context-tests-node.cjs [test files...]
const fs = require('fs')
const path = require('path')
const vm = require('vm')
const { JSDOM } = require('jsdom')

const root = path.join(__dirname, '..')

const dom = new JSDOM(`<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="htmx-config" content='{"historyEnabled":false,"defaultSettleDelay":0}'>
</head>
<body>
  <div hx-trigger="restored" hidden>just for htmx:restored event testing</div>
  <em>Work Area</em>
  <hr/>
  <div id="work-area" hx-history-elt></div>
</body>
</html>`, { url: 'http://localhost/', pretendToBeVisual: true })

const win = dom.window

// expose the jsdom window's globals to Node, so htmx.js (evaluated below) and
// the test file resolve DOM APIs the same way they would in a browser.
// jsdom's classes must win over Node's built-ins (Event, CustomEvent, ...),
// otherwise jsdom rejects events created from the wrong realm
const skipGlobals = new Set([
  'window', 'globalThis', 'self', 'top', 'parent', 'frames', 'undefined',
  // jsdom implements these by delegating to Node's globals; overriding them
  // would recurse
  'setTimeout', 'setInterval', 'clearTimeout', 'clearInterval', 'setImmediate',
  'clearImmediate', 'queueMicrotask', 'performance', 'console', 'crypto', 'fetch'
])
global.window = win
for (const key of Object.getOwnPropertyNames(win)) {
  if (skipGlobals.has(key)) {
    continue
  }
  try {
    Object.defineProperty(globalThis, key, {
      configurable: true,
      writable: true,
      value: win[key]
    })
  } catch (e) {}
}
global.document = win.document

// jsdom lacks DataTransfer and its input.files setter requires a real FileList;
// provide minimal versions so the file-input test can stage files.  The files
// override must happen on jsdom's *impl* class, because jsdom's FormData
// construction reads files from the impl, not the public wrapper, and it only
// keeps values that are File impls (wrappers would be stringified).
const idlUtils = require('jsdom/lib/generated/idl/utils.js')
class FileListLike extends Array {
  item(index) {
    return this[index] != null ? this[index] : null
  }
}
win.DataTransfer = class DataTransfer {
  constructor() {
    this._files = new FileListLike()
    this.items = { add: (file) => this._files.push(idlUtils.tryImplForWrapper(file)) }
  }

  get files() {
    return this._files
  }
}
globalThis.DataTransfer = win.DataTransfer
const { implementation: HTMLInputElementImpl } =
  require('jsdom/lib/jsdom/living/nodes/HTMLInputElement-impl.js')
const filesStore = new WeakMap()
Object.defineProperty(HTMLInputElementImpl.prototype, 'files', {
  configurable: true,
  get() {
    return filesStore.get(this) || new FileListLike()
  },
  set(value) {
    filesStore.set(this, value)
  }
})
// the generated wrapper setter type-checks against FileList; delegate to the
// (already overridden) impl accessor instead
Object.defineProperty(win.HTMLInputElement.prototype, 'files', {
  configurable: true,
  get() {
    return idlUtils.tryImplForWrapper(this).files
  },
  set(value) {
    idlUtils.tryImplForWrapper(this).files = value
  }
})

// jsdom's XPathExpression.evaluate requires an explicit result type; browsers
// default it to ANY_TYPE, which htmx relies on
const originalEvaluate = win.XPathExpression.prototype.evaluate
win.XPathExpression.prototype.evaluate = function(contextNode, type, ...rest) {
  return originalEvaluate.call(this, contextNode, type == null ? win.XPathResult.ANY_TYPE : type, ...rest)
}

// evaluate htmx and the test utilities in this (Node global) context
const htmxSrc = process.env.HTMX_SRC || 'src/htmx.js'
vm.runInThisContext(fs.readFileSync(path.join(root, htmxSrc), 'utf8'), { filename: htmxSrc })
vm.runInThisContext(fs.readFileSync(path.join(root, 'test/util/util.js'), 'utf8'), { filename: 'test/util/util.js' })

global.sinon = require('sinon')
const chai = require('chai')
chai.use(require('chai-dom'))
global.should = chai.should()

const Mocha = require('mocha')
const mocha = new Mocha({ reporter: 'spec' })
const testFiles = process.argv.slice(2)
for (const file of testFiles.length > 0 ? testFiles : ['test/attributes/hx-submit-context.js']) {
  mocha.addFile(path.join(root, file))
}
mocha.run(function(failures) {
  process.exitCode = failures ? 1 : 0
})
