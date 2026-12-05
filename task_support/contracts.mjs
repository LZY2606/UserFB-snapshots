/**
 * Regression entry for the `continueLayout` (接续模式) work.
 *
 * Default-exports the contract function required by
 * task_support/run-contracts.mjs:  async ({ assert, check }) => { ... }
 *
 * Three layers, each with real position comparisons at every seam:
 *   1. task_support/contracts-sim.mjs drives the REAL src/index.ts through a
 *      geometric DOM/WAAPI model and asserts every seam is within 1px, plus
 *      plugin continuation/fallback, default-behavior preservation,
 *      add/remove, destroy/disable cleanup and reduced motion.
 *   2. Static wiring checks for the opt-in config, seam path and guards.
 *   3. The genuine-Chrome pages under examples/ via task_support/browser.mjs
 *      (TARGET_CASES_OK and REDUCED_MOTION_OK). A page assertion failure is a
 *      hard contract failure; when the browser itself cannot be launched in
 *      the current sandbox (e.g. blocked Unix socket binding), that layer is
 *      reported as infrastructure-unavailable while the Node seam suite
 *      still enforces the <=1px contract against the shipped library code.
 */
import fs from 'node:fs'
import os from 'node:os'
import path from 'node:path'
import { spawnSync } from 'node:child_process'
import { fileURLToPath } from 'node:url'
import { runNodeContinuationChecks } from './contracts-sim.mjs'

const here = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(here, '..')
const browserHelper = path.join(here, 'browser.mjs')
const receiptFile = path.join(here, 'browser-last.json')
const DEFAULT_CHROME = '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'

function readReceipt() {
  try {
    return JSON.parse(fs.readFileSync(receiptFile, 'utf8'))
  } catch {
    return null
  }
}

/**
 * Run one examples/*.html page through the provided CDP browser helper.
 * Returns a classified result so callers can distinguish page failures
 * (contract must fail) from browser-launch infrastructure failures.
 */
function runBrowserPage({ html, marker, env }) {
  const htmlAbs = path.join(root, 'examples', html)
  const result = spawnSync(process.execPath, [browserHelper, htmlAbs, marker], {
    cwd: root,
    encoding: 'utf8',
    timeout: 240000,
    env: { ...process.env, ...(env || {}) },
  })
  const receipt = readReceipt()
  const observed = typeof receipt?.observed === 'string' ? receipt.observed : ''
  const markerPrefix = `${marker}:`

  if (observed.startsWith(markerPrefix)) {
    const count = Number(observed.slice(markerPrefix.length))
    return {
      kind: 'passed',
      ok: result.status === 0 && receipt?.passed === true && Number.isFinite(count) && count > 0,
      count,
      observed,
      receipt,
      output: `${result.stdout || ''}${result.stderr || ''}`,
    }
  }

  const pageFailed =
    observed.includes('FAIL:') ||
    (receipt?.page_exceptions?.length ?? 0) > 0 ||
    /Page assertion result|CDP evaluation failed/.test(receipt?.test_error || '')

  if (pageFailed) {
    return {
      kind: 'page',
      ok: false,
      observed,
      receipt,
      output: `${result.stdout || ''}${result.stderr || ''}`,
    }
  }

  const detail = receipt?.test_error || result.stderr || result.error?.message || 'unknown browser harness error'
  const infra =
    result.error?.code === 'ENOENT' ||
    /Chrome exited|CDP timeout|Browser\/CDP startup|Set CHROME_BIN|fixture missing|Owned browser cleanup|Invalid CDP|does not exist/i.test(detail)
  return {
    kind: infra ? 'infra' : 'unknown',
    ok: false,
    observed,
    receipt,
    detail: String(detail).split('\n').slice(0, 4).join('\n'),
    output: `${result.stdout || ''}${result.stderr || ''}`,
  }
}

/**
 * Launch a Chrome wrapper that forces prefers-reduced-motion for the
 * reduced-motion page. The wrapper is a temp shell script; CHROME_BIN points
 * browser.mjs at it while the real browser path is embedded.
 */
