const assert = require('node:assert/strict')
const path = require('node:path')
const { CspParser } = require(path.join(process.env.BUILD_DIR, 'parser.js'))
const { CspEvaluator } = require(path.join(process.env.BUILD_DIR, 'evaluator.js'))
const { Version } = require(path.join(process.env.BUILD_DIR, 'csp.js'))
const parser = new CspParser("default-src 'none'; script-src 'none'; frame-src 'none'; object-src 'none'")
for (const version of [Version.CSP1, Version.CSP2, Version.CSP3]) {
  const evalResult = new CspEvaluator(parser.csp, version).evaluate()
  assert.ok(Array.isArray(evalResult))
  const effective = parser.csp.getEffectiveCsp(version, [])
  assert.deepEqual(effective.directives['script-src'], ["'none'"])
  assert.deepEqual(effective.directives[effective.getEffectiveDirective('frame-src')], ["'none'"])
}
console.log('CSP versions=1,2,3 script=none frame=none')
