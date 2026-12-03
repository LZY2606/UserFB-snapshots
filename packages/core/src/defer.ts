import { XSTATE_STOP, XSTATE_TIMER } from './constants.ts';
import { isErrorEvent } from './utils.ts';
import type {
  AnyActor,
  AnyActorScope,
  AnyEventObject,
  AnyMachineSnapshot,
  AnyStateMachine,
  AnyStateNode,
  AnyTransitionDefinition,
  StateValue
} from './types.ts';
import type {
  DeferredReleaseInspectionFacet,
  DeferralInspectionFacet,
  DeferralRegion
} from './inspection.ts';

/**
 * Runtime support for state-level `defer: ['EVENT', ...]` declarations.
 *
 * A deferred event is captured per active state-entry incarnation: the
 * coordinator keeps one bucket per live owning state node. When the owning
 * state truly exits (including an exit-and-reenter within one macrostep), the
 * bucket's records are released in arrival order by appending them to the
 * actor's mailbox as scoped re-deliveries.
 *
 * The coordinator is owned by a live machine {@link Actor}; pure/inert
 * transition scopes never create one.
 *
 * @internal
 */

/**
 * A single stashed event record. The event object is the original external
 * event (never cloned), so inspection and downstream handlers see the same
 * payload and identity.
 */
export interface DeferredRecord extends DeferralRegion {
  recordId: string;
  /** Monotonic arrival sequence across all records of the actor. */
  sequence: number;
  event: AnyEventObject;
}

/**
 * The marker carried by a mailbox item that re-delivers a deferred record.
 * The transition selection for such an item is restricted to the release
 * region while that region is still active.
 */
export type DeferredReleaseMarker = DeferralRegion & {
  recordId: string;
  sequence: number;
};

/** The resolved selection scope for a release delivery. */
export interface DeferSelectionScope {
  /** The region branch root the release is confined to. */
  root: AnyStateNode;
  /** The state value subtree rooted at {@link root}. */
  value: StateValue;
}

interface DeferBucket {
  entryId: string;
  node: AnyStateNode;
  records: DeferredRecord[];
}

/**
 * Reserved lifecycle/timer event types that must never enter the deferral
 * mechanism. This mirrors the actor's reserved event set plus the stop and
 * timer controls.
 */
const NON_DEFERRABLE_EVENT_TYPES: ReadonlySet<string> = new Set([
  XSTATE_STOP,
  XSTATE_TIMER,
  'xstate.done.actor',
  'xstate.error.actor',
  'xstate.error.execution',
  'xstate.snapshot.actor',
  'xstate.done.state',
  'xstate.after',
  'xstate.timeout.state',
  'xstate.timeout.actor'
]);

let recordCounter = 0;
let entryCounter = 0;

function nextRecordId(): string {
  recordCounter += 1;
  return `xstate-defer-record-${recordCounter}`;
}

function nextEntryId(): string {
  entryCounter += 1;
  return `xstate-defer-entry-${entryCounter}`;
}

/**
 * Whether an event arriving through the actor mailbox is eligible for the
 * deferral mechanism. Internal raises are processed inside a macrostep and
 * never reach this path; completion, error, timer and stop events are
 * explicitly excluded.
 */
export function isDeferrableExternalEvent(
  machine: AnyStateMachine,
  event: AnyEventObject
): boolean {
  if (!event || typeof event.type !== 'string') {
    return false;
  }
  if (NON_DEFERRABLE_EVENT_TYPES.has(event.type)) {
    return false;
  }
  if (isErrorEvent(event)) {
    return false;
  }
  if (typeof machine.isInternalEventType === 'function') {
    try {
      if (machine.isInternalEventType(event.type)) {
        return false;
      }
    } catch {
      // A machine without the helper behaves as if the event is public.
    }
  }
  return true;
}

/**
 * Builds the stable region identity for an owning state.
 *
 * The release region is the top-most branch of the nearest parallel state
 * that contains the owner (the parallel "region"). Nested compound states do
 * not narrow it further. Machines without a parallel ancestor release to the
 * whole machine (region path `[]`).
 */
