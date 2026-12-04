import '~/index.scss';
import './index.scss';
import { OverlayScrollbars } from '~/overlayscrollbars';
import { ClickScrollPlugin, ScrollbarsHidingPlugin } from '~/plugins';
import type { OverlayScrollbars as OverlayScrollbarsInstance } from '~/overlayscrollbars';

OverlayScrollbars.plugin(ClickScrollPlugin);
if (!OverlayScrollbars.env().scrollbarsHiding) {
  OverlayScrollbars.plugin(ScrollbarsHidingPlugin);
}

const wait = (ms: number) => new Promise<void>((resolve) => setTimeout(resolve, ms));
const nextFrame = () => new Promise<void>((resolve) => requestAnimationFrame(() => resolve()));

interface RectMetrics {
  relTop: number;
  relLeft: number;
  top: number;
  left: number;
  width: number;
  height: number;
}

interface AnchorMetrics {
  id: string;
  connected: boolean;
  relTop: number;
  relLeft: number;
}

interface PanelMetrics {
  scroll: { x: number; y: number };
  viewport: RectMetrics;
  anchor: AnchorMetrics | null;
  direction: string;
  overflowAmount: { x: number; y: number };
}

interface PrepareResult {
  anchorId: string | null;
  before: PanelMetrics;
}

interface ScenarioReport {
  name: string;
  passed: boolean;
  message: string;
  metrics?: { before: PanelMetrics; after: PanelMetrics };
}

declare global {
  interface Window {
    __cu: ContentUpdateHarness;
    osVertical?: OverlayScrollbarsInstance;
    osRtl?: OverlayScrollbarsInstance;
  }
}

interface ContentUpdateHarness {
  prepareVertical(scrollY?: number): Promise<PrepareResult>;
  prepareRtl(scrollX?: number): Promise<PrepareResult>;
  begin(axis?: 'vertical' | 'rtl', nested?: boolean): void;
  end(axis?: 'vertical' | 'rtl', nested?: boolean): void;
  prependVertical(count?: number, withDelayedImage?: boolean): string[];
  prependRtl(count?: number): string[];
  triggerDelayedImageGrow(): void;
  growDelayedImage(): Promise<void>;
  simulateUserScrollVertical(scrollY: number): void;
  simulateUserScrollRtl(scrollX: number): void;
  measureVertical(anchorId?: string | null): PanelMetrics;
  measureRtl(anchorId?: string | null): PanelMetrics;
  runAnchorScenario(): Promise<ScenarioReport>;
  runBottomScenario(): Promise<ScenarioReport>;
  runDeleteScenario(): Promise<ScenarioReport>;
  runRatioScenario(): Promise<ScenarioReport>;
  runInterruptScenario(): Promise<ScenarioReport>;
  runNestedScenario(): Promise<ScenarioReport>;
  runRtlScenario(): Promise<ScenarioReport>;
  runComboScenario(): Promise<ScenarioReport>;
}

const verticalTarget = document.querySelector<HTMLElement>('#panel')!;
const rtlTarget = document.querySelector<HTMLElement>('#rtlPanel')!;

const osVertical = OverlayScrollbars(verticalTarget, {
  scrollbars: { autoHide: 'never' },
});
const osRtl = OverlayScrollbars(rtlTarget, {
  scrollbars: { autoHide: 'never' },
});

window.osVertical = osVertical;
window.osRtl = osRtl;

const getViewport = (osInstance: OverlayScrollbarsInstance): HTMLElement =>
  osInstance.elements().viewport;

const getScrollElement = (osInstance: OverlayScrollbarsInstance): HTMLElement =>
  osInstance.elements().scrollOffsetElement as HTMLElement;

