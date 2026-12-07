import {getPaddingObject} from '@floating-ui/utils';
import type {
  Coords,
  ElementRects,
  Padding,
  Placement,
  Rect,
  SideObject,
  Strategy,
} from '@floating-ui/utils';

import {computePosition} from './computePosition';
import type {Middleware, MiddlewareData, Platform} from './types';

/**
 * A single annotation/overlay participating in a batch layout.
 *
 * `reference` and `floating` are the same element/virtual-element pair the
 * ordinary {@link computePosition} API accepts. `placements` is the ordered,
 * allowed placement list: its order is the final tie-break when every other
 * selection criterion is equal.
 */
export interface BatchItem<Reference = unknown, Floating = unknown> {
  /** Stable caller-provided identifier. It is used in diagnostics and the
   * priority tie-break (ascending code-unit order for equal priorities). */
  id: string;
  reference: Reference;
  floating: Floating;
  /** Higher priority items are arranged first. Defaults to `0`. */
  priority?: number | undefined;
  /** Allowed placements, in preference order. */
  placements: Array<Placement>;
  /** Position from the previous round, in the batch coordinate space. */
  previous?: Coords | null | undefined;
  /** Per-item middleware; when omitted the batch-level middleware is used. */
  middleware?: Array<Middleware | null | undefined | false> | undefined;
  /** Extra padding around this item's anchor reference rect when it is used
   * as a protection zone. Defaults to the batch-level `protectionPadding`. */
  protectionPadding?: Padding | undefined;
}

/**
 * Shared options for {@link computeBatchPosition}.
 *
 * All geometry (`clippingRect`, protection rectangles, candidate coordinates)
 * must live in the same coordinate space: the space produced by the supplied
 * `platform.getElementRects` for the batch's items (for the DOM platform with
 * `strategy: 'absolute'`, offset-parent-relative CSS pixels).
 */
export interface ComputeBatchPositionConfig {
  /** Platform used for every candidate computation. */
  platform: Platform;
  /** The common clipping rectangle shared by every item. */
  clippingRect: Rect;
  /** Positioning strategy passed through to `computePosition`. @default 'absolute' */
  strategy?: Strategy | undefined;
  /** Middleware applied to every candidate of every item (unless an item
   * supplies its own). */
  middleware?: Array<Middleware | null | undefined | false> | undefined;
  /** Previous-round positions keyed by stable item id. Per-item `previous`
   * takes precedence. */
  previous?: Record<string, Coords> | Map<string, Coords> | undefined;
  /** Explicit protection rectangles for anchor zones, keyed by item id. When
   * omitted, each anchor's measured reference rect (expanded by
   * `protectionPadding`) is used. */
  protectionRects?: Record<string, Rect> | Map<string, Rect> | undefined;
  /** Padding applied to every measured anchor reference rect to form its
   * protection zone. @default 0 */
  protectionPadding?: Padding | undefined;
  /** Whether an item's own anchor protection is checked against its floating
   * candidate. The batch rule only forbids covering *other* anchors'
   * protection rectangles. @default false */
  includeOwnProtection?: boolean | undefined;
  /** Geometric tolerance in pixels for containment/contact comparisons. */
  tolerance?: number | undefined;
  /** Maximum number of complete assignments evaluated by the exhaustive
   * lexicographic search. Larger batches use the bounded priority greedy
   * pass instead. @default 200000 */
  maxAssignments?: number | undefined;
  /** Whether the full evaluated candidate list is attached to each result.
   * @default true */
  includeCandidates?: boolean | undefined;
}

/** A successfully generated candidate position for one allowed placement. */
export interface BatchCandidate {
  /** Index of the placement in the item's allowed list. */
  listIndex: number;
  /** The placement requested from the allowed list. */
  requestedPlacement: Placement;
  /** The final placement returned by `computePosition` (middleware may have
   * changed it via a reset). */
  placement: Placement;
  x: number;
  y: number;
  /** Floating rectangle in the batch coordinate space. */
  rect: Rect;
  middlewareData: MiddlewareData;
  /** Candidate satisfies both hard constraints (inside the clipping rect and
   * clear of every other anchor protection zone). */
  feasible: boolean;
  insideClipping: boolean;
  /** Signed overflow sides, same convention as `detectOverflow`: positive means
   * the candidate crosses that edge of the clipping rect. */
  clippingOverflow: SideObject;
  /** Area of the candidate outside the clipping rectangle (px²). */
  clippingOverflowArea: number;
  /** Protection zones intersected by this candidate. */
  protectionConflicts: Array<BatchProtectionConflict>;
  /** Sum of intersected protection areas (px²). */
  protectionConflictArea: number;
  /** Squared distance to the item's previous position (0 when none). */
  distanceSquared: number;
  /** Lexicographic hard-violation key `[clippingOverflowArea, protectionConflictArea]`. */
  hardKey: [number, number];
}

