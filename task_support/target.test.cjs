'use strict'

// Task tests for the read-only planPolicyRemediation planner.
// Registered through taskcheck's group(name, body); body only gets check().
// All policies are tiny synthetic strings; no real sites are contacted.

const path = require('node:path')
const { group } = require('./taskcheck.cjs')

const buildDir = process.env.BUILD_DIR
const { CspParser } = require(path.join(buildDir, 'parser.js'))
const { CspEvaluator, planPolicyRemediation } =
  require(path.join(buildDir, 'evaluator.js'))
const { Version } = require(path.join(buildDir, 'csp.js'))
const { Finding, Severity, Type } = require(path.join(buildDir, 'finding.js'))
const { TEST_ONLY } = require(path.join(buildDir, 'remediation.js'))

const BASE = "object-src 'none'; base-uri 'none'"
const VERSIONS = [Version.CSP1, Version.CSP3]
const MISSING = Type.MISSING_DIRECTIVES

const hasFinding = (findings, type, directive, value) =>
  findings.some(
    f => f.type === type && f.directive === directive &&
      (value === undefined ? f.value === undefined : f.value === value))
const sameJson = (a, b) => JSON.stringify(a) === JSON.stringify(b)
const throwsFor = (fn) => {
  try {
    fn()
    return false
  } catch (_) {
    return true
  }
}

