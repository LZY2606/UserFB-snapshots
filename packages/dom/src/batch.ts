import {computeBatchPosition as computeBatchPositionCore} from '@floating-ui/core';
import type {
  BatchItem,
  BatchLayoutResult,
  ComputeBatchPositionConfig,
} from '@floating-ui/core';

import {platform} from './platform';
import type {FloatingElement, Platform, ReferenceElement} from './types';

/**
 * A batch item backed by real DOM elements.
 */
export type DomBatchItem = BatchItem<ReferenceElement, FloatingElement>;

/**
 * Options for the DOM batch entry. The DOM `platform` is used by default and
 * shares the same clipping-ancestor cache lifecycle as the single-item
 * {@link computePosition} export.
 */
export type ComputeDomBatchPositionConfig = Omit<
  ComputeBatchPositionConfig,
  'platform'
> & {
  platform?: Platform | undefined;
};

/**
 * Computes a coordinated batch layout against the real DOM platform.
 *
 * Rectangles are measured once per item for the whole update (the core batch
 * engine snapshots `platform.getElementRects` and reuses it for every placement
 * candidate), and every candidate still runs through the standard
 * `computePosition` + middleware pipeline. This function only computes; use
 * {@link applyBatchLayout} to write the resulting styles in a single pass.
 */
export async function computeBatchPosition(
  items: Array<DomBatchItem>,
  config: ComputeDomBatchPositionConfig,
): Promise<BatchLayoutResult> {
  // Same cache as the single-item DOM computePosition: expensive
  // getClippingElementAncestors traversals are reused across resets and
  // candidates within this batch call.
  const cache = new Map<ReferenceElement, Array<Element>>();
  const platformWithCache: Platform & {_c: typeof cache} = {
    ...platform,
    ...config.platform,
    _c: cache,
  };

  return computeBatchPositionCore(items, {
    ...config,
    platform: platformWithCache,
  });
}

/** Aliases matching the core batch naming variants. */
export const batchComputePosition = computeBatchPosition;
export const computeBatchPositions = computeBatchPosition;
export const computePositions = computeBatchPosition;

export interface ApplyBatchLayoutOptions {
  /** Write `position` alongside `left`/`top`. @default true */
  setPosition?: boolean | undefined;
  /** Round pixel coordinates before writing. @default false */
  round?: boolean | undefined;
  /** Observer invoked after each item's styles are written (no reads happen
   * during the apply phase). */
  onApply?:
    | ((item: DomBatchItem, result: BatchLayoutResult['items'][number]) => void)
    | undefined;
}

export interface AppliedBatchPosition {
  id: string;
  x: number;
  y: number;
}

/**
 * Applies a computed {@link BatchLayoutResult} to the batch's floating
 * elements in one synchronous write pass.
 *
 * This phase performs no rectangle reads: all measurement happened during
 * computation, so the style writes cannot interleave with layout reads and
 * each element receives its final `position`/`left`/`top` uniformly.
 */
export function applyBatchLayout(
  items: Array<DomBatchItem>,
  result: BatchLayoutResult,
  options: ApplyBatchLayoutOptions = {},
): Array<AppliedBatchPosition> {
  const byId = new Map<string, DomBatchItem>(items.map((item) => [item.id, item]));
  const written: Array<AppliedBatchPosition> = [];
  const setPosition = options.setPosition ?? true;
  const round = options.round ?? false;

  // Iterate the caller's input order so writes are deterministic independent
  // of the priority/selection ordering.
  for (const itemResult of result.items) {
    const item = byId.get(itemResult.id);
    if (!item || !item.floating || itemResult.x == null || itemResult.y == null) {
      continue;
    }

    const floating = item.floating as HTMLElement;
    const x = round ? Math.round(itemResult.x) : itemResult.x;
    const y = round ? Math.round(itemResult.y) : itemResult.y;

    if (setPosition) {
      floating.style.position = result.strategy;
    }
    floating.style.left = `${x}px`;
    floating.style.top = `${y}px`;

    written.push({id: itemResult.id, x: itemResult.x, y: itemResult.y});
    options.onApply?.(item, itemResult);
  }

  return written;
}

/**
 * Convenience composition of {@link computeBatchPosition} followed by
 * {@link applyBatchLayout}. Callers that need to inspect or transform the
 * layout between measurement and writes should call the two phases separately.
 */
export async function updateBatchLayout(
  items: Array<DomBatchItem>,
  config: ComputeDomBatchPositionConfig,
  applyOptions: ApplyBatchLayoutOptions = {},
): Promise<BatchLayoutResult> {
  const result = await computeBatchPosition(items, config);
  applyBatchLayout(items, result, applyOptions);
  return result;
}