/** A placement candidate whose `computePosition` call failed. */
export interface BatchCandidateFailure {
  listIndex: number;
  requestedPlacement: Placement;
  error: string;
}

export interface BatchProtectionConflict {
  kind: 'protection';
  /** The overlay that was evaluated. */
  itemId: string;
  /** The anchor whose protection rectangle was covered. */
  withId: string;
  /** Intersection area in px². */
  area: number;
  protectionRect: Rect;
}

export interface BatchOverlapPair {
  a: string;
  b: string;
  area: number;
}

export interface BatchOverflowReport {
  id: string;
  placement: Placement;
  x: number;
  y: number;
  rect: Rect;
  overflow: SideObject;
  overflowArea: number;
}

/** Explainable conflict entry returned when no fully feasible layout exists. */
export interface BatchConflictEntry {
  kind: 'protection' | 'overlap' | 'error';
  itemId: string;
  /** Counterparty id for protection/overlap conflicts. */
  withId?: string | undefined;
  area?: number | undefined;
  message: string;
}

export type BatchItemStatus =
  | 'placed'
  | 'overflow'
  | 'protection-conflict'
  | 'overflow-and-conflict'
  | 'error';

export interface BatchItemResult {
  id: string;
  priority: number;
  status: BatchItemStatus;
  /** Chosen final placement, or `null` when no candidate could be produced. */
  placement: Placement | null;
  requestedPlacement: Placement | null;
  listIndex: number | null;
  x: number | null;
  y: number | null;
  rect: Rect | null;
  middlewareData: MiddlewareData | null;
  previous: Coords | null;
  distanceSquared: number | null;
  /** Whether the chosen candidate meets every hard constraint. */
  feasible: boolean;
  clippingOverflow: SideObject | null;
  clippingOverflowArea: number;
  protectionConflicts: Array<BatchProtectionConflict>;
  /** Overlap area with the other chosen floating rectangles (px²). */
  overlapArea: number;
  /** Every evaluated candidate, in allowed-list order. */
  candidates: Array<BatchCandidate>;
  candidateFailures: Array<BatchCandidateFailure>;
  error?: string | undefined;
}

/** One chosen assignment, in priority/selection order. */
export interface BatchLayoutAssignment {
  id: string;
  priority: number;
  placement: Placement;
  requestedPlacement: Placement;
  listIndex: number;
  x: number;
  y: number;
  rect: Rect;
}

export type BatchSearchStrategy = 'exhaustive' | 'greedy-fallback';

export interface BatchLayoutResult {
  strategy: Strategy;
  /** Per-item results in the caller's original input order. */
  items: Array<BatchItemResult>;
  /** Per-item results keyed by stable id. */
  byId: Record<string, BatchItemResult>;
  /** Selection order: priority descending, then id ascending. */
  order: Array<string>;
  /** Chosen assignments in `order` sequence. */
  layout: Array<BatchLayoutAssignment>;
  /** True only when every item produced a hard-feasible chosen candidate. */
  feasible: boolean;
  /** Which optimizer path produced the layout. */
  search: BatchSearchStrategy;
  /** Number of complete assignments evaluated (exhaustive path). */
  evaluatedAssignments: number;
  /** Winning lexicographic selection key (diagnostics/stability). */
  selectionKey: Array<number>;
  totalOverlapArea: number;
  /** Sum of squared distances to previous positions, or `null` when no item
   * had a previous position. */
  totalDistanceSquared: number | null;
  /** Explainable clipping overflow reports for the chosen layout. */
  overflow: Array<BatchOverflowReport>;
  /** Unified explainable conflict list (protection zones, float overlaps,
   * computation errors). */
  conflicts: Array<BatchConflictEntry>;
  /** Protection-zone conflicts in the chosen layout. */
  protectionConflicts: Array<BatchProtectionConflict>;
  /** Pairwise floating-overlap report for the chosen layout. */
  overlaps: Array<BatchOverlapPair>;
}

