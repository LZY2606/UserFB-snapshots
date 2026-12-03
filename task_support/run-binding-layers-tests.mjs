// Headless real-browser runner for tests/binding-layers.spec.js.
// Mirrors task_support/baseline.mjs: bundles the browser entry with esbuild
// and executes it in headless Chrome via --dump-dom, then checks the
// ALL_BINDING_LAYERS_TESTS_PASS marker written by the test entry.
//
// Usage: node task_support/run-binding-layers-tests.mjs
//   CHROME_BIN=/path/to/Chrome node task_support/run-binding-layers-tests.mjs
import fs from 'node:fs'
import path from 'node:path'
import child from 'node:child_process'
import { fileURLToPath } from 'node:url'
import { build } from 'esbuild'

const here = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(here, '..')
const out = path.join(root, 'task_support', '.browser')
fs.mkdirSync(out, { recursive: true })

const bundle = await build({
  entryPoints: [path.join(root, 'tests', 'binding-layers.browser.js')],
  bundle: true,
  format: 'iife',
  globalName: 'BindingLayersTests',
  platform: 'browser',
  write: false,
  target: 'es2020',
  define: {
    'process.env.NODE_ENV': '"development"',
    'import.meta.env.DEV': 'false',
    'import.meta.env.PROD': 'true'
  },
  nodePaths: [path.join(here, 'node_modules')]
})
fs.writeFileSync(path.join(out, 'binding-layers-bundle.js'), bundle.outputFiles[0].text)

const html = `<!doctype html><html><head><meta charset="utf-8">
<title>binding-layers tests</title></head><body>
<script>
  window.onerror = (message, source, line, col, error) => {
    const pre = document.createElement('pre')
    pre.id = 'binding-layers-summary'
    pre.setAttribute('data-result', 'fail')
    pre.textContent = 'BINDING_LAYERS_TESTS_FAIL FATAL ' +
      (error && error.stack ? error.stack : message)
    document.body.appendChild(pre)
  }
</script>
<script src="binding-layers-bundle.js"></script>
</body></html>`
fs.writeFileSync(path.join(out, 'binding-layers.html'), html)

const chrome =
  process.env.CHROME_BIN ||
  [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium',
    '/usr/bin/google-chrome'
  ].find((p) => fs.existsSync(p))
if (!chrome) {
  throw new Error('Set CHROME_BIN to an installed Chrome/Chromium executable')
}

const profileDir = path.join(out, 'bl-profile-' + process.pid)
const run = child.spawnSync(
  chrome,
  [
    '--headless',
    '--no-first-run',
    '--no-default-browser-check',
    '--disable-background-networking',
    '--disable-component-update',
    '--disable-sync',
    '--disable-gpu',
    '--disable-crash-reporter',
    '--disable-breakpad',
    '--disable-dev-shm-usage',
    '--renderer-process-limit=1',
    '--user-data-dir=' + profileDir,
    '--virtual-time-budget=15000',
    '--dump-dom',
    'file://' + path.join(out, 'binding-layers.html')
  ],
  { encoding: 'utf8', detached: true, timeout: 120000, maxBuffer: 8 * 1024 * 1024 }
)
try {
  process.kill(-run.pid, 'SIGTERM')
} catch {}

const dom = run.stdout || ''
const summaryMatch = dom.match(
  /<pre id="binding-layers-summary"[^>]*>([^]*?)<\/pre>/
)
const summary = summaryMatch ? summaryMatch[1].trim() : 'NO_SUMMARY'

// Echo per-scenario lines for the log.
const reportLines = [...dom.matchAll(/<div class="(bl-(?:pass|fail))">([^<]*)/g)].map(
  (m) => (m[1] === 'bl-pass' ? 'PASS  ' : 'FAIL  ') + m[2]
)
if (reportLines.length) console.log(reportLines.join('\n'))
console.log('\n' + summary.replace(/\n/g, '\n  '))

if (!summary.includes('ALL_BINDING_LAYERS_TESTS_PASS')) {
  const failBlock = dom.match(/<div class="bl-fail">([^]*?)<\/div>/)
  if (failBlock) console.error('\n' + failBlock[1].slice(0, 4000))
  console.error((run.stderr || '').slice(-1500))
  console.error('\nBINDING_LAYERS_BROWSER_FAIL')
  process.exitCode = 1
} else {
  console.log('BINDING_LAYERS_BROWSER_PASS')
}