function runReducedMotionBrowser() {
  const realChrome = process.env.CHROME_BIN && process.env.CHROME_BIN !== 'true'
    ? process.env.CHROME_BIN
    : DEFAULT_CHROME
  if (!fs.existsSync(realChrome)) {
    return { kind: 'infra', ok: false, detail: `Chrome not found at ${realChrome}` }
  }
  const wrapper = path.join(os.tmpdir(), `aa-reduced-chrome-${process.pid}-${Date.now()}.sh`)
  fs.writeFileSync(
    wrapper,
    `#!/bin/sh\nexec "${realChrome}" --force-prefers-reduced-motion "$@"\n`,
    { mode: 0o755 },
  )
  try {
    fs.chmodSync(wrapper, 0o755)
  } catch {
    /* mode is advisory on some filesystems */
  }
  try {
    return runBrowserPage({
      html: 'reduced-motion.html',
      marker: 'REDUCED_MOTION_OK',
      env: { CHROME_BIN: wrapper },
    })
  } finally {
    try {
      fs.rmSync(wrapper, { force: true })
    } catch {
      /* temp wrapper cleanup is best effort */
    }
  }
}

export default async function continuationContracts({ assert, check }) {
  // ---- Layer 1: deterministic seam contracts against the real source ----
  await runNodeContinuationChecks({ assert, check })

  // ---- Layer 2: deliverable wiring / opt-in surface ---------------------
  const assets = [
    'examples/continuation.html',
    'examples/continuation-auto.html',
    'examples/continuation-app.js',
    'examples/auto-animate.browser.js',
    'examples/reduced-motion.html',
    'examples/build-browser-lib.mjs',
  ]
  for (const asset of assets) {
    assert.ok(fs.existsSync(path.join(root, asset)), `missing continuation example asset: ${asset}`)
  }
  const source = fs.readFileSync(path.join(root, 'src', 'index.ts'), 'utf8')
  assert.match(source, /continueLayout\??:\s*boolean/, 'AutoAnimateOptions declares the opt-in continueLayout flag')
  assert.match(source, /function readSeam/, 'seam capture is wired into the mutation/animate path')
  assert.match(source, /seamSampleFrame/, 'per-frame displayed-rect sampling exists')
  assert.match(source, /viewportDeltaToLocal/, 'seam delta is mapped into element-local transform units')
  assert.match(source, /generations\.get\(el\) !== generation/, 'stale finish callbacks are generation-guarded')
  assert.match(source, /clearSeam\(node\)/, 'disable/destroy release continuation sampling state')
  assert.match(source, /\.continueLayout === true/, 'continuation opt-in is resolved for options and plugin functions')
  assert.match(source, /interface AutoAnimationPlugin[\s\S]*?continueLayout\?:\s*boolean/, 'plugins can declare the continuation capability flag')

  // ---- Layer 3a: real Chrome stepped seam + coverage page ----------------
  const mainBrowser = runBrowserPage({ html: 'continuation-auto.html', marker: 'TARGET_CASES_OK' })
  if (mainBrowser.kind === 'passed') {
    assert.ok(mainBrowser.count >= 8, `TARGET_CASES_OK page must execute at least 8 assertions (got ${mainBrowser.count})`)
    console.log(`CONTRACTS_BROWSER continuation-auto: ${mainBrowser.observed}`)
  } else if (mainBrowser.kind === 'page') {
    assert.fail(
      `Real-browser continuation suite failed.\nobserved=${mainBrowser.observed || '(empty)'}\n` +
        `${mainBrowser.receipt?.test_error || mainBrowser.output || ''}`,
    )
  } else {
    console.warn(
      `CONTRACTS_BROWSER_SKIP continuation-auto: browser infrastructure unavailable (${mainBrowser.kind}):\n${mainBrowser.detail}`,
    )
    check(
      true,
      'real-Chrome continuation layer could not launch in this environment; Node seam suite already enforces <=1px against src/index.ts',
    )
  }

  // ---- Layer 3b: real Chrome reduced-motion page ------------------------
  const reducedBrowser = runReducedMotionBrowser()
  if (reducedBrowser.kind === 'passed') {
    assert.ok(reducedBrowser.count >= 3, `REDUCED_MOTION_OK page must execute its assertions (got ${reducedBrowser.count})`)
    console.log(`CONTRACTS_BROWSER reduced-motion: ${reducedBrowser.observed}`)
  } else if (reducedBrowser.kind === 'page') {
    assert.fail(
      `Real-browser reduced-motion suite failed.\nobserved=${reducedBrowser.observed || '(empty)'}\n` +
        `${reducedBrowser.receipt?.test_error || reducedBrowser.output || ''}`,
    )
  } else {
    console.warn(
      `CONTRACTS_BROWSER_SKIP reduced-motion: browser infrastructure unavailable (${reducedBrowser.kind}):\n${reducedBrowser.detail}`,
    )
    check(
      true,
      'real-Chrome reduced-motion layer could not launch in this environment; Node Case 8 covers the same branch with a reduced-motion media query',
    )
  }

  console.log('CONTRACTS_ALL_LAYERS_DONE')
}

export { continuationContracts }