/** Convenience config shape allowing `computeBatchPosition({items, ...})`. */
export type ComputeBatchPositionConfigWithItems = ComputeBatchPositionConfig & {
  items: Array<BatchItem>;
};

const DEFAULT_MAX_ASSIGNMENTS = 200000;
const DEFAULT_TOLERANCE = 1e-6;

function rectRight(rect: Rect): number {
  return rect.x + rect.width;
}

function rectBottom(rect: Rect): number {
  return rect.y + rect.height;
}

function rectArea(rect: Rect): number {
  return rect.width * rect.height;
}

/** Positive-area intersection of two rectangles (zero when merely touching). */
export function batchIntersectionArea(a: Rect, b: Rect): number {
  const overlapWidth = Math.min(rectRight(a), rectRight(b)) - Math.max(a.x, b.x);
  const overlapHeight =
    Math.min(rectBottom(a), rectBottom(b)) - Math.max(a.y, b.y);
  return overlapWidth > 0 && overlapHeight > 0
    ? overlapWidth * overlapHeight
    : 0;
}

function expandRect(rect: Rect, padding: Padding): Rect {
  const p = getPaddingObject(padding);
  return {
    x: rect.x - p.left,
    y: rect.y - p.top,
    width: rect.width + p.left + p.right,
    height: rect.height + p.top + p.bottom,
  };
}

/** Signed overflow sides using detectOverflow's convention. */
function overflowSides(rect: Rect, boundary: Rect): SideObject {
  return {
    top: boundary.y - rect.y,
    bottom: rectBottom(rect) - rectBottom(boundary),
    left: boundary.x - rect.x,
    right: rectRight(rect) - rectRight(boundary),
  };
}

function isInsideRect(rect: Rect, boundary: Rect, eps: number): boolean {
  return (
    rect.x >= boundary.x - eps &&
    rect.y >= boundary.y - eps &&
    rectRight(rect) <= rectRight(boundary) + eps &&
    rectBottom(rect) <= rectBottom(boundary) + eps
  );
}

function squaredDistance(a: Coords, b: Coords): number {
  const dx = a.x - b.x;
  const dy = a.y - b.y;
  return dx * dx + dy * dy;
}

function compareNumbers(a: number, b: number): number {
  return a < b ? -1 : a > b ? 1 : 0;
}

function compareIds(a: string, b: string): number {
  return a < b ? -1 : a > b ? 1 : 0;
}

function compareKey(a: readonly number[], b: readonly number[]): number {
  const length = Math.min(a.length, b.length);
  for (let i = 0; i < length; i++) {
    const result = compareNumbers(a[i], b[i]);
    if (result !== 0) {
      return result;
    }
  }
  return a.length - b.length;
}

function errorMessage(error: unknown): string {
  return error instanceof Error ? error.message : String(error);
}

function lookupRecord<T>(
  record: Record<string, T> | Map<string, T> | undefined,
  id: string,
): T | undefined {
  if (!record) {
    return undefined;
  }
  return record instanceof Map ? record.get(id) : record[id];
}

function normalizePriority(priority: number | undefined): number {
  return typeof priority === 'number' && Number.isFinite(priority) ? priority : 0;
}

interface PreparedItem {
  item: BatchItem;
  inputIndex: number;
  priority: number;
  previous: Coords | null;
  snapshot: ElementRects | null;
  protection: Rect | null;
  measureError: string | null;
  candidates: BatchCandidate[];
  failures: BatchCandidateFailure[];
}

function emptyResult(strategy: Strategy): BatchLayoutResult {
  return {
    strategy,
    items: [],
    byId: {},
    order: [],
    layout: [],
    feasible: true,
    search: 'exhaustive',
    evaluatedAssignments: 0,
    selectionKey: [],
    totalOverlapArea: 0,
    totalDistanceSquared: null,
    overflow: [],
    conflicts: [],
    protectionConflicts: [],
    overlaps: [],
  };
}