const findFirstVisibleBlock = (
  osInstance: OverlayScrollbarsInstance,
  selector: string
): HTMLElement | null => {
  const viewport = getViewport(osInstance);
  const vpRect = viewport.getBoundingClientRect();
  const blocks = Array.from(viewport.querySelectorAll<HTMLElement>(selector));
  for (const block of blocks) {
    const rect = block.getBoundingClientRect();
    const intersects =
      rect.bottom > vpRect.top &&
      rect.top < vpRect.bottom &&
      rect.right > vpRect.left &&
      rect.left < vpRect.right &&
      rect.width > 0 &&
      rect.height > 0;
    if (intersects) {
      return block;
    }
  }
  return blocks[0] || null;
};

const measure = (osInstance: OverlayScrollbarsInstance, anchorId?: string | null): PanelMetrics => {
  const viewport = getViewport(osInstance);
  const scrollElement = getScrollElement(osInstance);
  const vpRect = viewport.getBoundingClientRect();
  const state = osInstance.state();
  const anchorEl = anchorId ? document.getElementById(anchorId) : null;

  return {
    scroll: { x: scrollElement.scrollLeft, y: scrollElement.scrollTop },
    viewport: {
      relTop: 0,
      relLeft: 0,
      top: vpRect.top,
      left: vpRect.left,
      width: vpRect.width,
      height: vpRect.height,
    },
    anchor: anchorEl
      ? {
          id: anchorEl.id,
          connected: anchorEl.isConnected,
          relTop: anchorEl.getBoundingClientRect().top - vpRect.top,
          relLeft: anchorEl.getBoundingClientRect().left - vpRect.left,
        }
      : null,
    direction: getComputedStyle(viewport).direction,
    overflowAmount: { ...state.overflowAmount },
  };
};

const settle = async (frames = 2, ms = 60) => {
  for (let i = 0; i < frames; i += 1) {
    await nextFrame();
  }
  await wait(ms);
};

const setStatus = (text: string) => {
  const status = document.querySelector<HTMLElement>('#status');
  if (status) {
    status.textContent = text;
  }
};

const writeOutput = (lines: string[]) => {
  const output = document.querySelector<HTMLElement>('#output');
  if (output) {
    output.textContent = lines.join('\n');
  }
};

let prependCounter = 0;

const createPrependedBlock = (index: number, withImage: boolean): HTMLElement => {
  const block = document.createElement('div');
  block.className = 'block prepended-block';
  block.id = `pre-block-${Date.now()}-${index}`;
  block.dataset.prepended = 'true';
  const title = document.createElement('h3');
  title.textContent = `Prepended block ${index + 1}`;
  const paragraph = document.createElement('p');
  paragraph.textContent = 'Inserted at the top of the panel inside a content update transaction.';
  block.append(title, paragraph);

  if (withImage) {
    const img = document.createElement('img');
    img.className = 'delayed-image';
    img.alt = 'Delayed sized image';
    img.dataset.delayedImage = 'true';
    // A small inline SVG data URI; the rendered box is controlled by CSS and
    // grows when the `grown` class is added (simulating delayed image sizing).
    img.src =
      'data:image/svg+xml;charset=utf-8,' +
      encodeURIComponent(
        '<svg xmlns="http://www.w3.org/2000/svg" width="220" height="44"><rect width="100%" height="100%" fill="#cfe3ff"/><text x="110" y="28" font-size="16" text-anchor="middle" fill="#1a4fb3">image</text></svg>'
      );
    block.append(img);
  }

  return block;
};

const createPrependedHBlock = (index: number): HTMLElement => {
  const block = document.createElement('div');
  block.className = 'hblock prepended-hblock';
  block.id = `pre-hblock-${Date.now()}-${index}`;
  block.dataset.prepended = 'true';
  const span = document.createElement('span');
  span.textContent = `P${index + 1}`;
  block.append(span);
  return block;
};

