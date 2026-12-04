import { playwrightRollup } from '@~local/playwright-tooling';
import { test, expect } from '@playwright/test';

playwrightRollup();

const drift = (before: any, after: any, axis: 'relTop' | 'relLeft') =>
  Math.abs((after?.anchor?.[axis] ?? Number.POSITIVE_INFINITY) - (before?.anchor?.[axis] ?? 0));

test.describe('ContentUpdate explicit scroll anchoring', () => {
  test('restores the first visible anchor after prepending blocks', async ({ page }) => {
    const pageErrors: Error[] = [];
    page.on('pageerror', (error) => pageErrors.push(error));

    const prepared = await page.evaluate(async () => {
      return await (window as any).__cu.prepareVertical(264);
    });
    expect(prepared.anchorId).toBe('block-2');
    expect(Math.abs(prepared.before.anchor.relTop)).toBeLessThanOrEqual(2);

    await page.evaluate(() => (window as any).__cu.begin('vertical'));
    const prependedIds = await page.evaluate(() => (window as any).__cu.prependVertical(4));
    expect(prependedIds).toHaveLength(4);
    await page.evaluate(() => (window as any).__cu.end('vertical'));

    const after = await page.evaluate(
      (id: string) => (window as any).__cu.measureVertical(id),
      prepared.anchorId
    );

    // The recorded anchor keeps its exact visual position relative to the viewport.
    expect(drift(prepared.before, after, 'relTop')).toBeLessThanOrEqual(2);
    expect(after.anchor.connected).toBe(true);

    // The custom vertical scrollbar reflects the restored scroll position:
    // either the `--os-scroll-percent` custom property drives the handle
    // (CSS transform path) or the handle is visually offset inside its track
    // (ScrollTimeline / transform path).
    await page.waitForTimeout(60);
    const scrollbarState = await page.evaluate(() => {
      const scrollbar = document.querySelector(
        '#panel .os-scrollbar-vertical'
      ) as HTMLElement | null;
      const track = scrollbar?.querySelector('.os-scrollbar-track') as HTMLElement | null;
      const handle = scrollbar?.querySelector('.os-scrollbar-handle') as HTMLElement | null;
      if (!scrollbar || !track || !handle) {
        return null;
      }
      const percentVar =
        scrollbar.style.getPropertyValue('--os-scroll-percent') ||
        getComputedStyle(scrollbar).getPropertyValue('--os-scroll-percent');
      const trackRect = track.getBoundingClientRect();
      const handleRect = handle.getBoundingClientRect();
      return {
        percentVar,
        handleTravel: handleRect.top - trackRect.top,
        travelRange: trackRect.height - handleRect.height,
      };
    });
    expect(scrollbarState).not.toBeNull();
    const percent = parseFloat(scrollbarState!.percentVar);
    const movedByVariable = Number.isFinite(percent) && percent > 0.02 && percent < 0.98;
    const movedByPosition =
      scrollbarState!.handleTravel > 4 &&
      scrollbarState!.handleTravel < scrollbarState!.travelRange + 4;
    expect(movedByVariable || movedByPosition).toBe(true);

    expect(pageErrors).toEqual([]);
  });

  test('keeps following the bottom when the user was pinned to the end', async ({ page }) => {
    const report = await page.evaluate(async () => {
      return await (window as any).__cu.runBottomScenario();
    });
    expect(report.passed, report.message).toBe(true);
    expect(report.metrics?.after.scroll.y).toBeGreaterThan(report.metrics!.before.scroll.y + 100);
  });

  test('does not pull a middle reader to the bottom', async ({ page }) => {
    const prepared = await page.evaluate(async () => {
      return await (window as any).__cu.prepareVertical(264);
    });

    await page.evaluate(() => (window as any).__cu.begin('vertical'));
    await page.evaluate(() => (window as any).__cu.prependVertical(5));
    await page.evaluate(() => (window as any).__cu.end('vertical'));

    const after = await page.evaluate(
      (id: string) => (window as any).__cu.measureVertical(id),
      prepared.anchorId
    );
    const maxScroll = await page.evaluate(() => {
      const vp = document.querySelector('#panel')!;
      const viewport = vp.querySelector('[data-overlayscrollbars-viewport]') as HTMLElement;
      return viewport.scrollHeight - viewport.clientHeight;
    });

    expect(drift(prepared.before, after, 'relTop')).toBeLessThanOrEqual(2);
    // The restored position stays in the middle of the panel, not at the end.
    expect(after.scroll.y).toBeLessThan(maxScroll - 80);
  });

  test('uses the next surviving old node when the anchor is deleted', async ({ page }) => {
    const result = await page.evaluate(async () => {
      const harness = (window as any).__cu;
      const prepared = await harness.prepareVertical(264);
      const primaryId = prepared.anchorId as string;
      // The controller walks the recorded old-node chain forward from the
      // primary anchor, so the expected fallback is the next block sibling.
      const primaryEl = document.getElementById(primaryId);
      const nextBlock = (
        primaryEl?.nextElementSibling?.matches('[data-block]')
          ? primaryEl.nextElementSibling
          : primaryEl?.parentElement?.querySelector(`[data-block]:not(#${primaryId})`)
      ) as HTMLElement;
      const nextId = nextBlock.id;
      const nextBefore = harness.measureVertical(nextId);

      harness.begin('vertical');
      harness.prependVertical(3);
      document.getElementById(primaryId)?.remove();
      harness.end('vertical');
      await new Promise((resolve) => setTimeout(resolve, 80));

      const primaryAfter = harness.measureVertical(primaryId);
      const nextAfter = harness.measureVertical(nextId);
      return {
        primaryId,
        nextId,
        primaryConnected: primaryAfter.anchor?.connected,
        nextConnected: nextAfter.anchor?.connected,
        nextDrift: Math.abs(nextAfter.anchor.relTop - nextBefore.anchor.relTop),
        nextRelAfter: nextAfter.anchor?.relTop,
      };
    });

    expect(result.primaryConnected).toBe(false);
    expect(result.nextConnected).toBe(true);
    // The next surviving old node is restored to its own recorded visual position.
    expect(result.nextDrift).toBeLessThanOrEqual(3);
  });

  test('falls back to the original scroll ratio when all old nodes are removed', async ({
    page,
  }) => {
    const result = await page.evaluate(async () => {
      const harness = (window as any).__cu;
      const prepared = await harness.prepareVertical(200);
      const before = prepared.before;
      const viewport = document.querySelector(
        '#panel [data-overlayscrollbars-viewport]'
      ) as HTMLElement;
      const maxBefore = viewport.scrollHeight - viewport.clientHeight;
      const ratio = before.scroll.y / Math.max(1, maxBefore);

      harness.begin('vertical');
      harness.prependVertical(8);
      Array.from(document.querySelectorAll('#panel [data-block]')).forEach((el) => el.remove());
      harness.end('vertical');
      await new Promise((resolve) => setTimeout(resolve, 80));

      const after = harness.measureVertical();
      const maxAfter = viewport.scrollHeight - viewport.clientHeight;
      const expected = ratio * maxAfter;
      return { ratio, actual: after.scroll.y, expected, maxAfter };
    });

    expect(result.maxAfter).toBeGreaterThan(200);
    expect(Math.abs(result.actual - result.expected)).toBeLessThanOrEqual(3);
  });

  test('aborts restoration when the user scrolls during the transaction', async ({ page }) => {
    const prepared = await page.evaluate(async () => {
      return await (window as any).__cu.prepareVertical(264);
    });

    await page.evaluate(() => (window as any).__cu.begin('vertical'));
    await page.evaluate(() => (window as any).__cu.prependVertical(4));

    // Real trusted wheel input over the panel while the transaction is open.
    const box = await page.locator('#panel').boundingBox();
    expect(box).not.toBeNull();
    await page.mouse.move(box!.x + box!.width / 2, box!.y + 140);
    await page.mouse.wheel(0, 320);
    await page.waitForTimeout(250);

    const userScroll = await page.evaluate(() => (window as any).__cu.measureVertical().scroll.y);
    expect(userScroll).toBeGreaterThan(420);

    await page.evaluate(() => (window as any).__cu.end('vertical'));
    await page.waitForTimeout(150);

    const after = await page.evaluate(
      (id: string) => (window as any).__cu.measureVertical(id),
      prepared.anchorId
    );

    // The user's scroll position is preserved and the anchor is not yanked back.
    expect(Math.abs(after.scroll.y - userScroll)).toBeLessThanOrEqual(4);
    expect(Math.abs(after.scroll.y - 264)).toBeGreaterThan(120);
  });

  test('commits nested transactions only at the outermost end', async ({ page }) => {
    const report = await page.evaluate(async () => {
      return await (window as any).__cu.runNestedScenario();
    });
    expect(report.passed, report.message).toBe(true);
  });

  test('restores RTL horizontal scroll with the same visible-position rule', async ({ page }) => {
    const prepared = await page.evaluate(async () => {
      return await (window as any).__cu.prepareRtl(-220);
    });
    expect(prepared.anchorId).toBeTruthy();

    await page.evaluate(() => (window as any).__cu.begin('rtl'));
    const ids = await page.evaluate(() => (window as any).__cu.prependRtl(3));
    expect(ids).toHaveLength(3);
    await page.evaluate(() => (window as any).__cu.end('rtl'));
    await page.waitForTimeout(80);

    const after = await page.evaluate(
      (id: string) => (window as any).__cu.measureRtl(id),
      prepared.anchorId
    );

    expect(after.anchor?.connected).toBe(true);
    expect(drift(prepared.before, after, 'relLeft')).toBeLessThanOrEqual(3);
  });

  test('handles delayed image growth and a font switch inside one transaction', async ({
    page,
  }) => {
    const prepared = await page.evaluate(async () => {
      return await (window as any).__cu.prepareVertical(264);
    });

    await page.evaluate(() => (window as any).__cu.begin('vertical'));
    await page.evaluate(() => (window as any).__cu.prependVertical(3, true));
    // A font switch changes the metrics (and heights) of every block.
    await page.evaluate(() => {
      document.querySelector('#panel')?.classList.add('font-switched');
    });
    // Let the delayed image resize (transition + observer update) settle inside
    // the transaction before the single outermost commit.
    await page.evaluate(async () => {
      await (window as any).__cu.growDelayedImage();
    });
    await page.evaluate(() => (window as any).__cu.end('vertical'));
    await page.waitForTimeout(120);

    const after = await page.evaluate(
      (id: string) => (window as any).__cu.measureVertical(id),
      prepared.anchorId
    );

    expect(drift(prepared.before, after, 'relTop')).toBeLessThanOrEqual(3);
  });

  test('combines top insertion, delayed image sizing and concurrent manual scroll', async ({
    page,
  }) => {
    const pageErrors: Error[] = [];
    page.on('pageerror', (error) => pageErrors.push(error));

    await page.evaluate(async () => {
      await (window as any).__cu.prepareVertical(300);
      (window as any).__cu.begin('vertical');
      (window as any).__cu.prependVertical(3, true);
      (window as any).__cu.triggerDelayedImageGrow();
    });

    // Let the delayed image resize and the observer update start, then scroll
    // manually while the transaction is still open.
    await page.waitForTimeout(120);
    const box = await page.locator('#panel').boundingBox();
    await page.mouse.move(box!.x + box!.width / 2, box!.y + 160);
    await page.mouse.wheel(0, 260);
    await page.waitForTimeout(260);

    const userScroll = await page.evaluate(() => (window as any).__cu.measureVertical().scroll.y);

    await page.evaluate(() => (window as any).__cu.end('vertical'));
    await page.waitForTimeout(200);

    const after = await page.evaluate(() => (window as any).__cu.measureVertical());
    expect(Math.abs(after.scroll.y - userScroll)).toBeLessThanOrEqual(4);
    expect(after.scroll.y).toBeGreaterThan(380);
    expect(pageErrors).toEqual([]);
  });
});
