import type {
  AnyActor,
  EventObject,
  PauseOptions,
  PauseQueueOverflowHandler
} from './types.ts';

/**
 * A send was rejected because the target actor's bounded pause queue was
 * already full. The event is never silently dropped: it is reported through
 * the overflow entry points (the `onPauseQueueOverflow` option /
 * `actor.onQueueOverflow(...)` listeners, the system's rejected-event
 * dead-letter channel, and — when no handler consumes the error — a thrown
 * instance of this class from `actor.send(...)`).
 *
 * @public
 */
export class PauseQueueOverflowError extends Error {
  public override readonly name = 'PauseQueueOverflowError';
  /** The id of the actor whose pause queue overflowed. */
  public readonly actorId: string;
  /** The deterministic address of the actor whose pause queue overflowed. */
  public readonly address: string;
  /** The configured queue limit. */
  public readonly limit: number;
  /** The number of events already queued when the overflowing send arrived. */
  public readonly queueSize: number;
  /** The event that could not be queued. */
  public readonly event: EventObject;

  constructor(details: {
    actorId: string;
    address: string;
    limit: number;
    queueSize: number;
    event: EventObject;
  }) {
    super(
      `Actor "${details.actorId}" paused-event queue is full ` +
        `(limit ${Number.isFinite(details.limit) ? details.limit : 'unbounded'}, ` +
        `${details.queueSize} queued); event "${details.event.type}" was not queued.`
    );
    // Ensure `instanceof` works across ES targets and duplicated bundles.
    Object.setPrototypeOf(this, PauseQueueOverflowError.prototype);
    this.actorId = details.actorId;
    this.address = details.address;
    this.limit = details.limit;
    this.queueSize = details.queueSize;
    this.event = details.event;
  }
}

/** @public Alias for {@link PauseQueueOverflowError}. */
export const QueueOverflowError = PauseQueueOverflowError;
/** @public Alias for {@link PauseQueueOverflowError}. */
export const PauseOverflowError = PauseQueueOverflowError;
/** @public Alias for {@link PauseQueueOverflowError}. */
export const PauseQueueFullError = PauseQueueOverflowError;
/** @public Alias for {@link PauseQueueOverflowError}. */
export const QueueFullError = PauseQueueOverflowError;
/** @public Alias for {@link PauseQueueOverflowError}. */
export const PauseQueueLimitError = PauseQueueOverflowError;

/**
 * Normalizes a queue limit: `undefined` means unbounded; negative or
 * non-finite values are rejected rather than silently producing a weird
 * queue. `0` is a valid limit (every paused send overflows).
 *
 * @internal
 */
export function normalizePauseQueueLimit(value: unknown): number {
  if (value === undefined || value === null) {
    return Number.POSITIVE_INFINITY;
  }
  const limit = typeof value === 'number' ? value : Number(value);
  if (!Number.isFinite(limit) || limit < 0) {
    throw new Error(
      `pauseQueueLimit must be a non-negative finite number, received ${String(
        value
      )}`
    );
  }
  return Math.floor(limit);
}

/** Accepts `pause({ queueLimit })`, `pause(limit)` and `pause()`. */
export function normalizePauseOptions(
  options?: PauseOptions | number
): PauseOptions {
  if (options === undefined) {
    return {};
  }
  if (typeof options === 'number') {
    return { queueLimit: options };
  }
  return options;
}

type PauseConfigCarrier = {
  pauseQueueLimit?: unknown;
  queueLimit?: unknown;
  limit?: unknown;
  maxQueueSize?: unknown;
  pauseQueueMaxSize?: unknown;
  maxPauseQueueSize?: unknown;
  queueMaxSize?: unknown;
  maxPendingEvents?: unknown;
  pause?: PauseOptions | boolean | undefined;
  onPauseQueueOverflow?: unknown;
  onQueueOverflow?: unknown;
  onPauseOverflow?: unknown;
  onQueueOverflowError?: unknown;
  onOverflow?: unknown;
};

const LIMIT_KEYS = [
  'pauseQueueLimit',
  'queueLimit',
  'limit',
  'maxQueueSize',
  'pauseQueueMaxSize',
  'maxPauseQueueSize',
  'queueMaxSize',
  'maxPendingEvents'
] as const;

