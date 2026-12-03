import {
  type BatchItem,
  type ComputeBatchPositionConfig,
  type ComputeBatchPositionReturn,
  computeBatchPosition as computeBatchPositionCore,
} from '@floating-ui/core';

import {platform} from './platform';
import type {Platform, ReferenceElement} from './types';

export type ComputeBatchPositionConfigDOM = Omit<
  ComputeBatchPositionConfig,
  'platform'
> & {
  /**
   * Custom or extended platform object.
   */
  platform?: Platform | undefined;
};

export interface ComputeBatchPositionReturnDOM
  extends ComputeBatchPositionReturn {
  /**
   * Writes the computed positions to every floating element's style in a
   * single pass. Computing and applying are deliberately separate: the batch
   * pass reads each element's rects only once and performs no DOM mutations,
   * so callers can decide when (or whether) to commit the writes.
   */
  apply: () => void;
}

/**
 * Computes the positions of a group of floating elements that share one
 * clipping rect, reading each element's rects only once per update and
 * leaving all DOM writes to the returned `apply` function.
 */
export const computeBatchPosition = async (
  items: Array<BatchItem>,
  options: ComputeBatchPositionConfigDOM,
): Promise<ComputeBatchPositionReturnDOM> => {
  // Same per-call ancestor cache as the single-element `computePosition`,
  // shared by every item in the batch.
  const cache = new Map<ReferenceElement, Array<Element>>();
  const platformWithCache: Platform & {_c: typeof cache} = {
    ...platform,
    ...options.platform,
    _c: cache,
  };
  const result = await computeBatchPositionCore(items, {
    ...options,
    platform: platformWithCache,
  });

  return {
    ...result,
    apply() {
      for (const item of items) {
        const itemResult = result.results[item.id];
        if (!itemResult) {
          continue;
        }
        Object.assign((item.floating as HTMLElement).style, {
          position: itemResult.strategy,
          left: `${itemResult.x}px`,
          top: `${itemResult.y}px`,
        });
      }
    },
  };
};
