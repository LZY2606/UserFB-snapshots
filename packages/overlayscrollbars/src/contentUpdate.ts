import type { XY } from './support';
import type { DeepReadonly } from './typings';
import type { SetupsUpdateInfo } from './setups';
import type { StructureSetupElementsObj } from './setups/structureSetup/structureSetup.elements';
import type { StructureSetupState } from './setups/structureSetup';
import {
  addEventListener,
  each,
  from,
  getBoundingClientRect,
  getElementScroll,
  getScrollCoordinatesPercent,
  getScrollCoordinatesPosition,
  mathAbs,
  noop,
  push,
  runEachAndClear,
  scrollElementTo,
} from './support';
import { classNameScrollbar, classNameSizeObserver, classNameTrinsicObserver } from './classnames';

/**
 * The scroll axis which is anchored.
 */
export type ContentUpdateAxis = keyof XY<number>;

const CONTENT_UPDATE_AXES: ContentUpdateAxis[] = ['y', 'x'];

/**
 * The maximum distance in pixels between the current scroll position and the
 * scroll end which is still considered "pinned to the end" (e.g. bottom / right).
 */
const END_PIN_TOLERANCE_PX = 2;

/**
 * The maximum distance in pixels between two scroll positions which are
 * considered to be the same position. Used to ignore scroll events caused by
 * the instance itself (or by the coordinate measurement probes).
 */
const SCROLL_POSITION_TOLERANCE_PX = 1.5;

/**
 * A relative position difference smaller than this value in pixels is treated
 * as "already restored" and no scroll correction is performed.
 */
const ANCHOR_POSITION_EPSILON_PX = 0.5;

/**
 * Elements with a bounding box smaller than this are not considered anchors.
 */
const MIN_ANCHOR_SIZE_PX = 1;

/**
 * Keyboard keys which represent an active user initiated scroll.
 */
const SCROLL_NAVIGATION_KEYS = new Set([
  'ArrowUp',
  'ArrowDown',
  'ArrowLeft',
  'ArrowRight',
  'PageUp',
  'PageDown',
  'Home',
  'End',
  ' ',
  'Spacebar',
]);

/**
 * Selector matching all elements which are created by OverlayScrollbars itself
 * and must never be used as content anchors.
 */
const OS_INTERNAL_ELEMENT_SELECTOR = [
  `.${classNameScrollbar}`,
  `.${classNameSizeObserver}`,
  `.${classNameTrinsicObserver}`,
].join(',');

/**
 * A recorded candidate anchor node together with its visual position relative
 * to the viewport at the beginning of the content update transaction.
 */
interface AnchorCandidate {
  el: Element;
  rel: XY<number>;
}

type AxisRestoreMode = 'end' | 'anchor' | 'ratio' | 'none';

interface AxisContentUpdate {
  /** How the axis should be restored when the outermost transaction commits. */
  mode: AxisRestoreMode;
  /** The original scroll percent (0..1) used as the final fallback. */
  ratio: number;
  /** All old content nodes in document order which may serve as anchors. */
  candidates: AnchorCandidate[];
  /** The index of the first visible candidate in `candidates`. */
  primaryIndex: number;
}

interface ContentUpdateTransaction {
  axes: Record<ContentUpdateAxis, AxisContentUpdate>;
  /** Whether the user actively scrolled while the transaction was open. */
  userInterrupted: boolean;
  /** The scroll position the detector currently expects. */
  expectedScroll: XY<number>;
  /** Removes all listeners which observe user interaction during the transaction. */
  removeListeners: () => void;
  /** Restores the previous `overflow-anchor` inline style of the scroll element. */
  restoreOverflowAnchor: () => void;
}

/**
 * The public controller of the explicit content update anchoring feature.
 */
export interface ContentUpdateController {
  /**
   * Begins a content update transaction. The first visible stable content
   * anchor (and its position relative to the viewport) as well as the current
   * scroll behavior (anchor / pinned to the end / ratio fallback) is recorded.
   * Calls can be nested; only the outermost call captures state and the
   * matching outermost `endContentUpdate` commits the restoration.
   */
  beginContentUpdate(): void;
  /**
   * Ends a content update transaction and commits the anchoring: the existing
   * observer / update flow is flushed, the recorded anchor is restored to its
   * visual position and the custom scrollbars are refreshed.
   * If the user actively scrolled during the transaction no automatic
   * restoration is performed.
   */
  endContentUpdate(): void;
  /** Removes all internal listeners and state. */
  destroy(): void;
}

