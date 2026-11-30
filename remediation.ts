/**
 * @fileoverview Read-only remediation planning for approved CSP changes.
 *
 * Given a baseline policy, the CSP versions of interest, the Finding types
 * that must be cleared and a set of approved candidate changes, this module
 * searches for the cheapest internally consistent combination of candidates
 * that clears every requested Finding type without introducing new HIGH or
 * SYNTAX Findings. Candidates may declare dependencies (requires) and mutual
 * exclusions (excludes); at most one candidate per directive may be adopted.
 *
 * The parser and the evaluator are reused unchanged: every compared policy is
 * the complete result of applying one whole change set to the original policy
 * and re-running the existing pipeline. Nothing in this module mutates the
 * caller's inputs.
 */

import {Csp, Version} from './csp';
import {CspEvaluator, DEFAULT_CHECKS} from './evaluator';
import {Finding, Severity, Type} from './finding';
import {CspParser} from './parser';


/**
 * Largest candidate set the bit-mask search supports (bitwise masks stay
 * within 30 safe integer bits).
 */
const MAX_CANDIDATES = 30;


/** Result status of a remediation plan. */
export enum RemediationStatus {
  /** A feasible combination was found and proven cheapest. */
  OPTIMAL = 'optimal',
  /** A feasible combination was found, but optimality is unproven. */
  BEST_KNOWN = 'best-known',
  /** No feasible combination exists and the search space was exhausted. */
  UNSATISFIABLE = 'unsatisfiable',
  /** The evaluation budget ran out before any feasible combination was found. */
  INCOMPLETE = 'incomplete',
}


/** An approved, single-directive CSP change. */
export interface RemediationCandidate {
  id: string;
  /** Non-negative integer adoption cost. */
  cost: number;
  /** Directive whose values are replaced. */
  directive: string;
  /** New directive values. */
  values: string[];
  /** Candidate IDs that must be adopted together with this one. */
  requires?: string[];
  /** Candidate IDs that are mutually exclusive with this one. */
  excludes?: string[];
}


/** Input of {@link planPolicyRemediation}. */
export interface PlanPolicyRemediationInput {
  /** Baseline Content Security Policy as a string. */
  policy: string;
  /** CSP versions that every candidate policy must be evaluated against. */
  versions: Version[];
  /** Finding types that must not remain in any feasible candidate policy. */
  clearTypes: Type[];
  /** Approved candidate changes. */
  candidates: RemediationCandidate[];
  /** Maximum number of distinct candidate policies that may be evaluated. */
  maxEvaluations: number;
}


/** Before/after Findings for one of the requested CSP versions. */
export interface RemediationReport {
  version: Version;
  /** Findings reported for the baseline policy. */
  before: Finding[];
  /** Findings reported for the policy produced by the selected change set. */
  after: Finding[];
}


/** Result of {@link planPolicyRemediation}. */
export interface PlanPolicyRemediationResult {
  status: RemediationStatus;
  /** Sorted IDs of the selected candidates (including dependencies). */
  selectedIds: string[];
  /** Summed cost of the selected candidates, or null when none was found. */
  totalCost: number|null;
  /** One report per requested version, in request order. */
  reports: RemediationReport[];
}


/** A validated candidate together with its resolved relations. */
interface ValidatedCandidate {
  candidate: RemediationCandidate;
  requires: number[];
  excludes: number[];
}


/** Node of the best-first search: one closed, internally consistent set. */
interface SearchNode {
  mask: number;
  cost: number;
  ids: string[];
  /** Per-version Findings, filled in when the node is evaluated. */
  reports?: RemediationReport[];
}


/**
 * Identity of a Finding for before/after comparison, as specified:
 * type, directive and value (severity is reported but not part of identity).
 */
function findingIdentity(finding: Finding): string {
  return finding.type + '|' + finding.directive + '|' + (finding.value ?? '');
}


function isHighRisk(severity: Severity): boolean {
  return severity === Severity.HIGH || severity === Severity.SYNTAX;
}


/**
 * Validates the request and resolves candidate relations to index arrays.
 * Throws Error on invalid costs, illegal constraints or malformed input.
 */