const HANDLER_KEYS = [
  'onPauseQueueOverflow',
  'onQueueOverflow',
  'onPauseOverflow',
  'onQueueOverflowError',
  'onOverflow'
] as const;

function readNestedPause(options: unknown): PauseOptions | undefined {
  const carrier = (options ?? {}) as PauseConfigCarrier;
  return carrier.pause && typeof carrier.pause === 'object'
    ? (carrier.pause as PauseOptions)
    : undefined;
}

/**
 * Reads an explicitly provided queue limit from pause options, accepting the
 * canonical name and common aliases. Returns `undefined` when no limit was
 * given so callers can keep a previously configured default.
 *
 * @internal
 */
export function readPauseQueueLimit(options: unknown): number | undefined {
  const carrier = (options ?? {}) as PauseConfigCarrier;
  const nested = readNestedPause(options);
  const raw =
    LIMIT_KEYS.map((key) => carrier[key]).find(
      (value) => value !== undefined
    ) ?? nested?.queueLimit;
  if (raw === undefined) {
    return undefined;
  }
  return normalizePauseQueueLimit(raw);
}

/**
 * Reads an explicitly provided overflow handler from pause options.
 *
 * @internal
 */
export function readPauseOverflowHandler(
  options: unknown
): PauseQueueOverflowHandler | undefined {
  const carrier = (options ?? {}) as PauseConfigCarrier;
  const nested = readNestedPause(options);
  const raw =
    HANDLER_KEYS.map((key) => carrier[key]).find(
      (value) => typeof value === 'function'
    ) ??
    (typeof nested?.onOverflow === 'function' ? nested.onOverflow : undefined);
  return typeof raw === 'function'
    ? (raw as PauseQueueOverflowHandler)
    : undefined;
}

/**
 * Resolves the pause configuration from `createActor` options, accepting the
 * canonical names and common aliases. When no limit is configured the queue
 * is unbounded.
 *
 * @internal
 */
export function resolvePauseConfig(options: unknown): {
  limit: number;
  handler: PauseQueueOverflowHandler | undefined;
} {
  return {
    limit: readPauseQueueLimit(options) ?? Number.POSITIVE_INFINITY,
    handler: readPauseOverflowHandler(options)
  };
}

/**
 * Whether an actor is currently paused by its own `pause()` call or by a
 * paused ancestor in its actor tree.
 *
 * @public
 */
export function isActorPaused(actor: AnyActor | undefined): boolean {
  let node: AnyActor | undefined = actor;
  while (node) {
    if ((node as { _ownPaused?: boolean })._ownPaused === true) {
      return true;
    }
    node = node._parent as AnyActor | undefined;
  }
  return false;
}

/**
 * Returns the actor itself plus every live co-located actor in its
 * descendant tree, in registry iteration order (parents are registered
 * before their children).
 *
 * @internal
 */
export function collectActorSubtree(root: AnyActor): AnyActor[] {
  const registry = root.system?._peekChildren?.() as
    | Map<string, AnyActor>
    | undefined;
  if (!registry) {
    return [root];
  }
  const subtree: AnyActor[] = [];
  for (const candidate of registry.values()) {
    let node: AnyActor | undefined = candidate;
    while (node) {
      if (node === root) {
        subtree.push(candidate);
        break;
      }
      node = node._parent as AnyActor | undefined;
    }
  }
  // The root is always part of its own tree even if the registry view is
  // missing it.
  if (!subtree.includes(root)) {
    subtree.unshift(root);
  }
  return subtree;
}

/**
 * Explicit pause entry point for an actor ref. The actor returned by
 * `createActor` already has `pause()`; this helper is for refs typed as the
 * narrow `ActorRef` contract or for functional call sites.
 *
 * @public
 */
export function pauseActor(
  actor: AnyActor,
  options?: PauseOptions | number
): AnyActor {
  const pausable = actor as AnyActor & {
    pause?: (options?: PauseOptions | number) => unknown;
  };
  if (typeof pausable.pause === 'function') {
    pausable.pause(normalizePauseOptions(options));
  }
  return actor;
}

/**
 * Explicit resume entry point for an actor ref. Releasing a parent does not
 * release a descendant that paused itself.
 *
 * @public
 */
export function resumeActor(actor: AnyActor): AnyActor {
  const pausable = actor as AnyActor & { resume?: () => unknown };
  if (typeof pausable.resume === 'function') {
    pausable.resume();
  }
  return actor;
}
