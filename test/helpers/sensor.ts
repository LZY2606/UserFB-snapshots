import {
  DRAG_DELAY,
  defaultTouchEventOptions,
  defaultMouseEventOptions,
} from './constants';
import {triggerEvent} from './event';

export function waitForDragDelay({
  dragDelay = DRAG_DELAY,
  restoreDateMock = true,
} = {}) {
  const next = Date.now() + dragDelay + 1;
  const dateMock = jest.spyOn(Date, 'now').mockImplementation(() => {
    return next;
  });
  jest.advanceTimersByTime(dragDelay + 1);
  if (restoreDateMock) {
    dateMock.mockRestore();
  }
  return dateMock;
}

export function clickMouse(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'mousedown', {
    ...defaultMouseEventOptions,
    ...options,
  });
}

export function moveMouse(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'mousemove', {
    ...defaultMouseEventOptions,
    ...options,
  });
}

export function releaseMouse(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'mouseup', {
    ...defaultMouseEventOptions,
    ...options,
  });
}

export function touchStart(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'touchstart', {
    ...defaultTouchEventOptions,
    ...options,
  });
}

export function touchMove(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'touchmove', {
    ...defaultTouchEventOptions,
    ...options,
  });
}

export function touchRelease(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'touchend', {
    ...defaultTouchEventOptions,
    ...options,
  });
}

interface MultiTouchOptions {
  identifier: number;
  pageX?: number;
  pageY?: number;
  activeTouches?: {identifier: number; pageX: number; pageY: number}[];
}

/**
 * Builds a touch object for a single pointer
 */
export function buildTouch({
  identifier,
  pageX = 0,
  pageY = 0,
}: MultiTouchOptions) {
  return {identifier, pageX, pageY};
}

/**
 * Dispatches a touchstart tied to a specific pointer identifier. Other
 * pointers that are already down can be passed through `activeTouches`.
 */
export function multiTouchStart(
  element: HTMLElement,
  {identifier, pageX = 0, pageY = 0, activeTouches = []}: MultiTouchOptions,
) {
  const touch = buildTouch({identifier, pageX, pageY});

  return triggerEvent(element, 'touchstart', {
    touches: [touch, ...activeTouches],
    changedTouches: [touch],
  });
}

/**
 * Dispatches a touchmove tied to a specific pointer identifier
 */
export function multiTouchMove(
  element: HTMLElement,
  {identifier, pageX = 0, pageY = 0, activeTouches = []}: MultiTouchOptions,
) {
  const touch = buildTouch({identifier, pageX, pageY});

  return triggerEvent(element, 'touchmove', {
    touches: [touch, ...activeTouches],
    changedTouches: [touch],
  });
}

/**
 * Dispatches a touchend (or touchcancel) tied to a specific pointer
 * identifier. The released pointer is removed from `activeTouches`, matching
 * the native touch event contract.
 */
export function multiTouchRelease(
  element: HTMLElement,
  {
    identifier,
    pageX = 0,
    pageY = 0,
    activeTouches = [],
    type = 'touchend',
  }: MultiTouchOptions & {type?: 'touchend' | 'touchcancel'},
) {
  const touch = buildTouch({identifier, pageX, pageY});

  return triggerEvent(element, type, {
    touches: activeTouches,
    changedTouches: [touch],
  });
}

export function dragStart(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'dragstart', {
    dataTransfer: getDataTransferStub(),
    ...options,
  });
}

export function dragOver(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'dragover', {
    dataTransfer: getDataTransferStub(),
    ...options,
  });
}

export function dragDrop(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'drop', {
    dataTransfer: getDataTransferStub(),
    ...options,
  });
}

export function dragStop(element: HTMLElement, options = {}) {
  return triggerEvent(element, 'dragend', {
    dataTransfer: getDataTransferStub(),
    ...options,
  });
}

export function getDataTransferStub() {
  return {
    setData: jest.fn(),
    effectAllowed: null,
  };
}