export interface CreateContentUpdateControllerDeps {
  readonly _structureElements: DeepReadonly<StructureSetupElementsObj>;
  readonly _getStructureState: () => DeepReadonly<StructureSetupState>;
  /** Runs the shared setups update flow (observers -> structure -> scrollbars). */
  readonly _update: (updateInfo: DeepReadonly<SetupsUpdateInfo>) => boolean;
  /** Refreshes the custom scrollbar handle offsets / positions. */
  readonly _refreshScrollbars: () => void;
  /** Returns the live custom scrollbar root elements (for interaction detection). */
  readonly _getScrollbarElements: () => Array<HTMLElement | false | null | undefined>;
  /** Whether the owning instance is already destroyed. */
  readonly _isDestroyed: () => boolean;
}

/**
 * Returns the position of `el` along the given axis relative to the viewport
 * border box. The value is direction agnostic and therefore works for both
 * LTR and RTL scroll directions.
 */
const getAxisRelativePosition = (
  el: Element,
  viewport: HTMLElement,
  axis: ContentUpdateAxis
): number => {
  const elRect = getBoundingClientRect(el as HTMLElement);
  const viewportRect = getBoundingClientRect(viewport);
  return axis === 'x' ? elRect.left - viewportRect.left : elRect.top - viewportRect.top;
};

/**
 * Whether the passed rectangle intersects the viewport rectangle on both axes.
 */
const rectIntersectsViewport = (rect: DOMRect, viewportRect: DOMRect): boolean =>
  rect.width >= MIN_ANCHOR_SIZE_PX &&
  rect.height >= MIN_ANCHOR_SIZE_PX &&
  rect.bottom > viewportRect.top &&
  rect.top < viewportRect.bottom &&
  rect.right > viewportRect.left &&
  rect.left < viewportRect.right;

/**
 * Picks the first candidate which is still connected to the document, starting
 * at the primary anchor and following the recorded document order chain.
 * @param candidates The recorded old anchor nodes.
 * @param primaryIndex The index of the first visible anchor.
 * @returns The first surviving candidate or `undefined` if all old nodes were removed.
 */
export const pickSurvivingAnchor = (
  candidates: readonly AnchorCandidate[],
  primaryIndex: number
): AnchorCandidate | undefined => {
  for (let i = Math.max(0, primaryIndex); i < candidates.length; i += 1) {
    if (candidates[i].el.isConnected) {
      return candidates[i];
    }
  }
  return undefined;
};

/**
 * Computes the absolute scroll property value (`scrollLeft` / `scrollTop`)
 * which makes `anchorEl` visually return to `targetRelativePosition`.
 *
 * The relationship between the scroll property and the relative rectangle
 * position can differ between browsers for RTL horizontal scrolling (negative,
 * reverse or default `scrollLeft` conventions). A one pixel probe calibrates the
 * actual coefficient so the same visible-position rule works everywhere.
 * @returns The new scroll property value or `undefined` when no adjustment is needed.
 */