group('normal', (check) => {
  // Cheapest strictly cheaper repair wins; reports expose before/after.
  const cheap = planPolicyRemediation({
    policy: BASE,
    versions: VERSIONS,
    clearTypes: [MISSING],
    maxEvaluations: 24,
    candidates: [
      { id: 'more', cost: 3, directive: 'script-src', values: ["'none'"] },
      { id: 'less', cost: 1, directive: 'script-src', values: ["'none'"] },
    ],
  })
  check(cheap.status === 'optimal', 'cheaper repair must be optimal')
  check(sameJson(cheap.selectedIds, ['less']), 'selects the cheaper candidate id')
  check(cheap.totalCost === 1, 'totalCost is the selected candidate cost')
  check(cheap.reports.length === VERSIONS.length, 'one report per requested version')
  for (const report of cheap.reports) {
    check(Array.isArray(report.before) && Array.isArray(report.after),
      'reports carry before and after finding lists')
    check(hasFinding(report.before, MISSING, 'script-src'),
      'before lists the baseline missing script-src finding')
    const baseline = report.before.find(f => f.type === MISSING)
    check(baseline !== undefined && baseline.severity === Severity.HIGH,
      'severity is retained on reported findings')
    check(!report.after.some(f => f.type === MISSING),
      'after no longer contains a cleared finding type')
  }

  // Dependent change: a nonce needs its base-uri guard; dependency is bundled.
  const dependent = planPolicyRemediation({
    policy: "object-src 'none'",
    versions: VERSIONS,
    clearTypes: [MISSING],
    maxEvaluations: 24,
    candidates: [
      {
        id: 'nonce', cost: 3, directive: 'script-src',
        values: ["'nonce-abcdefgh'"], requires: ['guard'],
      },
      { id: 'guard', cost: 1, directive: 'base-uri', values: ["'none'"] },
    ],
  })
  check(dependent.status === 'optimal', 'dependency bundle can be optimal')
  check(sameJson(dependent.selectedIds, ['guard', 'nonce']),
    'dependency is adopted together and ids are sorted')
  check(dependent.totalCost === 4, 'dependency cost is added once')
  check(dependent.reports.every(r => !r.after.some(f => f.type === MISSING)),
    'the complete bundled policy clears the requested type in every version')

  // Transitive dependencies shared by two candidates are counted only once.
  const shared = planPolicyRemediation({
    policy: "base-uri 'none'",
    versions: VERSIONS,
    clearTypes: [MISSING],
    maxEvaluations: 24,
    candidates: [
      { id: 'a', cost: 2, directive: 'script-src', values: ["'none'"], requires: ['g'] },
      { id: 'b', cost: 2, directive: 'object-src', values: ["'none'"], requires: ['g'] },
      { id: 'g', cost: 1, directive: 'frame-ancestors', values: ["'none'"] },
    ],
  })
  check(sameJson(shared.selectedIds, ['a', 'b', 'g']),
    'transitive shared dependency resolves all three candidates')
  check(shared.totalCost === 5, 'shared dependency g is counted exactly once')
  check(shared.reports.every(r => r.after.length === 0),
    'full repaired policy is clean across versions')

  // Equal cost, different directives: lexicographically smallest sorted ids.
  const tieSingle = planPolicyRemediation({
    policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: 24,
    candidates: [
      { id: 'q', cost: 4, directive: 'script-src', values: ["'none'"] },
      { id: 'p', cost: 4, directive: 'default-src', values: ["'none'"] },
    ],
  })
  check(tieSingle.status === 'optimal' && sameJson(tieSingle.selectedIds, ['p']),
    'equal-cost singletons break ties on sorted candidate ids')

  // Equal cost between a two-candidate bundle and a singleton: tie rule again.
  const tieBundle = planPolicyRemediation({
    policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: 24,
    candidates: [
      { id: 'b', cost: 2, directive: 'script-src', values: ["'none'"] },
      { id: 'a', cost: 1, directive: 'default-src', values: ["'none'"], requires: ['c'] },
      { id: 'c', cost: 1, directive: 'frame-ancestors', values: ["'none'"] },
    ],
  })
  check(sameJson(tieBundle.selectedIds, ['a', 'c']) && tieBundle.totalCost === 2,
    'equal-cost bundle vs singleton resolved by sorted id comparison')

  // A change that clears the type but adds a HIGH finding is rejected.
  const newHigh = planPolicyRemediation({
    policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: 24,
    candidates: [
      { id: 'bad', cost: 1, directive: 'script-src', values: ["'unsafe-inline'"] },
    ],
  })
  check(newHigh.status === 'unsatisfiable', 'new HIGH finding makes the set infeasible')
  check(sameJson(newHigh.selectedIds, []) && newHigh.totalCost === null,
    'no solution reports empty selection and null cost')

  // A SYNTAX-introducing candidate loses to a clean approved alternative.
  const syntaxAlt = planPolicyRemediation({
    policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: 24,
    candidates: [
      { id: 'bad', cost: 1, directive: 'foobar-src', values: ['x'] },
      { id: 'ok', cost: 2, directive: 'script-src', values: ["'none'"] },
    ],
  })
  check(syntaxAlt.status === 'optimal' && sameJson(syntaxAlt.selectedIds, ['ok']),
    'parser SYNTAX finding blocks the otherwise cheaper candidate')

  // Whole-policy comparison across versions: feasible in CSP1 but not CSP3.
  // First show the version split through the existing evaluator pipeline.
  const noncePolicy =
    new CspParser("object-src 'none'; script-src 'nonce-abcdefgh'").csp
  const nonceV1 = new CspEvaluator(noncePolicy, Version.CSP1).evaluate()
  const nonceV3 = new CspEvaluator(noncePolicy, Version.CSP3).evaluate()
  check(!nonceV1.some(f => f.type === MISSING),
    'CSP1 accepts the nonce policy with no missing-directive finding')
  check(hasFinding(nonceV3, MISSING, 'base-uri'),
    'CSP3 adds a high-risk missing base-uri finding for a nonce policy')
  const split = planPolicyRemediation({
    policy: "object-src 'none'",
    versions: [Version.CSP1, Version.CSP3],
    clearTypes: [MISSING],
    maxEvaluations: 24,
    candidates: [
      { id: 'nonce', cost: 3, directive: 'script-src', values: ["'nonce-abcdefgh'"] },
    ],
  })
  check(split.status === 'unsatisfiable',
    'a combination must qualify in every selected version, not on average')
  check(split.reports.length === 2 &&
    split.reports.every(r => sameJson(r.before, r.after)),
    'with no selected set the after report stays at the baseline policy')

  // Already-satisfying baseline: empty change set is optimal even at budget 0.
  const already = planPolicyRemediation({
    policy: "default-src 'none'",
    versions: VERSIONS,
    clearTypes: [MISSING],
    maxEvaluations: 0,
    candidates: [{ id: 'x', cost: 1, directive: 'img-src', values: ["'none'"] }],
  })
  check(already.status === 'optimal' && already.totalCost === 0 &&
    sameJson(already.selectedIds, []),
    'baseline meeting the goal needs no candidate evaluation and selects nothing')

  // Multiple clearTypes: every requested type must disappear together.
  const multi = planPolicyRemediation({
    policy: BASE + "; img-src http://x.example",
    versions: [Version.CSP3],
    clearTypes: [MISSING, Type.SRC_HTTP],
    maxEvaluations: 24,
    candidates: [
      { id: 's', cost: 1, directive: 'script-src', values: ["'none'"] },
      { id: 'i', cost: 1, directive: 'img-src', values: ["'none'"] },
    ],
  })
  check(multi.status === 'optimal' && sameJson(multi.selectedIds, ['i', 's']),
    'both clearTypes require both directive repairs')
  check(multi.totalCost === 2 &&
    !multi.reports[0].after.some(f => f.type === MISSING || f.type === Type.SRC_HTTP),
    'combined cost charged and both findings gone')

  // The reused pipeline really runs security and parser checks.
  const security = new CspEvaluator(
    new CspParser("default-src 'none'; script-src 'unsafe-inline'").csp,
    Version.CSP3).evaluate()
  check(hasFinding(security, Type.SCRIPT_UNSAFE_INLINE, 'script-src', "'unsafe-inline'") &&
    security.some(f => f.severity === Severity.HIGH),
    'security checks still run through the existing evaluator entry point')
  const syntax = new CspEvaluator(
    new CspParser(BASE + '; foobar-src x').csp, Version.CSP3).evaluate()
  check(hasFinding(syntax, Type.UNKNOWN_DIRECTIVE, 'foobar-src') &&
    syntax.some(f => f.severity === Severity.SYNTAX),
    'parser checks still run and report SYNTAX findings')

  // Read-only: inputs must not be mutated.
  const input = {
    policy: BASE, versions: [...VERSIONS], clearTypes: [MISSING], maxEvaluations: 5,
    candidates: [{ id: 'less', cost: 1, directive: 'script-src', values: ["'none'"] }],
  }
  const snapshot = JSON.stringify(input)
  planPolicyRemediation(input)
  check(JSON.stringify(input) === snapshot, 'planner does not mutate its input')
})

