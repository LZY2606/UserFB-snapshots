// Browser entry for the bindingLayers behavioral suite.
// Used by tests/binding-layers.html (served by `vite` / `npm run dev`) and
// bundled by task_support/run-binding-layers-tests.mjs for headless Chrome.
import { createApp, reactive } from '../src/index'
import { parseBindDirectiveName } from '../src/binding-layers'
import { runBindingLayersTests } from './binding-layers.spec.js'

async function main() {
  const results = await runBindingLayersTests({
    createApp,
    reactive,
    parseBindDirectiveName,
    doc: document
  })

  const passed = results.filter((r) => r.ok).length
  const allPass = results.every((r) => r.ok)

  const summary = document.createElement('pre')
  summary.id = 'binding-layers-summary'
  summary.setAttribute(
    'data-result',
    allPass ? 'pass' : 'fail'
  )
  summary.textContent =
    (allPass ? 'ALL_BINDING_LAYERS_TESTS_PASS' : 'BINDING_LAYERS_TESTS_FAIL') +
    ` ${passed}/${results.length}`
  document.body.appendChild(summary)

  const report = document.createElement('div')
  report.id = 'binding-layers-report'
  for (const r of results) {
    const line = document.createElement('div')
    line.className = r.ok ? 'bl-pass' : 'bl-fail'
    line.textContent =
      (r.ok ? 'PASS  - ' : 'FAIL  - ') + r.name + (r.ok ? '' : '\n' + r.error)
    report.appendChild(line)
  }
  document.body.appendChild(report)

  window.__BINDING_LAYERS_RESULTS__ = results
  window.__BINDING_LAYERS_ALL_PASS__ = allPass
}

main().catch((e) => {
  const pre = document.createElement('pre')
  pre.id = 'binding-layers-summary'
  pre.setAttribute('data-result', 'fail')
  pre.textContent = 'BINDING_LAYERS_TESTS_FAIL FATAL\n' + (e && e.stack ? e.stack : String(e))
  document.body.appendChild(pre)
  throw e
})
