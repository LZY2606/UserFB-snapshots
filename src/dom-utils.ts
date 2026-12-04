import {ReferenceElement, Targets} from './types';
import {
  PopperTreeData,
  SafeCorridorPoint,
  SafeCorridorTriangle,
} from './types-internal';
import {arrayFrom, isType, normalizeToArray, getBasePlacement} from './utils';

export function div(): HTMLDivElement {
  return document.createElement('div');
}

export function isElement(value: unknown): value is Element | DocumentFragment {
  return ['Element', 'Fragment'].some((type) => isType(value, type));
}

export function isNodeList(value: unknown): value is NodeList {
  return isType(value, 'NodeList');
}

export function isMouseEvent(value: unknown): value is MouseEvent {
  return isType(value, 'MouseEvent');
}

export function isReferenceElement(value: any): value is ReferenceElement {
  return !!(value && value._tippy && value._tippy.reference === value);
}

export function getArrayOfElements(value: Targets): Element[] {
  if (isElement(value)) {
    return [value];
  }

  if (isNodeList(value)) {
    return arrayFrom(value);
  }

  if (Array.isArray(value)) {
    return value;
  }

  return arrayFrom(document.querySelectorAll(value));
}

export function setTransitionDuration(
  els: (HTMLDivElement | null)[],
  value: number
): void {
  els.forEach((el) => {
    if (el) {
      el.style.transitionDuration = `${value}ms`;
    }
  });
}

export function setVisibilityState(
  els: (HTMLDivElement | null)[],
  state: 'visible' | 'hidden'
): void {
  els.forEach((el) => {
    if (el) {
      el.setAttribute('data-state', state);
    }
  });
}

export function getOwnerDocument(
  elementOrElements: Element | Element[]
): Document {
  const [element] = normalizeToArray(elementOrElements);

  // Elements created via a <template> have an ownerDocument with no reference to the body
  return element?.ownerDocument?.body ? element.ownerDocument : document;
}

export function isCursorOutsideInteractiveBorder(
  popperTreeData: PopperTreeData[],
  event: MouseEvent
): boolean {
  const {clientX, clientY} = event;

  return popperTreeData.every(({popperRect, popperState, props}) => {
    const {interactiveBorder} = props;
    const basePlacement = getBasePlacement(popperState.placement);
    const offsetData = popperState.modifiersData.offset;

    if (!offsetData) {
      return true;
    }

    const topDistance = basePlacement === 'bottom' ? offsetData.top!.y : 0;
    const bottomDistance = basePlacement === 'top' ? offsetData.bottom!.y : 0;
    const leftDistance = basePlacement === 'right' ? offsetData.left!.x : 0;
    const rightDistance = basePlacement === 'left' ? offsetData.right!.x : 0;

    const exceedsTop =
      popperRect.top - clientY + topDistance > interactiveBorder;
    const exceedsBottom =
      clientY - popperRect.bottom - bottomDistance > interactiveBorder;
    const exceedsLeft =
      popperRect.left - clientX + leftDistance > interactiveBorder;
    const exceedsRight =
      clientX - popperRect.right - rightDistance > interactiveBorder;

    return exceedsTop || exceedsBottom || exceedsLeft || exceedsRight;
  });
}

export function isPointInRect(
  point: SafeCorridorPoint,
  rect: ClientRect | DOMRect
): boolean {
  return (
    point.x >= rect.left &&
    point.x <= rect.right &&
    point.y >= rect.top &&
    point.y <= rect.bottom
  );
}

/**
 * Builds the "safe corridor" triangle between the point where the cursor left
 * the reference element (the anchor) and the two corners of the popper edge
 * nearest to it. Returns `null` if the anchor is inside the popper rect, in
 * which case no corridor is needed.
 */
export function getSafeCorridorTriangle(
  anchor: SafeCorridorPoint,
  popperRect: ClientRect | DOMRect
): SafeCorridorTriangle | null {
  if (isPointInRect(anchor, popperRect)) {
    return null;
  }

  const {top, right, bottom, left} = popperRect;

  const edges: Array<{
    separation: number;
    corners: [SafeCorridorPoint, SafeCorridorPoint];
  }> = [
    {
      separation: top - anchor.y,
      corners: [
        {x: left, y: top},
        {x: right, y: top},
      ],
    },
    {
      separation: anchor.x - right,
      corners: [
        {x: right, y: top},
        {x: right, y: bottom},
      ],
    },
    {
      separation: anchor.y - bottom,
      corners: [
        {x: left, y: bottom},
        {x: right, y: bottom},
      ],
    },
    {
      separation: left - anchor.x,
      corners: [
        {x: left, y: top},
        {x: left, y: bottom},
      ],
    },
  ];

  const {corners} = edges.reduce((nearest, edge) =>
    edge.separation > nearest.separation ? edge : nearest
  );

  return [anchor, corners[0], corners[1]];
}

export function isPointInTriangle(
  point: SafeCorridorPoint,
  a: SafeCorridorPoint,
  b: SafeCorridorPoint,
  c: SafeCorridorPoint
): boolean {
  const sign = (
    p1: SafeCorridorPoint,
    p2: SafeCorridorPoint,
    p3: SafeCorridorPoint
  ): number => (p1.x - p3.x) * (p2.y - p3.y) - (p2.x - p3.x) * (p1.y - p3.y);

  const d1 = sign(point, a, b);
  const d2 = sign(point, b, c);
  const d3 = sign(point, c, a);

  const hasNegative = d1 < 0 || d2 < 0 || d3 < 0;
  const hasPositive = d1 > 0 || d2 > 0 || d3 > 0;

  return !(hasNegative && hasPositive);
}

export function updateTransitionEndListener(
  box: HTMLDivElement,
  action: 'add' | 'remove',
  listener: (event: TransitionEvent) => void
): void {
  if (listener) {
    const method = `${action}EventListener` as
      | 'addEventListener'
      | 'removeEventListener';

    // some browsers apparently support `transition` (unprefixed) but only fire
    // `webkitTransitionEnd`...
    ['transitionend', 'webkitTransitionEnd'].forEach((event) => {
      box[method](event, listener as EventListener);
    });
  }
}

/**
 * Compared to xxx.contains, this function works for dom structures with shadow
 * dom
 */
export function actualContains(parent: Element, child: Element): boolean {
  let target = child;
  while (target) {
    if (parent.contains(target)) {
      return true;
    }
    target = (target.getRootNode?.() as any)?.host;
  }
  return false;
}