function resolveRegion(owner: AnyStateNode): Omit<DeferralRegion, 'entryId' | 'recordId' | 'sequence'> {
  let region: AnyStateNode = owner.machine.root;
  let current: AnyStateNode | undefined = owner;
  while (current && current.parent) {
    if (current.parent.type === 'parallel') {
      region = current;
      break;
    }
    current = current.parent;
  }
  return {
    ownerStateId: owner.id,
    ownerPath: owner.path.slice(),
    regionStateId: region.id,
    regionPath: region.path.slice()
  };
}

/**
 * Enumerates every active root-to-leaf branch of a snapshot value, mirroring
 * the traversal in `selectEventTransitions`.
 */
function collectBranchChains(
  node: AnyStateNode,
  value: StateValue | undefined,
  prefix: AnyStateNode[],
  out: AnyStateNode[][]
): void {
  const chain = prefix.concat(node);
  if (typeof value === 'string') {
    const leaf = node.states?.[value];
    if (leaf) {
      out.push(chain.concat(leaf));
    } else {
      out.push(chain);
    }
    return;
  }
  const keys = value ? Object.keys(value) : [];
  if (keys.length === 0) {
    // An atomic region of a top-level parallel state serializes to `{}`.
    out.push(chain);
    return;
  }
  for (const key of keys) {
    const child = node.states?.[key];
    if (!child) {
      continue;
    }
    collectBranchChains(child, value?.[key] as StateValue | undefined, chain, out);
  }
}

interface DeferClaim {
  node: AnyStateNode;
  region: ReturnType<typeof resolveRegion>;
}

/**
 * Finds the deferral owners for an event that selection just processed.
 *
 * A branch is considered handled when one of the selected transitions has its
 * source on that branch's active chain (selection walks leaf-to-ancestor and
 * stops at the first enabled candidate). For every unhandled branch, the
 * innermost active state declaring `defer` for the event owns the stash.
 * Shared ancestors (e.g. a deferring parallel node) produce a single claim so
 * the same event is not recorded twice for one entry.
 */
export function collectDeferClaims(
  snapshot: AnyMachineSnapshot,
  event: AnyEventObject,
  selectedTransitions: readonly AnyTransitionDefinition[],
  scope?: DeferSelectionScope
): DeferClaim[] {
  const handledSources = new Set<AnyStateNode>(
    selectedTransitions.map((transition) => transition.source)
  );
  const chains: AnyStateNode[][] = [];
  if (scope) {
    // A release delivery is scoped to its region; only branches inside that
    // region can re-own the event.
    collectBranchChains(scope.root, scope.value, [], chains);
  } else {
    collectBranchChains(snapshot.machine.root, snapshot.value, [], chains);
  }

  const claimsById = new Map<string, DeferClaim>();
  for (const chain of chains) {
    if (chain.some((node) => handledSources.has(node))) {
      continue;
    }
    for (let i = chain.length - 1; i >= 0; i--) {
      const node = chain[i];
      if (node.defer?.includes(event.type)) {
        if (!claimsById.has(node.id)) {
          claimsById.set(node.id, { node, region: resolveRegion(node) });
        }
        break;
      }
    }
  }
  return [...claimsById.values()];
}

function toFacet(
  record: DeferredRecord,
  kind: 'deferred' | 'released'
): DeferralInspectionFacet | DeferredReleaseInspectionFacet {
  const base: DeferralRegion = {
    ownerStateId: record.ownerStateId,
    ownerPath: record.ownerPath.slice(),
    regionStateId: record.regionStateId,
    regionPath: record.regionPath.slice(),
    entryId: record.entryId,
    recordId: record.recordId,
    sequence: record.sequence
  };
  return { kind, ...base, eventType: record.event.type } as
    | DeferralInspectionFacet
    | DeferredReleaseInspectionFacet;
}

/**
 * Per-actor store of deferred records. Buckets are keyed by owning state
 * node id but each bucket carries a fresh `entryId` per entry incarnation, so
 * re-entering a same-named state never inherits old records.
 */
export class DeferCoordinator {
  private recordSequence = 0;
  private buckets = new Map<string, DeferBucket>();
  private pendingReleases: DeferredRecord[] = [];

