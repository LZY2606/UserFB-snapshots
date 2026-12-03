// Local verification runner: bundles the shared bindingLayers spec with
// esbuild (same pipeline as task_support/baseline.mjs) and executes it inside
// jsdom. This is NOT a real-browser run; the real browser suite is
// tests/binding-layers.html + task_support/run-binding-layers-tests.mjs.
import path from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import { createRequire } from 'node:module'
import { JSDOM } from 'jsdom'

const here = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(here, '..')
const require = createRequire(import.meta.url)

const esbuild = await import(
  pathToFileURL(path.join(root, 'task_support/node_modules/esbuild/lib/main.js')).href
)

const outfile = path.join(here, '.build', 'spec.cjs')
await esbuild.build({
  entryPoints: [path.join(here, 'jsdom-entry.mjs')],
  bundle: true,
  format: 'cjs',
  platform: 'node',
  outfile,
  define: {
    'process.env.NODE_ENV': '"development"',
    'import.meta.env.DEV': 'false',
    'import.meta.env.PROD': 'true'
  },
  nodePaths: [path.join(root, 'task_support/node_modules')],
  logLevel: 'warning'
})

const dom = new JSDOM('<!doctype html><html><body></body></html>', {
  url: 'http://localhost/',
  pretendToBeVisual: true
})
const { window } = dom
for (const key of [
  'window',
  'document',
  'Node',
  'Element',
  'HTMLElement',
  'HTMLHtmlElement',
  'HTMLBodyElement',
  'HTMLDivElement',
  'HTMLSpanElement',
  'HTMLInputElement',
  'HTMLButtonElement',
  'HTMLTemplateElement',
  'HTMLSelectElement',
  'HTMLTextAreaElement',
  'HTMLOptionElement',
  'SVGElement',
  'Text',
  'Comment',
  'DocumentFragment',
  'Event',
  'CustomEvent',
  'MouseEvent',
  'KeyboardEvent',
  'FocusEvent',
  'CSSStyleDeclaration',
  'getComputedStyle'
]) {
  if (window[key] !== undefined) globalThis[key] = window[key]
}
globalThis.window = window
globalThis.__BL_DOC__ = window.document

require(outfile)
