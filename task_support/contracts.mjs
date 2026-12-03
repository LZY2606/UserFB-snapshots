// Entry contract executed by `node --import ./task_support/loader.mjs
// ./task_support/run-contracts.mjs`.
//
// The behavioral error-boundary assertions need a real DOM. jsdom is a CommonJS package and
// cannot be imported while the task loader transpiles every local .js as ESM, so the DOM
// suite (task_support/error-boundary-contracts.mjs) runs in a plain Node child process via
// task_support/dom-runner.mjs. This module asserts the child actually executed its
// dependency-cleanup and error-attribution checks, and adds loader-side API assertions.
import { spawnSync } from 'node:child_process'
import { fileURLToPath } from 'node:url'
import path from 'node:path'

const here = path.dirname(fileURLToPath(import.meta.url))
const repoRoot = path.resolve(here, '..')

export default async ({assert, check}) => {
  // Loader-side checks: the module still loads under the transpiling loader and exposes the
  // new API alongside the existing reactive primitives.
  const van = (await import('../src/van.js')).default
  assert.equal(typeof van.errorBoundary, 'function', 'van.errorBoundary is exported')
  for (const name of ['state', 'derive', 'add', 'hydrate', 'tags'])
    check(typeof van[name] !== 'undefined', `van.${name} is still exported`)
  const probe = van.state(7)
  probe.val = 9
  assert.equal(probe.val, 9)
  assert.equal(van.derive(() => probe.val * 2).val, 18)

  // Run the DOM-backed suite in a child process WITHOUT the task loader, so jsdom's
  // CommonJS interop works normally.
  const runner = path.join(here, 'dom-runner.mjs')
  const suite = path.join(here, 'error-boundary-contracts.mjs')
  const result = spawnSync(process.execPath, [runner, suite], {
    cwd: repoRoot,
    encoding: 'utf8',
    env: process.env,
  })

  assert.equal(result.status, 0,
    `DOM contract runner failed (status ${result.status})\nstdout:\n${result.stdout}\nstderr:\n${result.stderr}`)
  const marker = result.stdout.match(/DOM_CONTRACT_OK assertions=(\d+)/)
  assert.ok(marker, `runner did not print its success marker; stdout was:\n${result.stdout}`)
  const assertionCount = Number(marker[1])
  // The suite must genuinely execute a substantial body of assertions, not merely boot.
  assert.ok(assertionCount >= 40, `expected >= 40 DOM assertions, got ${assertionCount}`)
  assert.equal(result.stderr.includes('Error:'), false,
    `runner stderr should contain no uncaught errors:\n${result.stderr}`)
  check(assertionCount > 0, 'dependency cleanup and error attribution assertions were executed')
}
