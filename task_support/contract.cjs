const assert = require('node:assert/strict')
const path = require('node:path')
const { planPolicyRemediation } = require(path.join(process.env.BUILD_DIR, 'evaluator.js'))
const { Version } = require(path.join(process.env.BUILD_DIR, 'csp.js'))
const { Type } = require(path.join(process.env.BUILD_DIR, 'finding.js'))
const policy = "object-src 'none'; base-uri 'none'; frame-src 'none'"
const core = {policy, versions: [Version.CSP2, Version.CSP3], clearTypes: [Type.MISSING_DIRECTIVES], maxEvaluations:24}
const finding = f => f.type === Type.MISSING_DIRECTIVES && f.directive === 'script-src'
const candidates = [
  {id:'more', cost:3, directive:'script-src', values:["'none'"]},
  {id:'less', cost:1, directive:'script-src', values:["'none'"]},
]
const good = planPolicyRemediation({...core,candidates})
assert.equal(good.status,'optimal','normal must choose a strictly cheaper approved repair')
assert.deepEqual(good.selectedIds,['less'])
assert.equal(good.totalCost,1)
assert.equal(good.reports.length,2)
for (const report of good.reports) {
  assert(report.before.some(finding),'normal must expose the initial missing directive')
  assert(!report.after.some(finding),'normal must clear real Finding')
}
const none = planPolicyRemediation({...core,candidates:[]})
assert.equal(none.status,'unsatisfiable','the original finding needs an approved change')
assert.deepEqual(none.selectedIds,[])
assert.equal(none.totalCost,null)
console.log('CSP_POLICY cost and impossibility bound')
