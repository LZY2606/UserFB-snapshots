import type {
  Coords,
  ElementRects,
  Placement,
  Rect,
  Side,
  SideObject,
  Strategy,
} from '@floating-ui/utils';

import {computePosition} from './computePosition';
import {detectOverflow} from './detectOverflow';
import type {
  ComputePositionReturn,
  FloatingElement,
  Middleware,
  Platform,
  ReferenceElement,
} from './types';

// Default bound for middleware reset loops of a single candidate. Keeps one
// misbehaving floating element from stalling the whole batch.
const DEFAULT_BATCH_MAX_RESETS = 10;

// Shared empty boundary so platform-level clipping rect caches stay warm.
const EMPTY_BOUNDARY: Array<never> = [];

const SIDES: Array<Side> = ['top', 'right', 'bottom', 'left'];

/**
 * A single floating element that participates in a batch layout pass.
 */
export interface BatchItem {
  /**
   * Stable identifier used for ordering ties, previous-position lookups and
   * conflict reporting.
   */
  id: string;
  reference: ReferenceElement;
  floating: FloatingElement;
  /**
   * Higher priority items are positioned first and therefore win contested
   * space. Ties are broken by ascending `id`.
   * @default 0
   */
  priority?: number | undefined;
  /**
   * Allowed placements, in preference order. The list order is the final
   * tie-breaker between otherwise equal candidates.
   */
  placements: Array<Placement>;
  /**
   * Middleware used to generate each candidate position.
   */
  middleware?: Array<Middleware | null | undefined | false> | undefined;
  /**
   * @default 'absolute'
   */
  strategy?: Strategy | undefined;
}

/**
 * Explains why a chosen candidate is (near-)infeasible.
 */
export type BatchConflict =
  | {type: 'clipping'; side: Side; amount: number}
  | {type: 'protected'; id: string; area: number}
  | {type: 'floating'; id: string; area: number};

export interface BatchItemResult extends ComputePositionReturn {
  id: string;
  /**
   * Whether the chosen candidate lies fully inside the clipping rect and
   * clears every other anchor's protected rect.
   */
  feasible: boolean;
  /**
   * Overflow of the chosen candidate relative to the shared clipping rect.
   * Positive values overflow by that many pixels.
   */
  overflow: SideObject;
  /**
   * Objects the chosen candidate collides with. Empty when `feasible` and
   * no overlap with already-placed floating elements exists.
   */
  conflicts: Array<BatchConflict>;
}

export interface ComputeBatchPositionConfig {
  platform: Platform;
  /**
   * The clipping rect shared by the whole batch, in the same coordinate
   * space the platform's `getClippingRect` returns.
   */
  clippingRect: Rect;
  /**
   * Positions from the previous layout pass, keyed by item id. Used to
   * prefer candidates that minimize movement.
   */
  previous?:
    | Record<string, Coords | undefined>
    | ReadonlyMap<string, Coords>
    | undefined;
  /**
   * Bound for middleware reset loops per generated candidate.
   * @default 10
   */
  maxResets?: number | undefined;
}

export interface ComputeBatchPositionReturn {
  /**
   * Item ids in the order they were placed (priority desc, then id asc).
   */
  order: Array<string>;
  /**
   * Chosen layout per item id.
   */
  results: Record<string, BatchItemResult>;
}

type PlatformWithDetectOverflow = Platform & {
  detectOverflow: typeof detectOverflow;
};