const computeAnchorScrollTarget = (
  scrollElement: HTMLElement,
  viewport: HTMLElement,
  axis: ContentUpdateAxis,
  anchorEl: Element,
  targetRelativePosition: number
): number | undefined => {
  const scrollProperty = axis === 'x' ? 'scrollLeft' : 'scrollTop';
  const baseScroll = scrollElement[scrollProperty];
  const relativeNow = getAxisRelativePosition(anchorEl, viewport, axis);
  const correction = relativeNow - targetRelativePosition;

  if (mathAbs(correction) <= ANCHOR_POSITION_EPSILON_PX) {
    return undefined;
  }

  // Calibrate the signed coefficient between the scroll property and the
  // visual relative position with a synchronous one pixel probe.
  let coefficient = 0;
  const probeScrollDelta = 1;
  const relativeBeforeProbe = getAxisRelativePosition(anchorEl, viewport, axis);
  scrollElement[scrollProperty] = baseScroll + probeScrollDelta;
  const probeScroll = scrollElement[scrollProperty];
  const relativeAfterProbe = getAxisRelativePosition(anchorEl, viewport, axis);
  const actualScrollDelta = probeScroll - baseScroll;

  if (actualScrollDelta !== 0) {
    coefficient = (relativeAfterProbe - relativeBeforeProbe) / actualScrollDelta;
  }

  // Restore the probe position immediately; the probe never reaches paint.
  scrollElement[scrollProperty] = baseScroll;
  const relativeRestored = getAxisRelativePosition(anchorEl, viewport, axis);

  if (!Number.isFinite(coefficient) || mathAbs(coefficient) < 1e-6) {
    // No measurable layout feedback (e.g. a non-layout test environment):
    // fall back to the standard `scrolling moves content opposite` convention.
    coefficient = -1;
  }

  const scrollDelta = (targetRelativePosition - relativeRestored) / coefficient;
  return baseScroll + scrollDelta;
};

/**
 * Creates the controller which provides explicit, transaction based scroll
 * anchoring for long content panels.
 * @param deps The setup dependencies.
 */
