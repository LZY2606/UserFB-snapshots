// Real DOM environment for the contracts. The sandbox cannot launch Chrome, but jsdom is
// installed in node_modules and the loader passes node_modules through untouched, so the
// contracts can import htmx.js into a jsdom window and exercise the real swap pipeline.
import { createRequire } from 'node:module'
import fs from 'node:fs'
import vm from 'node:vm'
import { fileURLToPath } from 'node:url'
import path from 'node:path'

const require = createRequire(import.meta.url)
const { JSDOM } = require('jsdom')
const root = path.resolve(fileURLToPath(new URL('..', import.meta.url)))
const htmxSource = fs.readFileSync(path.join(root, 'src', 'htmx.js'), 'utf8')

const XPathStub = class {
  createExpression () { return { evaluate () { return { iterateNext () { return null } } } } }
}
const cssStub = { escape: s => String(s).replace(/[^a-zA-Z0-9_-]/g, ch => '\\' + ch) }

/**
 * Builds a jsdom document containing `bodyHtml`, runs htmx.js inside a vm context that
 * shares that document, and returns the htmx instance plus an event recorder.
 */
export function createPage (bodyHtml) {
  const dom = new JSDOM('<!doctype html><html><body>' + bodyHtml + '</body></html>', {
    url: 'https://example.org/',
    runScripts: 'outside-only',
    pretendToBeVisual: true
  })
  const window = dom.window
  const log = { scripts: [], events: [], timeline: [] }
  const ctx = {
    document: window.document,
    window,
    XPathEvaluator: XPathStub,
    console,
    setTimeout,
    clearTimeout,
    URL: window.URL,
    location: window.location,
    DOMParser: window.DOMParser,
    Document: window.Document,
    DocumentFragment: window.DocumentFragment,
    HTMLElement: window.HTMLElement,
    HTMLInputElement: window.HTMLInputElement,
    HTMLSelectElement: window.HTMLSelectElement,
    HTMLFormElement: window.HTMLFormElement,
    HTMLAnchorElement: window.HTMLAnchorElement,
    HTMLTemplateElement: window.HTMLTemplateElement,
    CustomEvent: window.CustomEvent,
    Event: window.Event,
    Node: window.Node,
    CSS: window.CSS && window.CSS.escape ? window.CSS : cssStub,
    FormData: window.FormData,
    XMLHttpRequest: window.XMLHttpRequest,
    Element: window.Element,
    ShadowRoot: window.ShadowRoot,
    scriptLog: log
  }
  // Response scripts call this: it records the script count and a timeline entry,
  // so contracts can assert scripts run strictly after the DOM commit.
  ctx.recordScript = function (name) {
    log.scripts.push(name)
    log.timeline.push('script:' + name)
  }
  ctx.globalThis = ctx
  // Inline response scripts run through window.eval; route them into the same vm context
  // as htmx (and expose scriptLog) so their calls are observable.
  Object.defineProperty(window, 'eval', {
    value: function (code) { return vm.runInContext(code, ctx) },
    configurable: true
  })
  vm.createContext(ctx)
  vm.runInContext(htmxSource, ctx)

  const watched = [
    'htmx:oobBeforeSwap', 'htmx:oobAfterSwap', 'htmx:afterSettle',
    'htmx:oobAtomicRejected', 'htmx:oobAtomicCommitError', 'htmx:oobAtomicScriptError'
  ]
  for (const name of watched) {
    window.document.body.addEventListener(name, event => {
      const id = event.detail?.target?.id
      const label = id ? name + ':' + id : name
      log.events.push(label)
      log.timeline.push(label)
    })
  }

  return { dom, window, document: window.document, htmx: ctx.htmx, log, ctx }
}

/**
 * Drives a full atomic OOB response through the normal swap pipeline.
 */
export function swapAtomic (page, targetSelector, responseHtml) {
  const target = page.document.querySelector(targetSelector)
  page.htmx.swap(targetSelector, responseHtml, { swapStyle: 'innerHTML', swapDelay: 0, settleDelay: 0 }, {
    atomicOob: true,
    contextElement: target
  })
}

export function swapClassic (page, targetSelector, responseHtml) {
  const target = page.document.querySelector(targetSelector)
  page.htmx.swap(targetSelector, responseHtml, { swapStyle: 'innerHTML', swapDelay: 0, settleDelay: 0 }, {
    contextElement: target
  })
}