group('boundary', (check) => {
  const zeroCandidates = [
    { id: 'fix', cost: 0, directive: 'script-src', values: ["'none'"] },
    { id: 'frame', cost: 0, directive: 'frame-ancestors', values: ["'none'"] },
    { id: 'report', cost: 0, directive: 'report-to', values: ['endpoint'] },
  ]
  const fanInput = (maxEvaluations) => ({
    policy: BASE, versions: [Version.CSP3], clearTypes: [MISSING],
    maxEvaluations, candidates: zeroCandidates,
  })

  // Budget exhausted before any evaluation: incomplete, distinct from unsat.
  check(planPolicyRemediation(fanInput(0)).status === 'incomplete',
    'zero budget with an unsatisfied baseline is incomplete')
  check(planPolicyRemediation(fanInput(0)).totalCost === null &&
    sameJson(planPolicyRemediation(fanInput(0)).selectedIds, []),
    'incomplete result still reports null cost and no selection')

  // A feasible combination found but optimality unproven is best-known.
  const early = planPolicyRemediation(fanInput(1))
  check(early.status === 'best-known' && sameJson(early.selectedIds, ['fix']),
    'first feasible set under a tight budget is best-known, not optimal')

  // There are exactly seven distinct closed sets here; exhausting them proves
  // optimality, while one evaluation short stays unproven.
  check(planPolicyRemediation(fanInput(6)).status === 'best-known',
    'budget one below the search space leaves optimality unproven')
  const proven = planPolicyRemediation(fanInput(7))
  check(proven.status === 'optimal' && sameJson(proven.selectedIds, ['fix']),
    'full enumeration proves the zero-cost optimum')

  // Proven impossibility must not be confused with running out of budget.
  const impossibleInput = {
    policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: 50,
    candidates: [
      { id: 'bad', cost: 1, directive: 'script-src', values: ["'unsafe-inline'"] },
    ],
  }
  check(planPolicyRemediation(impossibleInput).status === 'unsatisfiable',
    'exhausted search with no feasible set is unsatisfiable')
  check(planPolicyRemediation({ ...impossibleInput, maxEvaluations: 0 }).status ===
    'incomplete', 'same instance at zero budget is incomplete instead')
  const unsat = planPolicyRemediation(impossibleInput)
  check(unsat.reports.length === VERSIONS.length &&
    unsat.reports.every(r => sameJson(r.before, r.after)),
    'unsatisfiable reports fall back to baseline before/after findings')

  // Illegal candidate constraints and costs are rejected up front.
  const invalidCases = [
    ['self dependency', [{ id: 'a', cost: 1, directive: 'script-src', values: ["'none'"], requires: ['a'] }]],
    ['dependency cycle', [
      { id: 'a', cost: 1, directive: 'script-src', values: ["'none'"], requires: ['b'] },
      { id: 'b', cost: 1, directive: 'img-src', values: ["'none'"], requires: ['a'] },
    ]],
    ['unknown requires', [{ id: 'a', cost: 1, directive: 'script-src', values: ["'none'"], requires: ['zzz'] }]],
    ['unknown excludes', [{ id: 'a', cost: 1, directive: 'script-src', values: ["'none'"], excludes: ['zzz'] }]],
    ['negative cost', [{ id: 'a', cost: -1, directive: 'script-src', values: ["'none'"] }]],
    ['fractional cost', [{ id: 'a', cost: 1.5, directive: 'script-src', values: ["'none'"] }]],
    ['duplicate id', [
      { id: 'a', cost: 1, directive: 'script-src', values: ["'none'"] },
      { id: 'a', cost: 2, directive: 'img-src', values: ["'none'"] },
    ]],
  ]
  for (const [label, candidates] of invalidCases) {
    check(throwsFor(() => planPolicyRemediation(
      { policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: 5, candidates })),
      'throws on ' + label)
  }
  check(throwsFor(() => planPolicyRemediation(
    { policy: BASE, versions: VERSIONS, clearTypes: [MISSING], maxEvaluations: -1, candidates: [] })),
    'throws on an invalid evaluation budget')

  // Mutual exclusion can render a candidate unreachable.
  const exclusion = planPolicyRemediation({
    policy: BASE, versions: [Version.CSP3], clearTypes: [MISSING], maxEvaluations: 24,
    candidates: [
      { id: 'x', cost: 1, directive: 'default-src', values: ["'none'"], requires: ['y'], excludes: ['y'] },
      { id: 'safe', cost: 3, directive: 'script-src', values: ["'none'"] },
      { id: 'y', cost: 1, directive: 'img-src', values: ["'none'"] },
    ],
  })
  check(exclusion.status === 'optimal' && sameJson(exclusion.selectedIds, ['safe']),
    'a candidate locked by excludes/requires conflict is skipped')

  // At most one candidate per directive is ever adopted.
  const sameDirective = planPolicyRemediation({
    policy: BASE, versions: [Version.CSP3], clearTypes: [MISSING], maxEvaluations: 24,
    candidates: [
      { id: 'dear', cost: 5, directive: 'script-src', values: ["'none'"] },
      { id: 'cheap', cost: 2, directive: 'script-src', values: ["'none'"] },
    ],
  })
  check(sameJson(sameDirective.selectedIds, ['cheap']) &&
    sameDirective.selectedIds.length === 1,
    'same-directive candidates never combine; the cheaper one wins')

  // Finding identity = type/directive/value; severity escalation counts as new.
  const identity = (type, severity, directive, value) =>
    new Finding(type, 'synthetic', severity, directive, value)
  const medium = identity(Type.SCRIPT_UNSAFE_EVAL, Severity.MEDIUM_MAYBE, 'script-src', 'x')
  check(TEST_ONLY.isFeasibleForVersion(
    [medium],
    [identity(Type.SCRIPT_UNSAFE_EVAL, Severity.HIGH, 'script-src', 'x')],
    []) === false, 'same identity escalating MEDIUM_MAYBE to HIGH is a new high risk')
  check(TEST_ONLY.isFeasibleForVersion(
    [medium],
    [identity(Type.SCRIPT_UNSAFE_EVAL, Severity.SYNTAX, 'script-src', 'x')],
    []) === false, 'same identity escalating to SYNTAX is a new high risk')
  const high = identity(Type.SCRIPT_UNSAFE_EVAL, Severity.HIGH, 'script-src', 'x')
  check(TEST_ONLY.isFeasibleForVersion([high], [high], []) === true,
    'a retained HIGH finding is not treated as newly introduced')
  check(TEST_ONLY.isFeasibleForVersion([medium], [medium], [Type.SCRIPT_UNSAFE_EVAL]) === false,
    'a requested clearType still present blocks feasibility')
  check(TEST_ONLY.isFeasibleForVersion(
    [medium],
    [medium, identity(Type.SRC_HTTP, Severity.MEDIUM, 'img-src', 'http://x')],
    []) === true, 'a new non-high finding does not block feasibility')

  // Deterministic unique result across repeated runs.
  check(sameJson(early, planPolicyRemediation(fanInput(1))),
    'repeated planning returns the identical result')
})