const harness: ContentUpdateHarness = {
  async prepareVertical(scrollY = 264) {
    const scrollElement = getScrollElement(osVertical);
    scrollElement.scrollTop = scrollY;
    await settle();
    const anchor = findFirstVisibleBlock(osVertical, '[data-block]');
    const before = measure(osVertical, anchor?.id || null);
    return { anchorId: anchor?.id || null, before };
  },

  async prepareRtl(scrollX = -220) {
    const scrollElement = getScrollElement(osRtl);
    // In RTL the raw scrollLeft convention differs per browser; drive the
    // panel close to its scroll end via the instance coordinates when possible.
    const coords = osRtl.state().scrollCoordinates;
    const target = Math.abs(scrollX) > 0 ? scrollX : coords.end.x || scrollX;
    scrollElement.scrollLeft = target;
    await settle();
    const anchor = findFirstVisibleBlock(osRtl, '[data-hblock]');
    const before = measure(osRtl, anchor?.id || null);
    return { anchorId: anchor?.id || null, before };
  },

  begin(axis = 'vertical', nested = false) {
    const osInstance = axis === 'rtl' ? osRtl : osVertical;
    osInstance.beginContentUpdate();
    if (nested) {
      osInstance.beginContentUpdate();
    }
  },

  end(axis = 'vertical', nested = false) {
    const osInstance = axis === 'rtl' ? osRtl : osVertical;
    if (nested) {
      osInstance.endContentUpdate();
    }
    osInstance.endContentUpdate();
  },

  prependVertical(count = 4, withDelayedImage = false) {
    const contentRoot = osVertical.elements().content as HTMLElement;
    const ids: string[] = [];
    for (let i = 0; i < count; i += 1) {
      prependCounter += 1;
      const block = createPrependedBlock(prependCounter, withDelayedImage && i === count - 1);
      contentRoot.prepend(block);
      ids.push(block.id);
    }
    return ids;
  },

  prependRtl(count = 3) {
    const contentRoot = osRtl.elements().content as HTMLElement;
    const ids: string[] = [];
    for (let i = 0; i < count; i += 1) {
      prependCounter += 1;
      const block = createPrependedHBlock(prependCounter);
      contentRoot.prepend(block);
      ids.push(block.id);
    }
    return ids;
  },

  triggerDelayedImageGrow() {
    const img = verticalTarget.querySelector<HTMLImageElement>('[data-delayed-image]');
    img?.classList.add('grown');
  },

  async growDelayedImage() {
    this.triggerDelayedImageGrow();
    // Let the mutation observer / image load path and the debounced update run.
    await settle(3, 120);
  },

  simulateUserScrollVertical(scrollY: number) {
    const scrollElement = getScrollElement(osVertical);
    scrollElement.scrollTop = scrollY;
    scrollElement.dispatchEvent(new Event('scroll', { bubbles: false }));
  },

  simulateUserScrollRtl(scrollX: number) {
    const scrollElement = getScrollElement(osRtl);
    scrollElement.scrollLeft = scrollX;
    scrollElement.dispatchEvent(new Event('scroll', { bubbles: false }));
  },

  measureVertical(anchorId) {
    return measure(osVertical, anchorId);
  },

  measureRtl(anchorId) {
    return measure(osRtl, anchorId);
  },

  async runAnchorScenario() {
    const name = 'anchor';
    try {
      const prepared = await this.prepareVertical(264);
      this.begin('vertical');
      this.prependVertical(4, true);
      await this.growDelayedImage();
      this.end('vertical');
      await settle();
      const after = this.measureVertical(prepared.anchorId);
      const drift =
        prepared.before.anchor && after.anchor
          ? Math.abs(after.anchor.relTop - prepared.before.anchor.relTop)
          : Number.POSITIVE_INFINITY;
      const passed = drift <= 2;
      const report: ScenarioReport = {
        name,
        passed,
        message: `anchor=${prepared.anchorId} drift=${drift.toFixed(2)}px`,
        metrics: { before: prepared.before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Anchor restored' : 'Anchor drift detected');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runBottomScenario() {
    const name = 'bottom';
    try {
      const scrollElement = getScrollElement(osVertical);
      scrollElement.scrollTop = scrollElement.scrollHeight;
      await settle();
      const before = this.measureVertical();
      this.begin('vertical');
      this.prependVertical(4);
      this.end('vertical');
      await settle();
      const after = this.measureVertical();
      const maxScroll = scrollElement.scrollHeight - scrollElement.clientHeight;
      const atBottom = Math.abs(after.scroll.y - maxScroll) <= 2;
      const passed = atBottom && after.scroll.y > before.scroll.y + 100;
      const report: ScenarioReport = {
        name,
        passed,
        message: `scrollY ${before.scroll.y.toFixed(0)} -> ${after.scroll.y.toFixed(0)} (max ${maxScroll.toFixed(0)})`,
        metrics: { before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Still pinned to bottom' : 'Bottom pin lost');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runDeleteScenario() {
    const name = 'delete-fallback';
    try {
      const prepared = await this.prepareVertical(264);
      const primaryId = prepared.anchorId as string;
      const primaryEl = document.getElementById(primaryId);
      const nextBlock = (
        primaryEl?.nextElementSibling?.matches('[data-block]')
          ? primaryEl.nextElementSibling
          : primaryEl?.parentElement?.querySelector(`[data-block]:not(#${primaryId})`)
      ) as HTMLElement | null;
      const nextId = nextBlock?.id || null;
      const nextBefore = this.measureVertical(nextId);
      this.begin('vertical');
      this.prependVertical(3);
      document.getElementById(primaryId)?.remove();
      this.end('vertical');
      await settle();
      const afterPrimary = this.measureVertical(primaryId);
      const afterNext = this.measureVertical(nextId);
      const nextDrift =
        nextBefore.anchor && afterNext.anchor
          ? Math.abs(afterNext.anchor.relTop - nextBefore.anchor.relTop)
          : Number.POSITIVE_INFINITY;
      const passed =
        !!afterPrimary.anchor &&
        !afterPrimary.anchor.connected &&
        !!afterNext.anchor?.connected &&
        nextDrift <= 3;
      const report: ScenarioReport = {
        name,
        passed,
        message: `primary ${primaryId} removed; next surviving ${nextId} drift=${nextDrift.toFixed(2)}px`,
        metrics: { before: prepared.before, after: afterNext },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Next surviving anchor used' : 'Delete fallback failed');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runRatioScenario() {
    const name = 'ratio-fallback';
    try {
      const prepared = await this.prepareVertical(200);
      const before = prepared.before;
      const viewport = getViewport(osVertical);
      const maxBefore = viewport.scrollHeight - viewport.clientHeight;
      const ratio = before.scroll.y / Math.max(1, maxBefore);
      this.begin('vertical');
      this.prependVertical(8);
      // Remove every original block (all recorded old nodes).
      Array.from(verticalTarget.querySelectorAll<HTMLElement>('[data-block]')).forEach((el) =>
        el.remove()
      );
      this.end('vertical');
      await settle();
      const after = this.measureVertical();
      const maxAfter = viewport.scrollHeight - viewport.clientHeight;
      const expected = ratio * maxAfter;
      const drift = Math.abs(after.scroll.y - expected);
      const passed = maxAfter > 200 && drift <= 3;
      const report: ScenarioReport = {
        name,
        passed,
        message: `ratio=${ratio.toFixed(3)} actual=${after.scroll.y.toFixed(0)} expected=${expected.toFixed(0)} drift=${drift.toFixed(1)}px`,
        metrics: { before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Ratio fallback applied' : 'Ratio fallback failed');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runInterruptScenario() {
    const name = 'user-interrupt';
    try {
      const prepared = await this.prepareVertical(264);
      this.begin('vertical');
      this.prependVertical(4);
      // Simulate an active user scroll while the transaction is open.
      this.simulateUserScrollVertical(620);
      await wait(40);
      this.end('vertical');
      await settle();
      const after = this.measureVertical(prepared.anchorId);
      const passed = Math.abs(after.scroll.y - 620) <= 4;
      const report: ScenarioReport = {
        name,
        passed,
        message: `user scroll kept at y=${after.scroll.y.toFixed(0)}`,
        metrics: { before: prepared.before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Auto restore aborted by user scroll' : 'Interrupt failed');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runNestedScenario() {
    const name = 'nested';
    try {
      const prepared = await this.prepareVertical(264);
      this.begin('vertical', true);
      this.prependVertical(2);
      this.end('vertical', true); // inner end: no commit yet
      this.prependVertical(2);
      this.end('vertical'); // outer end: single commit
      await settle();
      const after = this.measureVertical(prepared.anchorId);
      const drift =
        prepared.before.anchor && after.anchor
          ? Math.abs(after.anchor.relTop - prepared.before.anchor.relTop)
          : Number.POSITIVE_INFINITY;
      const passed = drift <= 2;
      const report: ScenarioReport = {
        name,
        passed,
        message: `nested commit drift=${drift.toFixed(2)}px`,
        metrics: { before: prepared.before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Nested transaction committed once' : 'Nested commit failed');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runRtlScenario() {
    const name = 'rtl-horizontal';
    try {
      const prepared = await this.prepareRtl(-220);
      this.begin('rtl');
      this.prependRtl(3);
      this.end('rtl');
      await settle();
      const after = this.measureRtl(prepared.anchorId);
      const drift =
        prepared.before.anchor && after.anchor
          ? Math.abs(after.anchor.relLeft - prepared.before.anchor.relLeft)
          : Number.POSITIVE_INFINITY;
      const passed = drift <= 3;
      const report: ScenarioReport = {
        name,
        passed,
        message: `rtl anchor=${prepared.anchorId} drift=${drift.toFixed(2)}px scrollX=${after.scroll.x.toFixed(0)} dir=${after.direction}`,
        metrics: { before: prepared.before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'RTL horizontal anchor restored' : 'RTL anchor drift');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },

  async runComboScenario() {
    const name = 'combo';
    try {
      const prepared = await this.prepareVertical(300);
      this.begin('vertical');
      this.prependVertical(3, true);
      // Delayed image sizing happens while the transaction is open.
      const imageGrow = this.growDelayedImage();
      await wait(150);
      // A manual scroll happens concurrently with the delayed resize.
      const scrollElement = getScrollElement(osVertical);
      const box = verticalTarget.getBoundingClientRect();
      void box;
      this.simulateUserScrollVertical(
        Math.min(760, scrollElement.scrollHeight - scrollElement.clientHeight)
      );
      await imageGrow;
      this.end('vertical');
      await settle(3, 150);
      const after = this.measureVertical(prepared.anchorId);
      const passed = after.scroll.y > 400;
      const report: ScenarioReport = {
        name,
        passed,
        message: `combo committed with user scroll y=${after.scroll.y.toFixed(0)} (interrupt honored)`,
        metrics: { before: prepared.before, after },
      };
      writeOutput([`[${name}] ${passed ? 'PASS' : 'FAIL'} ${report.message}`]);
      setStatus(passed ? 'Combo scenario stable' : 'Combo scenario failed');
      return report;
    } catch (error) {
      return { name, passed: false, message: String(error) };
    }
  },
};

window.__cu = harness;

const wireButton = (id: string, runner: () => Promise<ScenarioReport>) => {
  document.getElementById(id)?.addEventListener('click', () => {
    void runner();
  });
};

wireButton('btn-anchor', () => harness.runAnchorScenario());
wireButton('btn-bottom', () => harness.runBottomScenario());
wireButton('btn-delete', () => harness.runDeleteScenario());
wireButton('btn-ratio', () => harness.runRatioScenario());
wireButton('btn-interrupt', () => harness.runInterruptScenario());
wireButton('btn-nested', () => harness.runNestedScenario());
wireButton('btn-rtl', () => harness.runRtlScenario());
wireButton('btn-combo', () => harness.runComboScenario());

setStatus('ready - use the buttons or the Playwright tests');