  /**
   * Captures one external event into the buckets of its owning entries.
   * Returns the inspection facets (one per owning region/state).
   *
   * `sourceRecordId` is set when this capture re-stashes a record that was
   * just released, preserving the inspection correlation chain.
   */
  capture(
    snapshot: AnyMachineSnapshot,
    event: AnyEventObject,
    selectedTransitions: readonly AnyTransitionDefinition[],
    scope?: DeferSelectionScope,
    sourceRecordId?: string
  ): DeferralInspectionFacet[] {
    const claims = collectDeferClaims(snapshot, event, selectedTransitions, scope);
    const facets: DeferralInspectionFacet[] = [];
    for (const claim of claims) {
      let bucket = this.buckets.get(claim.node.id);
      if (!bucket) {
        bucket = { entryId: nextEntryId(), node: claim.node, records: [] };
        this.buckets.set(claim.node.id, bucket);
      }
      this.recordSequence += 1;
      const record: DeferredRecord = {
        recordId: nextRecordId(),
        sequence: this.recordSequence,
        event,
        entryId: bucket.entryId,
        ...claim.region
      };
      bucket.records.push(record);
      const facet = toFacet(record, 'deferred') as DeferralInspectionFacet;
      if (sourceRecordId) {
        facet.sourceRecordId = sourceRecordId;
      }
      facets.push(facet);
    }
    return facets;
  }

  /**
   * Reports states that exited during a microstep. Buckets owned by those
   * nodes are closed and their records become pending releases in arrival
   * order. Safe to call repeatedly; a bucket is removed on its first exit.
   */
  notifyExitedNodes(exitedNodes: readonly AnyStateNode[]): void {
    for (const node of exitedNodes) {
      const bucket = this.buckets.get(node.id);
      if (!bucket) {
        continue;
      }
      this.buckets.delete(node.id);
      this.pendingReleases.push(...bucket.records);
    }
  }

  /**
   * Safety-net reconciliation after a macrostep that may have bypassed the
   * microstep exit hook (for example the simple-transition fast path). Any
   * remaining bucket whose owner is absent from the next configuration is
   * released.
   */
  reconcileActiveNodes(activeNodes: ReadonlySet<AnyStateNode>): void {
    for (const [nodeId, bucket] of this.buckets) {
      if (!activeNodes.has(bucket.node)) {
        this.buckets.delete(nodeId);
        this.pendingReleases.push(...bucket.records);
      }
    }
  }

  /** Returns and clears the records waiting to be appended to the mailbox. */
  drainReleases(): DeferredRecord[] {
    const records = this.pendingReleases;
    this.pendingReleases = [];
    return records;
  }

  /** Drops every stashed and pending record (actor stop/discard). */
  dispose(): void {
    this.buckets.clear();
    this.pendingReleases = [];
  }

  /** Number of records still held in live buckets (tests/inspection). */
  public get pendingCount(): number {
    let count = this.pendingReleases.length;
    for (const bucket of this.buckets.values()) {
      count += bucket.records.length;
    }
    return count;
  }
}

/** Structural view of the Actor/scope fields the defer runtime touches. */
export interface DeferActorRuntime {
  _deferCoordinator?: DeferCoordinator;
  _collectedDeferrals?: DeferralInspectionFacet[];
  _activeDeferRelease?: DeferredReleaseMarker;
  _processingStatus?: number;
}

/**
 * The live machine Actor is its own {@link AnyActorScope} (the actor passes
 * `this._actorScope === this` into transitions), so the defer hooks read the
 * runtime fields straight off the scope. Lazy/inert scopes do not carry these
 * fields and therefore stay completely out of the mechanism (and their
 * `self` getter is never triggered here).
 */
function runtimeOf(actorScope: AnyActorScope): DeferActorRuntime {
  return actorScope as unknown as DeferActorRuntime;
}

export function getDeferCoordinator(actor: AnyActor): DeferCoordinator | undefined {
  return (actor as unknown as DeferActorRuntime)._deferCoordinator;
}

