import { describe, test, beforeEach, afterEach, expect, vi } from 'vitest';
import type { OverlayScrollbars as OverlayScrollbarsInstance } from '../../../src/overlayscrollbars';
import type { ContentUpdateController } from '../../../src/contentUpdate';
import { OverlayScrollbars } from '../../../src/overlayscrollbars';
import { createContentUpdateController } from '../../../src/contentUpdate';

type Box = { top: number; left: number; width: number; height: number };

const makeRect = (top: number, left: number, width: number, height: number): DOMRect =>
  ({
    top,
    left,
    right: left + width,
    bottom: top + height,
    width,
    height,
    x: left,
    y: top,
    toJSON: () => ({}),
  }) as unknown as DOMRect;

/**
 * Minimal layout model: registered elements have content-coordinate boxes and
 * their visual rect moves with the scroller position. The `signX` coefficient
 * models the browser specific RTL `scrollLeft` convention (-1 standard,
 * +1 reverse).
 */
const createRectMock = () => {
  const boxes = new Map<Element, Box>();
  let viewport: HTMLElement | null = null;
  let signX = -1;
  let getScroll: () => { x: number; y: number } = () => ({ x: 0, y: 0 });
  let spy: ReturnType<typeof vi.spyOn> | null = null;

  const rectFor = (el: Element): DOMRect => {
    if (el === viewport) {
      const box = boxes.get(el) || { top: 0, left: 0, width: 320, height: 400 };
      return makeRect(box.top, box.left, box.width, box.height);
    }
    const box = boxes.get(el);
    if (!box) {
      return makeRect(0, 0, 0, 0);
    }
    const scroll = getScroll();
    return makeRect(box.top - scroll.y, box.left + signX * scroll.x, box.width, box.height);
  };

  return {
    get boxes() {
      return boxes;
    },
    get viewport() {
      return viewport;
    },
    setViewport(el: HTMLElement | null) {
      viewport = el;
    },
    setSignX(value: number) {
      signX = value;
    },
    setGetScroll(fn: () => { x: number; y: number }) {
      getScroll = fn;
    },
    install() {
      spy = vi.spyOn(Element.prototype, 'getBoundingClientRect').mockImplementation(function (
        this: Element
      ) {
        return rectFor(this);
      });
    },
    uninstall() {
      spy?.mockRestore();
      spy = null;
    },
    relativeTop(el: Element): number {
      return el.getBoundingClientRect().top - (viewport as HTMLElement).getBoundingClientRect().top;
    },
    relativeLeft(el: Element): number {
      return (
        el.getBoundingClientRect().left - (viewport as HTMLElement).getBoundingClientRect().left
      );
    },
  };
};

type RectMock = ReturnType<typeof createRectMock>;

const BLOCK_HEIGHT = 100;

const createVerticalInstance = (blockCount = 6) => {
  const target = document.createElement('div');
  target.id = `cu-target-${Math.random().toString(36).slice(2)}`;
  document.body.appendChild(target);

  const blocks: HTMLElement[] = [];
  for (let i = 0; i < blockCount; i += 1) {
    const block = document.createElement('div');
    block.className = 'cu-block';
    block.id = `cu-block-${i}`;
    block.dataset.block = String(i);
    target.appendChild(block);
    blocks.push(block);
  }

  const os = OverlayScrollbars(target, {});
  return { target, os, blocks };
};

const installVerticalLayout = (os: OverlayScrollbarsInstance, mock: RectMock) => {
  const viewport = os.elements().viewport;
  const scroller = os.elements().scrollOffsetElement as HTMLElement;
  mock.setViewport(viewport);
  mock.setSignX(-1);
  mock.setGetScroll(() => ({ x: scroller.scrollLeft, y: scroller.scrollTop }));
  mock.boxes.set(viewport, { top: 0, left: 0, width: 320, height: 400 });
  os.elements()
    .target.querySelectorAll<HTMLElement>('[data-block]')
    .forEach((block, index) => {
      mock.boxes.set(block, {
        top: index * BLOCK_HEIGHT,
        left: 0,
        width: 300,
        height: BLOCK_HEIGHT,
      });
    });
  mock.install();
  return { viewport, scroller };
};