/**
 * Computes a coordinated layout for a batch of annotation overlays.
 *
 * Every candidate position is produced by the existing {@link computePosition}
 * pipeline (real platform + middleware); this module only enumerates the
 * allowed placements and applies the batch selection rules:
 *
 * 1. Items are ordered by `priority` descending then `id` ascending; the
 *    lexicographic feasibility profile guarantees high-priority items first
 *    satisfy the clipping rect and avoid other anchors' protection zones.
 * 2. Total floating-vs-floating overlap area is minimized.
 * 3. Total squared distance to the previous round is minimized.
 * 4. The allowed placement list order breaks remaining ties.
 *
 * Failures are isolated per candidate/item: a throwing or reset-looping
 * middleware (resets are capped inside `computePosition`) can never abort the
 * whole batch. When no hard-feasible candidate exists, the best-effort choice
 * is returned together with explainable `overflow` and `conflicts` lists.
 */
export async function computeBatchPosition(
  items: Array<BatchItem>,
  config: ComputeBatchPositionConfig,
): Promise<BatchLayoutResult>;
export async function computeBatchPosition(
  config: ComputeBatchPositionConfigWithItems,
): Promise<BatchLayoutResult>;
export async function computeBatchPosition(
  itemsOrConfig: Array<BatchItem> | ComputeBatchPositionConfigWithItems,
  maybeConfig?: ComputeBatchPositionConfig,
): Promise<BatchLayoutResult> {
  const isArrayInput = Array.isArray(itemsOrConfig);
  const items = isArrayInput ? itemsOrConfig : itemsOrConfig.items;
  const config = isArrayInput
    ? (maybeConfig as ComputeBatchPositionConfig)
    : (itemsOrConfig as ComputeBatchPositionConfigWithItems);

  if (!config || !config.platform) {
    throw new Error('computeBatchPosition: a `platform` is required');
  }
  if (!config.clippingRect) {
    throw new Error('computeBatchPosition: a shared `clippingRect` is required');
  }
  if (!Array.isArray(items) || items.length === 0) {
    return emptyResult(config.strategy ?? 'absolute');
  }

  const strategy = config.strategy ?? 'absolute';
  const eps = config.tolerance ?? DEFAULT_TOLERANCE;
  const maxAssignments = config.maxAssignments ?? DEFAULT_MAX_ASSIGNMENTS;
  const includeCandidates = config.includeCandidates ?? true;
  const clippingRect = config.clippingRect;

  const seenIds = new Set<string>();
  for (const item of items) {
    if (!item || typeof item.id !== 'string' || item.id.length === 0) {
      throw new Error('computeBatchPosition: every item needs a stable string `id`');
    }
    if (seenIds.has(item.id)) {
      throw new Error(`computeBatchPosition: duplicate item id "${item.id}"`);
    }
    seenIds.add(item.id);
    if (!Array.isArray(item.placements) || item.placements.length === 0) {
      throw new Error(
        `computeBatchPosition: item "${item.id}" needs a non-empty \`placements\` list`,
      );
    }
  }

  // ---- Preparation + single rect read per item -----------------------------
  // The platform's getElementRects runs exactly once per item for the whole
  // update; all placement candidates for that item reuse the snapshot via a
  // snapshot platform (including reset-driven re-reads).
  const prepared: PreparedItem[] = items.map((item, inputIndex) => ({
    item,
    inputIndex,
    priority: normalizePriority(item.priority),
    previous:
      item.previous ?? lookupRecord(config.previous, item.id) ?? null,
    snapshot: null,
    protection: null,
    measureError: null,
    candidates: [],
    failures: [],
  }));

  const selectionOrder = [...prepared].sort((a, b) => {
    return compareNumbers(b.priority, a.priority) || compareIds(a.item.id, b.item.id);
  });

  for (const entry of selectionOrder) {
    const {item} = entry;
    try {
      entry.snapshot = await config.platform.getElementRects({
        reference: item.reference,
        floating: item.floating,
        strategy,
      });
    } catch (error) {
      entry.measureError = errorMessage(error);
      continue;
    }

    const explicitProtection = lookupRecord(config.protectionRects, item.id);
    if (explicitProtection) {
      entry.protection = explicitProtection;
    } else {
      const padding =
        item.protectionPadding ?? config.protectionPadding ?? 0;
      entry.protection = expandRect(entry.snapshot.reference, padding);
    }
  }

  const protectionById = new Map<string, Rect>();
  for (const entry of prepared) {
    if (entry.protection) {
      protectionById.set(entry.item.id, entry.protection);
    }
  }

  // ---- Candidate generation through the real computePosition pipeline -----
  for (const entry of selectionOrder) {
    const {item, snapshot} = entry;
    if (!snapshot) {
      continue;
    }

    const snapshotPlatform: Platform = {
      ...config.platform,
      getElementRects: async () => snapshot,
    };
    const middleware = item.middleware ?? config.middleware ?? [];

    for (let listIndex = 0; listIndex < item.placements.length; listIndex++) {
      const requestedPlacement = item.placements[listIndex];
      try {
        const position = await computePosition(item.reference, item.floating, {
          placement: requestedPlacement,
          strategy,
          middleware,
          platform: snapshotPlatform,
        });

        const rect: Rect = {
          x: position.x,
          y: position.y,
          width: snapshot.floating.width,
          height: snapshot.floating.height,
        };

        const clippingOverflow = overflowSides(rect, clippingRect);
        const clippingOverflowArea = Math.max(
          0,
          rectArea(rect) - batchIntersectionArea(rect, clippingRect),
        );
        const insideClipping = isInsideRect(rect, clippingRect, eps);

        const protectionConflicts: Array<BatchProtectionConflict> = [];
        let protectionConflictArea = 0;
        for (const [withId, protectionRect] of protectionById) {
          if (withId === item.id && !config.includeOwnProtection) {
            continue;
          }
          const area = batchIntersectionArea(rect, protectionRect);
          if (area > eps) {
            protectionConflicts.push({
              kind: 'protection',
              itemId: item.id,
              withId,
              area,
              protectionRect,
            });
            protectionConflictArea += area;
          }
        }

        const distanceSquared = entry.previous
          ? squaredDistance(rect, entry.previous)
          : 0;

        entry.candidates.push({
          listIndex,
          requestedPlacement,
          placement: position.placement,
          x: position.x,
          y: position.y,
          rect,
          middlewareData: position.middlewareData,
          feasible:
            insideClipping && protectionConflicts.length === 0,
          insideClipping,
          clippingOverflow,
          clippingOverflowArea,
          protectionConflicts,
          protectionConflictArea,
          distanceSquared,
          hardKey: [clippingOverflowArea, protectionConflictArea],
        });
      } catch (error) {
        // One pathological middleware/placement must not starve the batch.
        entry.failures.push({
          listIndex,
          requestedPlacement,
          error: errorMessage(error),
        });
      }
    }
  }

  // ---- Selection ----------------------------------------------------------
  const assignable = selectionOrder.filter((entry) => entry.candidates.length > 0);
  const candidateCountProduct = assignable.reduce(
    (product, entry) => product * entry.candidates.length,
    1,
  );

  const chosenCandidateIndex = new Map<string, number>();
  let search: BatchSearchStrategy;
  let evaluatedAssignments = 0;
  let winningKey: number[] = [];

  if (candidateCountProduct <= maxAssignments) {
    search = 'exhaustive';
    const best: {choice: number[] | null; key: number[] | null} = {
      choice: null,
      key: null,
    };
    const choice: number[] = new Array(assignable.length).fill(0);
    const profileParts: number[] = [];
    const listParts: number[] = [];

    const dfs = (depth: number, overlapAccumulator: number, distanceAccumulator: number) => {
      if (depth === assignable.length) {
        evaluatedAssignments++;
        const key = [
          ...profileParts,
          overlapAccumulator,
          distanceAccumulator,
          ...listParts,
        ];
        if (best.key === null || compareKey(key, best.key) < 0) {
          best.key = key;
          best.choice = choice.slice();
        }
        return;
      }

      const entry = assignable[depth];
      for (let candidateIndex = 0; candidateIndex < entry.candidates.length; candidateIndex++) {
        const candidate = entry.candidates[candidateIndex];
        choice[depth] = candidateIndex;

        let addedOverlap = 0;
        for (let previousDepth = 0; previousDepth < depth; previousDepth++) {
          const previousEntry = assignable[previousDepth];
          const previousCandidate =
            previousEntry.candidates[choice[previousDepth]];
          addedOverlap += batchIntersectionArea(candidate.rect, previousCandidate.rect);
        }

        profileParts.push(candidate.hardKey[0], candidate.hardKey[1]);
        listParts.push(candidate.listIndex);
        dfs(
          depth + 1,
          overlapAccumulator + addedOverlap,
          distanceAccumulator + candidate.distanceSquared,
        );
        listParts.pop();
        profileParts.pop();
        profileParts.pop();
      }
    };

    dfs(0, 0, 0);

    winningKey = best.key ?? [];
    best.choice?.forEach((candidateIndex, depth) => {
      chosenCandidateIndex.set(assignable[depth].item.id, candidateIndex);
    });
  } else {
    // Bounded priority greedy pass: each item in priority order takes the
    // candidate with the same lexicographic cascade against already placed
    // overlays. Work is O(sum candidates * items) and always terminates.
    search = 'greedy-fallback';
    const placedRects: Array<{id: string; rect: Rect}> = [];
    let overlapTotal = 0;
    let distanceTotal = 0;
    const profileParts: number[] = [];
    const listParts: number[] = [];

    for (const entry of assignable) {
      let bestIndex = 0;
      let bestCandidateKey: number[] | null = null;
      entry.candidates.forEach((candidate, candidateIndex) => {
        let overlapWithPlaced = 0;
        for (const placed of placedRects) {
          overlapWithPlaced += batchIntersectionArea(candidate.rect, placed.rect);
        }
        const candidateKey = [
          candidate.hardKey[0],
          candidate.hardKey[1],
          overlapWithPlaced,
          candidate.distanceSquared,
          candidate.listIndex,
        ];
        if (bestCandidateKey === null || compareKey(candidateKey, bestCandidateKey) < 0) {
          bestCandidateKey = candidateKey;
          bestIndex = candidateIndex;
        }
      });

      const winner = entry.candidates[bestIndex];
      chosenCandidateIndex.set(entry.item.id, bestIndex);
      for (const placed of placedRects) {
        overlapTotal += batchIntersectionArea(winner.rect, placed.rect);
      }
      distanceTotal += winner.distanceSquared;
      profileParts.push(winner.hardKey[0], winner.hardKey[1]);
      listParts.push(winner.listIndex);
      placedRects.push({id: entry.item.id, rect: winner.rect});
    }

    evaluatedAssignments = assignable.length;
    winningKey = [...profileParts, overlapTotal, distanceTotal, ...listParts];
  }

  // ---- Assemble the chosen complete layout --------------------------------
  const winnerById = new Map<string, BatchCandidate>();
  for (const entry of assignable) {
    const index = chosenCandidateIndex.get(entry.item.id) ?? 0;
    winnerById.set(entry.item.id, entry.candidates[index]);
  }

  const chosenRectById = new Map<string, Rect>();
  for (const entry of assignable) {
    const winner = winnerById.get(entry.item.id);
    if (winner) {
      chosenRectById.set(entry.item.id, winner.rect);
    }
  }

  const overlaps: Array<BatchOverlapPair> = [];
  let totalOverlapArea = 0;
  for (let i = 0; i < assignable.length; i++) {
    const a = assignable[i].item.id;
    const rectA = chosenRectById.get(a);
    if (!rectA) {
      continue;
    }
    for (let j = i + 1; j < assignable.length; j++) {
      const b = assignable[j].item.id;
      const rectB = chosenRectById.get(b);
      if (!rectB) {
        continue;
      }
      const area = batchIntersectionArea(rectA, rectB);
      if (area > eps) {
        overlaps.push({a, b, area});
        totalOverlapArea += area;
      }
    }
  }

  const hasPrevious = prepared.some((entry) => entry.previous !== null);
  let totalDistanceSquared: number | null = 0;
  for (const entry of assignable) {
    totalDistanceSquared += winnerById.get(entry.item.id)?.distanceSquared ?? 0;
  }
  if (!hasPrevious) {
    totalDistanceSquared = null;
  }

  const overflow: Array<BatchOverflowReport> = [];
  const protectionConflicts: Array<BatchProtectionConflict> = [];
  const conflicts: Array<BatchConflictEntry> = [];
  const layout: Array<BatchLayoutAssignment> = [];

  for (const entry of selectionOrder) {
    const winner = winnerById.get(entry.item.id);
    if (!winner) {
      if (entry.measureError) {
        conflicts.push({
          kind: 'error',
          itemId: entry.item.id,
          message: `rect measurement failed for "${entry.item.id}": ${entry.measureError}`,
        });
      } else if (entry.candidates.length === 0) {
        const reason = entry.failures[0]
          ? `all ${entry.failures.length} candidate computation(s) failed: ${entry.failures[0].error}`
          : 'no allowed placements produced a candidate';
        conflicts.push({
          kind: 'error',
          itemId: entry.item.id,
          message: `item "${entry.item.id}" has no usable candidate: ${reason}`,
        });
      }
      continue;
    }

    layout.push({
      id: entry.item.id,
      priority: entry.priority,
      placement: winner.placement,
      requestedPlacement: winner.requestedPlacement,
      listIndex: winner.listIndex,
      x: winner.x,
      y: winner.y,
      rect: winner.rect,
    });

    if (winner.clippingOverflowArea > eps) {
      overflow.push({
        id: entry.item.id,
        placement: winner.placement,
        x: winner.x,
        y: winner.y,
        rect: winner.rect,
        overflow: winner.clippingOverflow,
        overflowArea: winner.clippingOverflowArea,
      });
    }

    for (const conflict of winner.protectionConflicts) {
      protectionConflicts.push(conflict);
      conflicts.push({
        kind: 'protection',
        itemId: conflict.itemId,
        withId: conflict.withId,
        area: conflict.area,
        message: `overlay "${conflict.itemId}" covers the protection rectangle of anchor "${conflict.withId}" (${conflict.area.toFixed(3)} px²)`,
      });
    }
  }

  for (const pair of overlaps) {
    conflicts.push({
      kind: 'overlap',
      itemId: pair.a,
      withId: pair.b,
      area: pair.area,
      message: `overlays "${pair.a}" and "${pair.b}" overlap by ${pair.area.toFixed(3)} px²`,
    });
  }

  const overlapAreaById = new Map<string, number>();
  for (const pair of overlaps) {
    overlapAreaById.set(pair.a, (overlapAreaById.get(pair.a) ?? 0) + pair.area);
    overlapAreaById.set(pair.b, (overlapAreaById.get(pair.b) ?? 0) + pair.area);
  }

  const itemsResult: Array<BatchItemResult> = prepared.map((entry) => {
    const winner = winnerById.get(entry.item.id) ?? null;
    let status: BatchItemStatus;
    let error: string | undefined;

    if (entry.measureError) {
      status = 'error';
      error = entry.measureError;
    } else if (!winner) {
      status = 'error';
      error =
        entry.failures[0]?.error ?? 'no candidate could be computed for any placement';
    } else if (winner.feasible) {
      status = 'placed';
    } else if (
      winner.clippingOverflowArea > eps &&
      winner.protectionConflicts.length > 0
    ) {
      status = 'overflow-and-conflict';
    } else if (winner.clippingOverflowArea > eps) {
      status = 'overflow';
    } else {
      status = 'protection-conflict';
    }

    return {
      id: entry.item.id,
      priority: entry.priority,
      status,
      placement: winner ? winner.placement : null,
      requestedPlacement: winner ? winner.requestedPlacement : null,
      listIndex: winner ? winner.listIndex : null,
      x: winner ? winner.x : null,
      y: winner ? winner.y : null,
      rect: winner ? winner.rect : null,
      middlewareData: winner ? winner.middlewareData : null,
      previous: entry.previous,
      distanceSquared: winner ? winner.distanceSquared : null,
      feasible: winner?.feasible ?? false,
      clippingOverflow: winner ? winner.clippingOverflow : null,
      clippingOverflowArea: winner ? winner.clippingOverflowArea : 0,
      protectionConflicts: winner ? winner.protectionConflicts : [],
      overlapArea: overlapAreaById.get(entry.item.id) ?? 0,
      candidates: includeCandidates ? entry.candidates : [],
      candidateFailures: entry.failures,
      ...(error ? {error} : {}),
    };
  });

  const byId: Record<string, BatchItemResult> = {};
  for (const result of itemsResult) {
    byId[result.id] = result;
  }

  const feasible = itemsResult.every((result) => result.status === 'placed');

  return {
    strategy,
    items: itemsResult,
    byId,
    order: selectionOrder.map((entry) => entry.item.id),
    layout,
    feasible,
    search,
    evaluatedAssignments,
    selectionKey: winningKey,
    totalOverlapArea,
    totalDistanceSquared,
    overflow,
    conflicts,
    protectionConflicts,
    overlaps,
  };
}

/** Alias reflecting the "batch compute" naming used across the ecosystem. */
export const batchComputePosition = computeBatchPosition;
/** Plural alias for callers that think of a batch as a collection of positions. */
export const computeBatchPositions = computeBatchPosition;