export const createContentUpdateController = (
  deps: CreateContentUpdateControllerDeps
): ContentUpdateController => {
  const {
    _structureElements: structureElements,
    _getStructureState,
    _update,
    _refreshScrollbars,
    _getScrollbarElements,
    _isDestroyed,
  } = deps;
  const {
    _viewport: viewportElement,
    _scrollOffsetElement: scrollElement,
    _scrollEventElement: scrollEventElement,
    _documentElm: documentElement,
    _host: hostElement,
    _content: contentElement,
    _removeScrollObscuringStyles: removeScrollObscuringStyles,
  } = structureElements;
  // The element which holds the panel content. When no dedicated content
  // element was generated the viewport itself is the content slot.
  const contentRoot = contentElement || viewportElement;

  let depth = 0;
  let transaction: ContentUpdateTransaction | null = null;
  let destroyed = false;

  const scrollPositionsAreClose = (a: XY<number>, b: XY<number>): boolean =>
    mathAbs(a.x - b.x) <= SCROLL_POSITION_TOLERANCE_PX &&
    mathAbs(a.y - b.y) <= SCROLL_POSITION_TOLERANCE_PX;

  /**
   * Collects all rendered old content nodes in document order and finds the
   * first one which is currently visible inside the viewport.
   */
  const collectAnchorCandidates = (): {
    candidates: AnchorCandidate[];
    primaryIndex: number;
  } => {
    const viewportRect = getBoundingClientRect(viewportElement);
    const elements = from(contentRoot.querySelectorAll<Element>('*'));
    const candidates: AnchorCandidate[] = [];
    let primaryIndex = -1;

    each(elements, (el) => {
      if (el.closest && el.closest(OS_INTERNAL_ELEMENT_SELECTOR)) {
        return;
      }
      const rect = getBoundingClientRect(el as HTMLElement);
      if (rect.width < MIN_ANCHOR_SIZE_PX || rect.height < MIN_ANCHOR_SIZE_PX) {
        return;
      }

      const candidateIndex = candidates.length;
      candidates.push({
        el,
        rel: {
          x: rect.left - viewportRect.left,
          y: rect.top - viewportRect.top,
        },
      });

      if (primaryIndex === -1 && rectIntersectsViewport(rect, viewportRect)) {
        primaryIndex = candidateIndex;
      }
    });

    if (primaryIndex === -1 && candidates.length > 0) {
      primaryIndex = 0;
    }

    return { candidates, primaryIndex };
  };

  const markUserInterrupted = (): void => {
    if (transaction) {
      transaction.userInterrupted = true;
    }
  };

  /**
   * Scroll events during an open transaction are either caused by the user
   * or by the instance itself (measurement probes / internal scroll restore).
   * A position which differs from the expected one is treated as an active
   * user scroll and aborts the automatic restoration at commit.
   */
  const handleScrollEvent = (): void => {
    const currentScroll = getElementScroll(scrollElement);
    if (!transaction) {
      return;
    }
    if (scrollPositionsAreClose(currentScroll, transaction.expectedScroll)) {
      transaction.expectedScroll = currentScroll;
      return;
    }
    transaction.userInterrupted = true;
    transaction.expectedScroll = currentScroll;
  };

  const handleNavigationKeyDown = (event: KeyboardEvent): void => {
    if (SCROLL_NAVIGATION_KEYS.has(event.key)) {
      markUserInterrupted();
    }
  };

  /**
   * Attaches all interaction detectors for one transaction and returns a
   * function which removes them again.
   */
  const attachTransactionListeners = (): (() => void) => {
    const cleanupFns: Array<(() => void) | false | null | undefined> = [];

    push(
      cleanupFns,
      addEventListener(scrollElement, 'scroll', handleScrollEvent, {
        _capture: true,
        _passive: true,
      })
    );
    if (scrollEventElement && scrollEventElement !== scrollElement) {
      push(
        cleanupFns,
        addEventListener(scrollEventElement, 'scroll', handleScrollEvent, {
          _capture: true,
          _passive: true,
        })
      );
    }

    // Wheel / touch input over the viewport or the host (covers the custom
    // scrollbar area as well since scrollbars are children of the host).
    push(
      cleanupFns,
      addEventListener(scrollElement, 'wheel touchmove', markUserInterrupted, {
        _capture: true,
        _passive: true,
      })
    );
    push(
      cleanupFns,
      addEventListener(hostElement, 'wheel touchmove', markUserInterrupted, {
        _capture: true,
        _passive: true,
      })
    );

    // Keyboard scrolling works even when the focus is not inside the viewport.
    push(
      cleanupFns,
      addEventListener(documentElement, 'keydown', handleNavigationKeyDown, {
        _capture: true,
        _passive: true,
      })
    );

    // Interactions with the custom scrollbar (drag / click) are user scrolls.
    each(_getScrollbarElements(), (scrollbarElement) => {
      if (scrollbarElement) {
        push(
          cleanupFns,
          addEventListener(scrollbarElement, 'pointerdown', markUserInterrupted, {
            _capture: true,
            _passive: true,
          })
        );
      }
    });

    return () => runEachAndClear(cleanupFns);
  };

  /**
   * Disables the browsers native scroll anchoring for the duration of the
   * transaction so the explicit restoration is the single source of truth.
   */
  const disableNativeScrollAnchoring = (): (() => void) => {
    const previousValue = scrollElement.style.getPropertyValue('overflow-anchor');
    scrollElement.style.setProperty('overflow-anchor', 'none');
    return () => {
      if (previousValue) {
        scrollElement.style.setProperty('overflow-anchor', previousValue);
      } else {
        scrollElement.style.removeProperty('overflow-anchor');
      }
    };
  };

  /**
   * Commits the outermost transaction: flush the existing update flow and
   * restore the recorded scroll position rule.
   */
  const commitTransaction = (tx: ContentUpdateTransaction): void => {
    // Process pending observer records and run the shared update pipeline with
    // a forced cache invalidation so the outermost commit accounts for every
    // in-transaction layout change (prepended blocks, grown images, switched
    // fonts, nested updates, ...) and the custom scrollbars are fully refreshed.
    _update({ _force: true, _takeRecords: true });

    // The user actively scrolled during the transaction: never pull them back.
    // The update above already refreshed the scrollbar geometry; make sure the
    // handle offset reflects the user's current scroll position immediately.
    if (tx.userInterrupted) {
      _refreshScrollbars();
      return;
    }

    // The `scrolling` viewport modifier forces instant scrolling and disables
    // scroll snapping (see the structure styles), so the calibration probe and
    // the final restoration apply synchronously even if the page configured
    // smooth scrolling.
    const revertScrollingStyles = removeScrollObscuringStyles();
    try {
      const structureState = _getStructureState();
      const currentScroll = getElementScroll(scrollElement);
      const targetScroll: XY<number> = { x: currentScroll.x, y: currentScroll.y };

      each(CONTENT_UPDATE_AXES, (axis) => {
        const axisUpdate = tx.axes[axis];
        if (axisUpdate.mode === 'none') {
          return;
        }

        if (axisUpdate.mode === 'end') {
          // Was pinned to the scroll end (bottom / right): keep following the end.
          targetScroll[axis] = structureState._scrollCoordinates._end[axis];
          return;
        }

        if (axisUpdate.mode === 'ratio' || axisUpdate.candidates.length === 0) {
          // No anchor nodes were recorded: degrade to the original scroll ratio.
          const percent = { x: 0, y: 0 };
          percent[axis] = axisUpdate.ratio;
          targetScroll[axis] = getScrollCoordinatesPosition(
            structureState._scrollCoordinates,
            percent
          )[axis];
          return;
        }

        const survivingAnchor = pickSurvivingAnchor(axisUpdate.candidates, axisUpdate.primaryIndex);

        if (!survivingAnchor) {
          // Every recorded old node was removed: fall back to the original ratio.
          const percent = { x: 0, y: 0 };
          percent[axis] = axisUpdate.ratio;
          targetScroll[axis] = getScrollCoordinatesPosition(
            structureState._scrollCoordinates,
            percent
          )[axis];
          return;
        }

        const anchorTarget = computeAnchorScrollTarget(
          scrollElement,
          viewportElement,
          axis,
          survivingAnchor.el,
          survivingAnchor.rel[axis]
        );
        if (anchorTarget !== undefined) {
          targetScroll[axis] = anchorTarget;
        }
      });

      scrollElementTo(scrollElement, targetScroll);

      // Synchronously update the custom scrollbar to the restored position; the
      // regular scroll event listener additionally refreshes it on the next frame.
      _refreshScrollbars();
    } finally {
      revertScrollingStyles();
    }
  };

  const beginContentUpdate = (): void => {
    if (destroyed || _isDestroyed()) {
      return;
    }

    depth += 1;
    if (depth > 1 || transaction) {
      // Nested transaction: state is captured and committed by the outermost call.
      return;
    }

    const currentScroll = getElementScroll(scrollElement);
    const structureState = _getStructureState();
    const { candidates, primaryIndex } = collectAnchorCandidates();

    const axes = {} as Record<ContentUpdateAxis, AxisContentUpdate>;
    each(CONTENT_UPDATE_AXES, (axis) => {
      const ratio = getScrollCoordinatesPercent(structureState._scrollCoordinates, currentScroll)[
        axis
      ];
      const overflowAmount = structureState._overflowAmount[axis];
      const pinnedToEnd =
        overflowAmount > 0 &&
        (mathAbs(currentScroll[axis] - structureState._scrollCoordinates._end[axis]) <=
          END_PIN_TOLERANCE_PX ||
          ratio >= 1 - 1e-3);

      axes[axis] = {
        mode: pinnedToEnd ? 'end' : candidates.length > 0 ? 'anchor' : 'ratio',
        ratio,
        candidates,
        primaryIndex,
      };
    });

    const tx: ContentUpdateTransaction = {
      axes,
      userInterrupted: false,
      expectedScroll: { x: currentScroll.x, y: currentScroll.y },
      removeListeners: noop,
      restoreOverflowAnchor: noop,
    };

    tx.restoreOverflowAnchor = disableNativeScrollAnchoring();
    tx.removeListeners = attachTransactionListeners();
    transaction = tx;
  };

  const endContentUpdate = (): void => {
    if (destroyed || _isDestroyed()) {
      depth = 0;
      transaction = null;
      return;
    }

    if (depth === 0) {
      // Unmatched `endContentUpdate` call: nothing to commit.
      return;
    }

    depth -= 1;
    if (depth > 0) {
      // Inner nested update: wait for the outermost commit.
      return;
    }

    const tx = transaction;
    transaction = null;
    if (!tx) {
      return;
    }

    // Detach the interaction detectors and restore native anchoring before the
    // commit performs its own programmatic scrolls.
    tx.removeListeners();
    tx.restoreOverflowAnchor();

    commitTransaction(tx);
  };

  const destroy = (): void => {
    destroyed = true;
    depth = 0;
    if (transaction) {
      transaction.removeListeners();
      transaction.restoreOverflowAnchor();
      transaction = null;
    }
  };

  return {
    beginContentUpdate,
    endContentUpdate,
    destroy,
  };
};
