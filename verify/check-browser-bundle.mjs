// Execute the exact IIFE bundle produced for headless Chrome inside jsdom and
// verify the browser entry's pass marker/report. This validates the artifact
// that task_support/run-binding-layers-tests.mjs feeds to Chrome.
import path from 'node:path'
import { fileURLToPath } from 'node:url'
import { createRequire } from 'node:module'
import fs from 'node:fs'
import { JSDOM } from 'jsdom'

const here = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(here, '..')
const bundlePath = path.join(root, 'task_support', '.browser', 'binding-layers-bundle.js')

const dom = new JSDOM('<!doctype html><html><body></body></html>', {
  url: 'file://' + path.join(root, 'task_support', '.browser', 'binding-layers.html'),
  pretendToBeVisual: true
})
const { window } = dom
globalThis.window = window
globalThis.document = window.document
for (const key of ['Node','Element','HTMLElement','HTMLTemplateElement','SVGElement','Text','Event','CustomEvent','DocumentFragment']) {
  if (window[key] !== undefined) globalThis[key] = window[key]
}

const require = createRequire(import.meta.url)
require(bundlePath)

const deadline = Date.now() + 30000
const timer = setInterval(() => {
  const summary = window.document.getElementById('binding-layers-summary')
  if (summary && (window.__BINDING_LAYERS_ALL_PASS__ !== undefined || summary.dataset.result === 'fail')) {
    clearInterval(timer)
    const text = summary.textContent
    const fails = window.document.querySelectorAll('.bl-fail')
    console.log('SUMMARY:', text)
    console.log('FAIL_LINES:', fails.length)
    if (window.__BINDING_LAYERS_ALL_PASS__ === true && text.includes('ALL_BINDING_LAYERS_TESTS_PASS')) {
      console.log('BROWSER_BUNDLE_JSDOM_CHECK_PASS')
      process.exit(0)
    }
    for (const f of fails) console.error(f.textContent.slice(0, 2000))
    process.exit(1)
  }
  if (Date.now() > deadline) {
    clearInterval(timer)
    console.error('timeout waiting for browser bundle results')
    process.exit(1)
  }
}, 50)