// Wraps a platform so that, within a single batch update, every element's
// rect-like reads happen at most once. The batch performs no DOM writes
// while computing, so cached reads stay valid for the whole pass.
function createMemoizedPlatform(platform: Platform): Platform {
  const memoized: Platform = {...platform};

  const memoize = <Args extends Array<unknown>, Result>(
    fn: ((...args: Args) => Result) | undefined,
    isSameArgs?: (a: Args, b: Args) => boolean,
  ): ((...args: Args) => Result) | undefined => {
    if (!fn) {
      return fn;
    }
    const cache: Array<{args: Args; value: Result}> = [];
    return (...args: Args): Result => {
      const hit = cache.find((entry) =>
        isSameArgs
          ? isSameArgs(entry.args, args)
          : entry.args.every((arg, index) => arg === args[index]),
      );
      if (hit) {
        return hit.value;
      }
      // Call with the memoized platform as `this` so platform methods that
      // delegate to sibling methods (e.g. the DOM platform's
      // `getElementRects`) also hit the cache.
      const value = fn.apply(memoized, args);
      cache.push({args, value});
      return value;
    };
  };

  memoized.getElementRects = memoize(
    platform.getElementRects,
    (a, b) =>
      a[0].reference === b[0].reference &&
      a[0].floating === b[0].floating &&
      a[0].strategy === b[0].strategy,
  )!;
  memoized.getClippingRect = memoize(
    platform.getClippingRect,
    (a, b) =>
      a[0].element === b[0].element &&
      a[0].boundary === b[0].boundary &&
      a[0].rootBoundary === b[0].rootBoundary &&
      a[0].strategy === b[0].strategy,
  )!;
  memoized.getDimensions = memoize(platform.getDimensions)!;
  memoized.getOffsetParent = memoize(platform.getOffsetParent);
  memoized.getDocumentElement = memoize(platform.getDocumentElement);
  memoized.getClientRects = memoize(platform.getClientRects);
  memoized.getScale = memoize(platform.getScale);
  memoized.isRTL = memoize(platform.isRTL);
  memoized.isElement = memoize(platform.isElement);
  memoized.convertOffsetParentRelativeRectToViewportRelativeRect = memoize(
    platform.convertOffsetParentRelativeRectToViewportRelativeRect,
    (a, b) =>
      a[0].elements === b[0].elements &&
      a[0].offsetParent === b[0].offsetParent &&
      a[0].strategy === b[0].strategy &&
      a[0].rect.x === b[0].rect.x &&
      a[0].rect.y === b[0].rect.y &&
      a[0].rect.width === b[0].rect.width &&
      a[0].rect.height === b[0].rect.height,
  );

  return memoized;
}

function getIntersectionArea(a: Rect, b: Rect): number {
  const width = Math.min(a.x + a.width, b.x + b.width) - Math.max(a.x, b.x);
  const height =
    Math.min(a.y + a.height, b.y + b.height) - Math.max(a.y, b.y);
  return width > 0 && height > 0 ? width * height : 0;
}

function compareIds(a: string, b: string): number {
  return a < b ? -1 : a > b ? 1 : 0;
}

// Lexicographic candidate ranking: feasibility, then mutual overlap, then
// movement from the previous position, then allowed-list order.
function isBetterCandidate(
  candidate: EvaluatedCandidate,
  best: EvaluatedCandidate,
): boolean {
  if (candidate.feasible !== best.feasible) {
    return candidate.feasible;
  }
  if (candidate.overlapArea !== best.overlapArea) {
    return candidate.overlapArea < best.overlapArea;
  }
  if (candidate.previousDistanceSquared !== best.previousDistanceSquared) {
    return candidate.previousDistanceSquared < best.previousDistanceSquared;
  }
  return candidate.index < best.index;
}

interface EvaluatedCandidate {
  index: number;
  result: ComputePositionReturn;
  rect: Rect;
  overflow: SideObject;
  feasible: boolean;
  overlapArea: number;
  previousDistanceSquared: number;
  protectedHits: Array<{id: string; area: number}>;
}

/**
 * Lays out a group of floating elements that share one clipping rect, e.g.
 * multiple annotation popovers on the same toolbar. Candidate positions are
 * still produced by `computePosition` and its middleware; this function only
 * orders the items and scores the generated candidates:
 *
 * 1. Items are placed greedily in priority (desc) then `id` (asc) order, so
 *    high-priority items are guaranteed first pick of in-bounds,
 *    protected-rect-clearing candidates.
 * 2. Feasible candidates (fully inside the clipping rect, not covering any
 *    other anchor's protected rect) beat infeasible ones.
 * 3. Overlap area with already-placed floating elements is minimized.
 * 4. Squared distance to the item's previous position is minimized.
 * 5. The allowed-placements list order breaks remaining ties.
 *
 * When no feasible candidate exists, the best-scoring infeasible one is
 * kept and its `overflow`/`conflicts` explain why.
 */