/**
 * Simulates inserting `count` blocks at the top: the DOM is prepended to the
 * content root and the layout model shifts every previously registered block
 * down by `count * BLOCK_HEIGHT`.
 */
const prependLayoutBlocks = (
  os: OverlayScrollbarsInstance,
  mock: RectMock,
  count: number
): HTMLElement[] => {
  const contentRoot = os.elements().content as HTMLElement;
  const added: HTMLElement[] = [];
  for (let i = 0; i < count; i += 1) {
    const block = document.createElement('div');
    block.className = 'cu-block cu-prepended';
    block.id = `cu-pre-${Math.random().toString(36).slice(2)}`;
    block.dataset.prepended = 'true';
    contentRoot.prepend(block);
    added.push(block);
  }

  const shift = count * BLOCK_HEIGHT;
  mock.boxes.forEach((box, el) => {
    if (el !== mock.viewport && box.width === 300) {
      box.top += shift;
    }
  });
  added.forEach((block, index) => {
    mock.boxes.set(block, {
      top: index * BLOCK_HEIGHT,
      left: 0,
      width: 300,
      height: BLOCK_HEIGHT,
    });
  });

  return added;
};

describe('ContentUpdate begin/end (real instance wiring)', () => {
  const instances: OverlayScrollbarsInstance[] = [];
  const targets: HTMLElement[] = [];
  let mock: RectMock;

  beforeEach(() => {
    mock = createRectMock();
  });

  afterEach(() => {
    instances.forEach((instance) => {
      if (OverlayScrollbars.valid(instance)) {
        instance.destroy();
      }
    });
    targets.forEach((target) => target.remove());
    mock.uninstall();
    vi.restoreAllMocks();
  });

  test('restores the first visible anchor visual position after top insertion', () => {
    const { target, os } = createVerticalInstance();
    instances.push(os);
    targets.push(target);
    const { scroller } = installVerticalLayout(os, mock);

    scroller.scrollTop = 200;
    const anchor = document.getElementById('cu-block-2') as HTMLElement;
    const relBefore = mock.relativeTop(anchor);
    expect(relBefore).toBeCloseTo(0, 5);

    os.beginContentUpdate();
    prependLayoutBlocks(os, mock, 3);
    os.endContentUpdate();

    const relAfter = mock.relativeTop(anchor);
    expect(Math.abs(relAfter - relBefore)).toBeLessThan(0.5);
    // The scroll offset grew by exactly the inserted height (3 * 100).
    expect(scroller.scrollTop).toBeCloseTo(500, 1);
  });

  test('selects the next surviving old node when the primary anchor is removed', () => {
    const { target, os } = createVerticalInstance();
    instances.push(os);
    targets.push(target);
    const { scroller } = installVerticalLayout(os, mock);

    scroller.scrollTop = 200;
    const primary = document.getElementById('cu-block-2') as HTMLElement;
    const next = document.getElementById('cu-block-3') as HTMLElement;
    const nextRelBefore = mock.relativeTop(next);
    expect(nextRelBefore).toBeCloseTo(100, 5);

    os.beginContentUpdate();
    prependLayoutBlocks(os, mock, 2);
    primary.remove();
    os.endContentUpdate();

    expect(primary.isConnected).toBe(false);
    expect(next.isConnected).toBe(true);
    const nextRelAfter = mock.relativeTop(next);
    expect(Math.abs(nextRelAfter - nextRelBefore)).toBeLessThan(0.5);
    expect(scroller.scrollTop).toBeCloseTo(400, 1);
  });

  test('aborts automatic restoration when a scroll event reveals user scrolling', () => {
    const { target, os } = createVerticalInstance();
    instances.push(os);
    targets.push(target);
    const { scroller } = installVerticalLayout(os, mock);

    scroller.scrollTop = 100;
    os.beginContentUpdate();
    prependLayoutBlocks(os, mock, 2);

    scroller.scrollTop = 450;
    scroller.dispatchEvent(new Event('scroll'));

    os.endContentUpdate();
    expect(scroller.scrollTop).toBe(450);
  });

  test('aborts automatic restoration on a trusted-style wheel interaction', () => {
    const { target, os } = createVerticalInstance();
    instances.push(os);
    targets.push(target);
    const { scroller } = installVerticalLayout(os, mock);

    scroller.scrollTop = 100;
    os.beginContentUpdate();
    prependLayoutBlocks(os, mock, 2);

    scroller.dispatchEvent(new WheelEvent('wheel', { deltaY: 120, bubbles: false }));
    scroller.scrollTop = 320;

    os.endContentUpdate();
    // The wheel marked the transaction interrupted even before the scroll moved.
    expect(scroller.scrollTop).toBe(320);
  });

  test('commits nested transactions at the outermost end only', () => {
    const { target, os } = createVerticalInstance();
    instances.push(os);
    targets.push(target);
    const { scroller } = installVerticalLayout(os, mock);

    scroller.scrollTop = 200;
    const anchor = document.getElementById('cu-block-2') as HTMLElement;
    const relBefore = mock.relativeTop(anchor);

    os.beginContentUpdate();
    os.beginContentUpdate();
    prependLayoutBlocks(os, mock, 1);
    os.endContentUpdate(); // inner end: no commit

    // The inner end must not restore yet: the anchor is shifted by the insert.
    expect(mock.relativeTop(anchor)).toBeCloseTo(100, 5);

    prependLayoutBlocks(os, mock, 2);
    os.endContentUpdate(); // outer end: single commit

    const relAfter = mock.relativeTop(anchor);
    expect(Math.abs(relAfter - relBefore)).toBeLessThan(0.5);
    expect(scroller.scrollTop).toBeCloseTo(500, 1);
  });

  test('unmatched end and calls after destroy are safe no-ops', () => {
    const { target, os } = createVerticalInstance();
    instances.push(os);
    targets.push(target);

    expect(() => os.endContentUpdate()).not.toThrow();
    os.beginContentUpdate();
    os.destroy();
    expect(() => os.beginContentUpdate()).not.toThrow();
    expect(() => os.endContentUpdate()).not.toThrow();
    instances.pop(); // already destroyed by the explicit call
  });
});