function validate(input: PlanPolicyRemediationInput): ValidatedCandidate[] {
  if (!input || typeof input.policy !== 'string' ||
      input.policy.trim() === '') {
    throw new Error('planPolicyRemediation: policy must be a non-empty string');
  }
  if (!Array.isArray(input.versions) || input.versions.length === 0) {
    throw new Error(
        'planPolicyRemediation: versions must be a non-empty array of CSP versions');
  }
  for (const version of input.versions) {
    if (version !== Version.CSP1 && version !== Version.CSP2 &&
        version !== Version.CSP3) {
      throw new Error(
          'planPolicyRemediation: unsupported CSP version: ' + version);
    }
  }
  if (!Array.isArray(input.clearTypes)) {
    throw new Error('planPolicyRemediation: clearTypes must be an array');
  }
  for (const clearType of input.clearTypes) {
    if (!Number.isInteger(clearType)) {
      throw new Error(
          'planPolicyRemediation: clearTypes must contain Finding types');
    }
  }
  if (!Array.isArray(input.candidates)) {
    throw new Error('planPolicyRemediation: candidates must be an array');
  }
  if (input.candidates.length > MAX_CANDIDATES) {
    throw new Error(
        'planPolicyRemediation: at most ' + MAX_CANDIDATES +
        ' candidates are supported');
  }
  if (!Number.isInteger(input.maxEvaluations) || input.maxEvaluations < 0) {
    throw new Error(
        'planPolicyRemediation: maxEvaluations must be a non-negative integer');
  }

  const candidates = input.candidates;
  const byId = new Map<string, number>();
  candidates.forEach((entry, index) => {
    if (!entry || typeof entry.id !== 'string' || entry.id.trim() === '') {
      throw new Error(
          'planPolicyRemediation: every candidate needs a non-empty id');
    }
    if (byId.has(entry.id)) {
      throw new Error(
          'planPolicyRemediation: duplicate candidate id: ' + entry.id);
    }
    byId.set(entry.id, index);

    if (!Number.isInteger(entry.cost) || entry.cost < 0) {
      throw new Error(
          'planPolicyRemediation: candidate "' + entry.id +
          '" has an invalid cost (non-negative integer required)');
    }
    if (typeof entry.directive !== 'string' ||
        entry.directive.trim() === '') {
      throw new Error(
          'planPolicyRemediation: candidate "' + entry.id +
          '" needs a non-empty directive');
    }
    if (!Array.isArray(entry.values) ||
        !entry.values.every(value => typeof value === 'string')) {
      throw new Error(
          'planPolicyRemediation: candidate "' + entry.id +
          '" needs a values array of strings');
    }
    for (const field of ['requires', 'excludes'] as const) {
      const relations = entry[field];
      if (relations !== undefined &&
          (!Array.isArray(relations) ||
           !relations.every(relation => typeof relation === 'string'))) {
        throw new Error(
            'planPolicyRemediation: candidate "' + entry.id + '" field "' +
            field + '" must be an array of candidate IDs');
      }
    }
  });

  const validated: ValidatedCandidate[] = candidates.map(candidate => ({
    candidate,
    requires: (candidate.requires || []).map(id => {
      const index = byId.get(id);
      if (index === undefined) {
        throw new Error(
            'planPolicyRemediation: candidate "' + candidate.id +
            '" requires unknown candidate id: ' + id);
      }
      if (id === candidate.id) {
        throw new Error(
            'planPolicyRemediation: candidate "' + candidate.id +
            '" cannot depend on itself');
      }
      return index;
    }),
    excludes: (candidate.excludes || []).map(id => {
      const index = byId.get(id);
      if (index === undefined) {
        throw new Error(
            'planPolicyRemediation: candidate "' + candidate.id +
            '" excludes unknown candidate id: ' + id);
      }
      if (id === candidate.id) {
        throw new Error(
            'planPolicyRemediation: candidate "' + candidate.id +
            '" cannot exclude itself');
      }
      return index;
    }),
  }));

  // Reject dependency cycles (self-dependencies were rejected above).
  const state = new Array<0|1|2>(validated.length).fill(0);
  const visit = (index: number): void => {
    state[index] = 1;
    for (const required of validated[index].requires) {
      if (state[required] === 1) {
        throw new Error(
            'planPolicyRemediation: dependency cycle involving candidate "' +
            candidates[index].id + '"');
      }
      if (state[required] === 0) {
        visit(required);
      }
    }
    state[index] = 2;
  };
  for (let i = 0; i < validated.length; i++) {
    if (state[i] === 0) {
      visit(i);
    }
  }

  return validated;
}


/**
 * Closes a candidate bit mask over the requires relation, returning a mask
 * containing the original candidates plus every transitive dependency.
 * Validation guarantees all references resolve.
 */
function closeOverDependencies(
    mask: number, validated: ValidatedCandidate[]): number {
  let closed = mask;
  let changed = true;
  while (changed) {
    changed = false;
    for (let i = 0; i < validated.length; i++) {
      if ((closed & (1 << i)) === 0) {
        continue;
      }
      for (const required of validated[i].requires) {
        const bit = 1 << required;
        if ((closed & bit) === 0) {
          closed |= bit;
          changed = true;
        }
      }
    }
  }
  return closed;
}


/**
 * Checks the closed candidate set behind mask for mutual exclusion and the
 * "at most one candidate per directive" rule.
 */
