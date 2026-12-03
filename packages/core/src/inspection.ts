import {
  ActorRefLike,
  AnyActorLogic,
  AnyEventObject,
  AnyTransitionDefinition,
  Snapshot
} from './types.ts';

/**
 * A record of a single action executed during a transition.
 *
 * Carried in {@link TransitionInspectionEvent.actions}, this replaces the v5
 * standalone `@xstate.action` inspection event.
 *
 * @experimental
 */
export interface ActionRecord {
  /** The action type (e.g. the action creator name or `'(anonymous)'`). */
  type: string;
  /** The resolved params for the action, if any. */
  params: unknown;
}

/**
 * A record of a single event relayed to another actor during a transition.
 *
 * Carried in {@link TransitionInspectionEvent.sent}, this captures the send on
 * the _sender's_ transition — including delayed/scheduled sends that may never
 * deliver — distinct from the target actor's own processed-event transition.
 *
 * @experimental
 */
export interface SentRecord {
  /** The actor the event was sent to. */
  targetRef: ActorRefLike;
  /** The `id` of the target actor. */
  targetId: string;
  /** The event that was sent. */
  event: AnyEventObject;
  /** The delay (ms) for a scheduled send, or `undefined` for an immediate send. */
  delay?: number;
  /** The scheduling id for a scheduled send, used for cancellation. */
  id?: string;
}

/**
 * Identity and release region of a `defer`-stashed event record.
 *
 * The same `recordId` links the deferral facet on the event that was stashed
 * to the release facet on the later transition that re-delivers the original
 * event. `regionPath` identifies the active parallel region (or the whole
 * machine) the record is released to.
 *
 * @experimental
 */
export interface DeferralRegion {
  /** The stable id of the state node whose entry owns the record. */
  ownerStateId: string;
  /** The state-key path from the machine root to the owning state. */
  ownerPath: string[];
  /** The id of the region branch the record is released to. */
  regionStateId: string;
  /** The key path of the release region (`[]` for the whole machine). */
  regionPath: string[];
  /** Unique id of the owning state entry incarnation. */
  entryId: string;
  /** Unique id of the stashed record. */
  recordId: string;
  /** Arrival sequence of the record across the actor's deferral buckets. */
  sequence: number;
}

/**
 * Facet carried by the `@xstate.transition` event for an external event that
 * was captured by a state's `defer` declaration instead of being handled.
 *
 * @experimental
 */
export interface DeferralInspectionFacet extends DeferralRegion {
  kind: 'deferred';
  /** The deferred event type. */
  eventType: string;
  /**
   * Present when this stash is itself a re-deferral of a released record:
   * the `recordId` of the prior record whose release delivered this event.
   */
  sourceRecordId?: string;
}

/**
 * Facet carried by the `@xstate.transition` event that processes a previously
 * deferred record after its owning state exited. It correlates the original
 * event (the inspection event's `event`/`eventType`) with the release region.
 *
 * @experimental
 */
export interface DeferredReleaseInspectionFacet extends DeferralRegion {
  kind: 'released';
  /** The original deferred event type. */
  eventType: string;
}

interface BaseInspectionEventProperties {
  /** The session ID of the root actor. */
  rootId: string;
  /**
   * The relevant actorRef for the inspection event.
   *
   * - For `@xstate.actor` events, this is the registered actor.
   * - For `@xstate.transition` events, this is the actor that transitioned.
   */
  actorRef: ActorRefLike;
}

/**
 * Announces that an actor was created in the system (the root actor and every
 * spawned/invoked child). This is the single topology event — it carries the
 * actor identity and parent relationship needed to draw the actor graph before
 * any transitions occur.
 *
 * Actor _stop_ is derivable from `snapshot.status` on the actor's final
 * `@xstate.transition` event, so there is no separate stop event.
 *
 * @experimental
 */
export interface ActorInspectionEvent extends BaseInspectionEventProperties {
  type: '@xstate.actor';
  /** The parent actor, or `undefined` for the root actor. */
  parentRef: ActorRefLike | undefined;
  /** The `id` of the actor. */
  id: string;
  /** The source logic (or its referenced string) the actor was created from. */
  src: string | AnyActorLogic;
  /** The initial snapshot of the actor. */
  snapshot: Snapshot<unknown>;
}

/**
 * Announces an actor transition.
 *
 * All facets are flat and always present so consumers can read `event.actions`,
 * `event.sent`, and `event.microsteps` directly without narrowing on absent
 * properties. This is a superset of the v5
 * `@xstate.event`/`@xstate.snapshot`/`@xstate.action`/`@xstate.microstep`
 * events.
 *
 * @experimental
 */
export interface TransitionInspectionEvent extends BaseInspectionEventProperties {
  type: '@xstate.transition';
  eventType: string;
  /** The event that caused the transition. */
  event: AnyEventObject;
  /** The source actor that sent the event, if any. */
  sourceRef: ActorRefLike | undefined;
  /** The target actor of the transition (usually the same as `actorRef`). */
  targetRef: ActorRefLike | undefined;
  /** The resulting snapshot of the transition. */
  snapshot: Snapshot<unknown>;
  /** The microstep transition definitions taken (always present). */
  microsteps: AnyTransitionDefinition[];
  /** The actions executed during the transition (always present). */
  actions: ActionRecord[];
  /** The events relayed to other actors during the transition (always present). */
  sent: SentRecord[];
  /**
   * Deferral records captured by state `defer` declarations while processing
   * this event. Present (and non-empty) only when the event was stashed
   * instead of handled; each facet correlates the original event with the
   * owning entry and its future release region.
   */
  deferred?: DeferralInspectionFacet[];
  /**
   * Present when this transition re-delivers a record previously captured by
   * a `defer` declaration. The facet links the original event to the release
   * region that selected the transition.
   */
  deferredRelease?: DeferredReleaseInspectionFacet;
}

/**
 * A lossless inspection protocol:
 *
 * - `@xstate.actor` — actor topology (identity + parent), drawable up front.
 * - `@xstate.transition` — every transition facet: event, snapshot, source,
 *   microsteps, executed actions, and sent/scheduled events.
 *
 * POLICY: the protocol is exactly `@xstate.actor` and `@xstate.transition`. Do
 * not add event types to this union. Dead letters (undeliverable events) are
 * not inspection events: observe them with `system.onRejectedEvent`, the
 * `onRejectedEvent` actor option, the `deadLetter` runtime operation, or the
 * development warning. The protocol is deliberately
 * minimal so inspectors can be written against a fixed set. New observable
 * facets belong as fields on `@xstate.transition` (or on the existing events),
 * or are derived by the consumer. Examples of derivation: an unhandled event
 * is a `@xstate.transition` whose `snapshot` is the same reference as the
 * previous one with no `actions`; actor stop is the final transition's
 * `snapshot.status`. The `inspection.conformance.v6.test.ts` type test pins
 * the member list.
 *
 * @experimental
 */
export type InspectionEvent = ActorInspectionEvent | TransitionInspectionEvent;