export const computeBatchPosition = async (
  items: Array<BatchItem>,
  config: ComputeBatchPositionConfig,
): Promise<ComputeBatchPositionReturn> => {
  const {
    clippingRect,
    previous,
    maxResets = DEFAULT_BATCH_MAX_RESETS,
  } = config;

  const ids = new Set<string>();
  for (const item of items) {
    if (ids.has(item.id)) {
      throw new Error(`Duplicate batch item id: ${item.id}`);
    }
    ids.add(item.id);
    if (item.placements.length === 0) {
      throw new Error(`Batch item "${item.id}" has no allowed placements`);
    }
  }

  const platform = createMemoizedPlatform(config.platform);
  const platformWithDetectOverflow: PlatformWithDetectOverflow = platform
    .detectOverflow
    ? (platform as PlatformWithDetectOverflow)
    : {...platform, detectOverflow};

  const sorted = [...items].sort(
    (a, b) => (b.priority ?? 0) - (a.priority ?? 0) || compareIds(a.id, b.id),
  );

  // Read every element's rects exactly once up front; later reads inside
  // candidate generation hit the memoized platform.
  const rectsById: Record<string, ElementRects> = {};
  for (const item of sorted) {
    rectsById[item.id] = await platform.getElementRects({
      reference: item.reference,
      floating: item.floating,
      strategy: item.strategy ?? 'absolute',
    });
  }

  const previousOf = (id: string): Coords | undefined =>
    previous instanceof Map ? previous.get(id) : previous?.[id];

  const placed: Array<{id: string; rect: Rect}> = [];
  const order: Array<string> = [];
  const results: Record<string, BatchItemResult> = {};

  for (const item of sorted) {
    const strategy = item.strategy ?? 'absolute';
    const rects = rectsById[item.id];
    const protectedRects = sorted
      .filter((other) => other.id !== item.id)
      .map((other) => ({id: other.id, rect: rectsById[other.id].reference}));
    const previousCoords = previousOf(item.id);

    let best: EvaluatedCandidate | null = null;

    for (let index = 0; index < item.placements.length; index++) {
      const placement = item.placements[index];
      const result = await computePosition(item.reference, item.floating, {
        placement,
        strategy,
        middleware: item.middleware,
        platform,
        maxResets,
      });

      const rect: Rect = {
        x: result.x,
        y: result.y,
        width: rects.floating.width,
        height: rects.floating.height,
      };

      const overflow = await platformWithDetectOverflow.detectOverflow(
        {
          x: result.x,
          y: result.y,
          initialPlacement: placement,
          placement: result.placement,
          strategy,
          middlewareData: result.middlewareData,
          rects,
          platform: platformWithDetectOverflow,
          elements: {reference: item.reference, floating: item.floating},
        },
        {boundary: EMPTY_BOUNDARY, rootBoundary: clippingRect},
      );

      const protectedHits = protectedRects
        .map((entry) => ({
          id: entry.id,
          area: getIntersectionArea(rect, entry.rect),
        }))
        .filter((entry) => entry.area > 0);

      const candidate: EvaluatedCandidate = {
        index,
        result,
        rect,
        overflow,
        feasible:
          SIDES.every((side) => overflow[side] <= 0) &&
          protectedHits.length === 0,
        overlapArea: placed.reduce(
          (total, entry) => total + getIntersectionArea(rect, entry.rect),
          0,
        ),
        previousDistanceSquared: previousCoords
          ? (result.x - previousCoords.x) ** 2 + (result.y - previousCoords.y) ** 2
          : 0,
        protectedHits,
      };

      if (!best || isBetterCandidate(candidate, best)) {
        best = candidate;
      }
    }

    const chosen = best as EvaluatedCandidate;
    const conflicts: Array<BatchConflict> = [];
    for (const side of SIDES) {
      if (chosen.overflow[side] > 0) {
        conflicts.push({type: 'clipping', side, amount: chosen.overflow[side]});
      }
    }
    for (const hit of chosen.protectedHits) {
      conflicts.push({type: 'protected', id: hit.id, area: hit.area});
    }
    for (const entry of placed) {
      const area = getIntersectionArea(chosen.rect, entry.rect);
      if (area > 0) {
        conflicts.push({type: 'floating', id: entry.id, area});
      }
    }

    results[item.id] = {
      id: item.id,
      ...chosen.result,
      feasible: chosen.feasible,
      overflow: chosen.overflow,
      conflicts,
    };
    placed.push({id: item.id, rect: chosen.rect});
    order.push(item.id);
  }

  return {order, results};
};