function isInternallyConsistent(
    mask: number, validated: ValidatedCandidate[]): boolean {
  const members: number[] = [];
  for (let i = 0; i < validated.length; i++) {
    if (mask & (1 << i)) {
      members.push(i);
    }
  }

  const directives = new Set<string>();
  for (const i of members) {
    const directive = validated[i].candidate.directive.toLowerCase();
    if (directives.has(directive)) {
      return false;
    }
    directives.add(directive);

    // Exclusion is treated as a symmetric, mutually exclusive relation.
    for (const excluded of validated[i].excludes) {
      if (mask & (1 << excluded)) {
        return false;
      }
    }
  }
  return true;
}


/** Binary heap ordered by (cost, lexicographically sorted candidate IDs). */
class CandidateHeap {
  private nodes: SearchNode[] = [];

  get size(): number {
    return this.nodes.length;
  }

  /** Cost of the node that pop() would return. */
  peekCost(): number {
    return this.nodes[0].cost;
  }

  push(node: SearchNode): void {
    this.nodes.push(node);
    this.bubbleUp(this.nodes.length - 1);
  }

  pop(): SearchNode {
    const root = this.nodes[0];
    const last = this.nodes.pop() as SearchNode;
    if (this.nodes.length > 0) {
      this.nodes[0] = last;
      this.sinkDown(0);
    }
    return root;
  }

  private static compare(a: SearchNode, b: SearchNode): number {
    if (a.cost !== b.cost) {
      return a.cost - b.cost;
    }
    const length = Math.min(a.ids.length, b.ids.length);
    for (let i = 0; i < length; i++) {
      if (a.ids[i] < b.ids[i]) {
        return -1;
      }
      if (a.ids[i] > b.ids[i]) {
        return 1;
      }
    }
    return a.ids.length - b.ids.length;
  }

  private bubbleUp(index: number): void {
    while (index > 0) {
      const parent = (index - 1) >> 1;
      if (CandidateHeap.compare(this.nodes[index], this.nodes[parent]) >= 0) {
        break;
      }
      [this.nodes[index], this.nodes[parent]] =
          [this.nodes[parent], this.nodes[index]];
      index = parent;
    }
  }

  private sinkDown(index: number): void {
    const last = this.nodes.length - 1;
    while (true) {
      const left = 2 * index + 1;
      const right = left + 1;
      let smallest = index;
      if (left <= last &&
          CandidateHeap.compare(this.nodes[left], this.nodes[smallest]) < 0) {
        smallest = left;
      }
      if (right <= last &&
          CandidateHeap.compare(this.nodes[right], this.nodes[smallest]) < 0) {
        smallest = right;
      }
      if (smallest === index) {
        break;
      }
      [this.nodes[index], this.nodes[smallest]] =
          [this.nodes[smallest], this.nodes[index]];
      index = smallest;
    }
  }
}


/** Applies one whole change set to a clone of the baseline CSP. */
function applyCandidates(
    baseline: Csp, mask: number, validated: ValidatedCandidate[]): Csp {
  const candidateCsp = baseline.clone();
  for (let i = 0; i < validated.length; i++) {
    if (mask & (1 << i)) {
      const entry = validated[i].candidate;
      candidateCsp.directives[entry.directive.toLowerCase()] =
          [...entry.values];
    }
  }
  return candidateCsp;
}


/**
 * Re-runs the existing parser and evaluator pipeline on a candidate policy
 * for one CSP version. Both the security and parser checks run, because the
 * default check set contains both.
 */
function evaluatePolicy(policy: Csp, version: Version): Finding[] {
  // Re-parse the complete serialized policy so parser logic and parser checks
  // observe exactly what a browser would receive.
  const parsed = new CspParser(policy.convertToString()).csp;
  return new CspEvaluator(parsed, version).evaluate(
      undefined, DEFAULT_CHECKS);
}


/**
 * A candidate policy is feasible for a version when every requested Finding
 * type is cleared and no HIGH/SYNTAX Finding is newly added. A pre-existing
 * Finding whose identity merely escalates to HIGH/SYNTAX counts as new.
 */
function isFeasibleForVersion(
    before: Finding[], after: Finding[], clearTypes: Type[]): boolean {
  const beforeByIdentity = new Map<string, Severity>();
  for (const finding of before) {
    const identity = findingIdentity(finding);
    const known = beforeByIdentity.get(identity);
    // Keep the numerically smallest severity, i.e. the highest risk one.
    if (known === undefined || finding.severity < known) {
      beforeByIdentity.set(identity, finding.severity);
    }
  }

  for (const finding of after) {
    if (clearTypes.includes(finding.type)) {
      return false;
    }
    if (isHighRisk(finding.severity)) {
      const previousSeverity = beforeByIdentity.get(findingIdentity(finding));
      if (previousSeverity === undefined ||
          !isHighRisk(previousSeverity)) {
        return false;
      }
    }
  }
  return true;
}