export function ensureDeferCoordinator(actor: AnyActor): DeferCoordinator {
  const runtime = actor as unknown as DeferActorRuntime;
  if (!runtime._deferCoordinator) {
    runtime._deferCoordinator = new DeferCoordinator();
  }
  return runtime._deferCoordinator;
}

/**
 * Macrostep hook: captures the outermost external event of a macrostep when
 * the machine declares `defer` and the event is eligible. A released record
 * (mailbox item carrying a marker) may be re-stashed by the configuration it
 * is delivered to, within the same selection scope; the new facet links back
 * to the released record.
 */
export function captureDeferTurn(
  actorScope: AnyActorScope,
  snapshot: AnyMachineSnapshot,
  event: AnyEventObject,
  selectedTransitions: readonly AnyTransitionDefinition[],
  scope?: DeferSelectionScope
): void {
  const runtime = runtimeOf(actorScope);
  // Only live actors (ProcessingStatus.Running === 1) own a mailbox and release
  // records; pure/inert scopes (snapshot.can, the pure transition() API) never stash.
  if (runtime._processingStatus !== 1) {
    return;
  }
  const machine = snapshot.machine as AnyStateMachine;
  if (!machine._hasDeferDeclarations) {
    return;
  }
  if (!isDeferrableExternalEvent(machine, event)) {
    return;
  }
  const coordinator =
    runtime._deferCoordinator ??
    (runtime._deferCoordinator = new DeferCoordinator());
  const facets = coordinator.capture(
    snapshot,
    event,
    selectedTransitions,
    scope,
    runtime._activeDeferRelease?.recordId
  );
  if (facets.length) {
    (runtime._collectedDeferrals ??= []).push(...facets);
  }
}

/** Microstep hook: forwards exited state nodes to the scope's coordinator. */
export function notifyDeferExits(
  actorScope: AnyActorScope,
  exitedNodes: readonly AnyStateNode[]
): void {
  const coordinator = runtimeOf(actorScope)._deferCoordinator;
  if (!coordinator) {
    return;
  }
  coordinator.notifyExitedNodes(exitedNodes);
}

function getValueAtPath(
  value: StateValue | undefined,
  path: readonly string[]
): StateValue | undefined {
  let current: unknown = value;
  for (const segment of path) {
    if (current === null || typeof current !== 'object') {
      return undefined;
    }
    current = (current as Record<string, unknown>)[segment];
  }
  return current as StateValue | undefined;
}

/**
 * Resolves the selection scope for a deferred release against the current
 * configuration. When the release region is still active, selection is
 * confined to its branch; when the region has exited, `undefined` is returned
 * so the released event is delivered through normal global selection to the
 * states that replaced it.
 */
export function resolveDeferScope(
  actorScope: AnyActorScope,
  snapshot: AnyMachineSnapshot
): DeferSelectionScope | undefined {
  const marker = runtimeOf(actorScope)._activeDeferRelease;
  if (!marker) {
    return undefined;
  }
  const root = snapshot.machine.idMap.get(marker.regionStateId);
  if (!root || !snapshot.nodes.includes(root)) {
    return undefined;
  }
  const value = getValueAtPath(snapshot.value, marker.regionPath);
  if (value === undefined) {
    return undefined;
  }
  return { root, value };
}

/** Converts a released record into the mailbox marker. */
export function toReleaseMarker(record: DeferredRecord): DeferredReleaseMarker {
  return {
    recordId: record.recordId,
    sequence: record.sequence,
    ownerStateId: record.ownerStateId,
    ownerPath: record.ownerPath.slice(),
    regionStateId: record.regionStateId,
    regionPath: record.regionPath.slice(),
    entryId: record.entryId
  };
}

/** Builds the inspection facet for the transition that processes a release. */
export function releaseFacetFromMarker(
  marker: DeferredReleaseMarker,
  eventType: string
): DeferredReleaseInspectionFacet {
  return {
    kind: 'released',
    recordId: marker.recordId,
    sequence: marker.sequence,
    ownerStateId: marker.ownerStateId,
    ownerPath: marker.ownerPath.slice(),
    regionStateId: marker.regionStateId,
    regionPath: marker.regionPath.slice(),
    entryId: marker.entryId,
    eventType
  };
}