describe('ContentUpdate controller branches (injected dependencies)', () => {
  let mock: RectMock;

  beforeEach(() => {
    mock = createRectMock();
  });

  afterEach(() => {
    mock.uninstall();
    vi.restoreAllMocks();
    document.body.innerHTML = '';
  });

  const createController = (state: any) => {
    const viewport = document.createElement('div');
    const host = document.createElement('div');
    host.appendChild(viewport);
    document.body.appendChild(host);

    const update = vi.fn(() => true);
    const refreshScrollbars = vi.fn();
    const controller: ContentUpdateController = createContentUpdateController({
      _structureElements: {
        _viewport: viewport,
        _scrollOffsetElement: viewport,
        _scrollEventElement: viewport,
        _documentElm: document,
        _host: host,
        _content: false,
        _removeScrollObscuringStyles: () => () => {},
      } as any,
      _getStructureState: () => state,
      _update: update,
      _refreshScrollbars: refreshScrollbars,
      _getScrollbarElements: () => [],
      _isDestroyed: () => false,
    });

    return { controller, viewport, host, state, update, refreshScrollbars };
  };

  test('pinned to the end keeps following the end coordinate on commit', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 800 } },
      _overflowAmount: { x: 0, y: 800 },
    };
    const { controller, viewport, update, refreshScrollbars } = createController(state);

    viewport.scrollTop = 798; // within the end pin tolerance
    controller.beginContentUpdate();
    controller.endContentUpdate();

    expect(viewport.scrollTop).toBe(800);
    expect(update).toHaveBeenCalledTimes(1);
    expect(refreshScrollbars).toHaveBeenCalledTimes(1);
  });

  test('degrades to the original scroll ratio when no anchor candidates exist', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 800 } },
      _overflowAmount: { x: 0, y: 800 },
    };
    const { controller, viewport, update } = createController(state);

    viewport.scrollTop = 200; // ratio 0.25
    update.mockImplementation(() => {
      // The commit update recomputes the (larger) scroll range.
      state._scrollCoordinates._end.y = 1200;
      state._overflowAmount.y = 1200;
      return true;
    });

    controller.beginContentUpdate();
    controller.endContentUpdate();

    // 0.25 * 1200 = 300: the original ratio is applied to the new range.
    expect(viewport.scrollTop).toBe(300);
  });

  test('uses the ratio fallback when every recorded anchor node is deleted', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 800 } },
      _overflowAmount: { x: 0, y: 800 },
    };
    const { controller, viewport } = createController(state);

    const anchor = document.createElement('div');
    viewport.appendChild(anchor);
    mock.setViewport(viewport);
    mock.boxes.set(viewport, { top: 0, left: 0, width: 320, height: 400 });
    mock.boxes.set(anchor, { top: 0, left: 0, width: 300, height: 100 });
    mock.setGetScroll(() => ({ x: viewport.scrollLeft, y: viewport.scrollTop }));
    mock.install();

    viewport.scrollTop = 200; // ratio 0.25, primary anchor relTop = -200
    controller.beginContentUpdate();
    anchor.remove(); // all recorded old nodes gone
    controller.endContentUpdate();

    expect(anchor.isConnected).toBe(false);
    expect(viewport.scrollTop).toBe(200); // ratio 0.25 * 800
  });

  test('calibrates the RTL horizontal sign convention and restores visual position', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 0 } },
      _overflowAmount: { x: 0, y: 0 },
    };
    const { controller, viewport } = createController(state);

    const anchor = document.createElement('div');
    viewport.appendChild(anchor);
    mock.setViewport(viewport);
    // Reverse RTL convention: increasing scrollLeft moves content to the right.
    mock.setSignX(1);
    mock.boxes.set(viewport, { top: 0, left: 0, width: 520, height: 220 });
    mock.boxes.set(anchor, { top: 20, left: 100, width: 220, height: 180 });
    mock.setGetScroll(() => ({ x: viewport.scrollLeft, y: viewport.scrollTop }));
    mock.install();

    viewport.scrollLeft = 0;
    const relBefore = mock.relativeLeft(anchor);
    expect(relBefore).toBe(100);

    controller.beginContentUpdate();
    // Simulate the prepend shifting the old anchor physically to the left.
    mock.boxes.get(anchor)!.left = 40;
    controller.endContentUpdate();

    // The calibrated coefficient (+1) yields scrollLeft = 60 which restores rel to 100.
    expect(viewport.scrollLeft).toBeCloseTo(60, 1);
    expect(mock.relativeLeft(anchor)).toBeCloseTo(100, 1);
  });

  test('marks interruption from the scroll position heuristic', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 800 } },
      _overflowAmount: { x: 0, y: 800 },
    };
    const { controller, viewport, refreshScrollbars } = createController(state);

    controller.beginContentUpdate();
    viewport.scrollTop = 999;
    viewport.dispatchEvent(new Event('scroll'));
    controller.endContentUpdate();

    // Abort branch: the controller never writes a restoration scroll value.
    expect(viewport.scrollTop).toBe(999);
    expect(refreshScrollbars).toHaveBeenCalled();
  });

  test('nested begin/end calls only commit once', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 800 } },
      _overflowAmount: { x: 0, y: 800 },
    };
    const { controller, update } = createController(state);

    controller.beginContentUpdate();
    controller.beginContentUpdate();
    controller.endContentUpdate();
    expect(update).not.toHaveBeenCalled();
    controller.endContentUpdate();
    expect(update).toHaveBeenCalledTimes(1);
  });

  test('destroy removes the transaction and makes later calls safe', () => {
    const state = {
      _scrollCoordinates: { _start: { x: 0, y: 0 }, _end: { x: 0, y: 800 } },
      _overflowAmount: { x: 0, y: 800 },
    };
    const { controller } = createController(state);

    controller.beginContentUpdate();
    expect(() => controller.destroy()).not.toThrow();
    expect(() => controller.endContentUpdate()).not.toThrow();
  });
});