/**
 * Plans a read-only remediation of a baseline CSP from approved candidate
 * changes. See {@link PlanPolicyRemediationInput} and
 * {@link PlanPolicyRemediationResult} for the contract.
 */
export function planPolicyRemediation(
    input: PlanPolicyRemediationInput): PlanPolicyRemediationResult {
  const validated = validate(input);
  const baseline = new CspParser(input.policy).csp;
  const clearTypes = [...input.clearTypes];

  // Baseline findings per requested version, in request order.
  const baselineFindings =
      input.versions.map(version => evaluatePolicy(baseline, version));

  const noSolutionReports: RemediationReport[] = input.versions.map(
      (version, index) => ({
        version,
        before: baselineFindings[index],
        // Without a selected change set the policy stays at the baseline.
        after: baselineFindings[index],
      }));

  const toNode = (mask: number): SearchNode => {
    const ids: string[] = [];
    let cost = 0;
    for (let i = 0; i < validated.length; i++) {
      if (mask & (1 << i)) {
        ids.push(validated[i].candidate.id);
        cost += validated[i].candidate.cost;
      }
    }
    ids.sort();
    return {mask, cost, ids};
  };

  const baselineFeasible = baselineFindings.every(
      (findings, versionIndex) => isFeasibleForVersion(
          baselineFindings[versionIndex], findings, clearTypes));
  if (baselineFeasible) {
    // The unchanged policy already meets the goal, so the empty change set is
    // the unique optimum (non-negative costs) and costs no candidate
    // evaluation, because its findings are the baseline reports above.
    return {
      status: RemediationStatus.OPTIMAL,
      selectedIds: [],
      totalCost: 0,
      reports: noSolutionReports,
    };
  }

  // Best-first search over non-empty, closed and internally consistent
  // candidate sets. The heap order (cost, then sorted IDs) makes the first
  // feasible node the unique optimum; lazy expansion keeps every reachable
  // set in the heap.
  const heap = new CandidateHeap();
  const enqueued = new Set<number>();
  const seed = (mask: number): void => {
    if (mask === 0 || enqueued.has(mask) ||
        !isInternallyConsistent(mask, validated)) {
      return;
    }
    enqueued.add(mask);
    heap.push(toNode(mask));
  };
  for (let i = 0; i < validated.length; i++) {
    seed(closeOverDependencies(1 << i, validated));
  }

  let evaluations = 0;
  let best: SearchNode|null = null;
  let bestCost: number|null = null;
  let exhausted = true;

  while (heap.size > 0) {
    // Every node with a strictly lower cost was already popped, so a feasible
    // node on hand once costs rise above it is the proven cheapest.
    if (bestCost !== null && heap.peekCost() > bestCost) {
      break;
    }
    if (evaluations >= input.maxEvaluations) {
      exhausted = false;
      break;
    }
    const node = heap.pop();
    evaluations++;

    const candidateCsp = applyCandidates(baseline, node.mask, validated);
    const afterFindings = input.versions.map(
        version => evaluatePolicy(candidateCsp, version));
    const feasible = afterFindings.every(
        (after, versionIndex) => isFeasibleForVersion(
            baselineFindings[versionIndex], after, clearTypes));

    if (feasible) {
      // The heap yields nodes by (cost, sorted IDs), so the first feasible
      // node is the unique winner; later feasible nodes can only be equal- or
      // higher-cost ties and never replace it.
      if (best === null) {
        node.reports = input.versions.map((version, index) => ({
          version,
          before: baselineFindings[index],
          after: afterFindings[index],
        }));
        best = node;
        bestCost = node.cost;
      }
      // Feasible sets are never expanded: their supersets cannot be cheaper
      // and never win an equal-cost tie.
      continue;
    }

    // Expand: add each candidate not yet in the set, close over dependencies
    // and keep only internally consistent, not-yet-enqueued sets.
    for (let i = 0; i < validated.length; i++) {
      if (node.mask & (1 << i)) {
        continue;
      }
      seed(closeOverDependencies(node.mask | (1 << i), validated));
    }
  }

  if (best !== null && best.reports) {
    return {
      status: exhausted ? RemediationStatus.OPTIMAL :
                          RemediationStatus.BEST_KNOWN,
      selectedIds: best.ids,
      totalCost: best.cost,
      reports: best.reports,
    };
  }

  return {
    status: exhausted ? RemediationStatus.UNSATISFIABLE :
                        RemediationStatus.INCOMPLETE,
    selectedIds: [],
    totalCost: null,
    reports: noSolutionReports,
  };
}


/** Test-only helpers, mirroring the TEST_ONLY export in parser.ts. */
export const TEST_ONLY = {
  isFeasibleForVersion,
  findingIdentity,
};
