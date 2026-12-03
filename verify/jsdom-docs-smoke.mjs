// Loads the built native-browser demo pages in jsdom and drives the bundled
// focus-trap through Tab cycles. This is a lightweight integration check of
// the shipped demo bundles (the Jest suite covers the library behavior in
// depth; verify/run-browser-check.mjs covers real headless Chrome where the
// sandbox permits Unix sockets).
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { JSDOM, VirtualConsole } from 'jsdom';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(__dirname, '..');

let failures = 0;
const check = (condition, message, extra) => {
  console.log(
    `${condition ? 'PASS' : 'FAIL'} — ${message}${extra ? ` [${extra}]` : ''}`
  );
  if (!condition) failures += 1;
};

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function loadPage(relativeFile) {
  const errors = [];
  const virtualConsole = new VirtualConsole();
  virtualConsole.on('jsdomError', (error) =>
    errors.push(error && error.message ? error.message : String(error))
  );
  virtualConsole.on('error', (...args) => errors.push(args.join(' ')));

  const dom = await JSDOM.fromFile(path.join(root, relativeFile), {
    runScripts: 'dangerously',
    resources: 'usable',
    pretendToBeVisual: true,
    virtualConsole,
  });

  // jsdom has no layout: tabbable's default 'full' display check relies on
  // getClientRects(); give every element a non-zero rect so the built demos
  // (which use the default display check, as in a real browser) see candidates.
  dom.window.Element.prototype.getClientRects = function () {
    return [
      {
        x: 0,
        y: 0,
        width: 10,
        height: 10,
        top: 0,
        left: 0,
        right: 10,
        bottom: 10,
      },
    ];
  };
  dom.window.Element.prototype.getBoundingClientRect = function () {
    return {
      x: 0,
      y: 0,
      width: 10,
      height: 10,
      top: 0,
      left: 0,
      right: 10,
      bottom: 10,
    };
  };

  // Wait for the dynamically loaded bundle to define the demo's custom element.
  const readySelector = relativeFile.endsWith('global-tab-order.html')
    ? 'global-order-slot-host'
    : 'gto-slot-host';
  for (let i = 0; i < 100; i += 1) {
    if (dom.window.customElements.get(readySelector)) {
      break;
    }
    await sleep(50);
  }
  await sleep(100);
  return { dom, errors };
}

function pressTab(window, shift) {
  const doc = window.document;
  let target = doc.activeElement;
  if (target && target.shadowRoot && target.shadowRoot.activeElement) {
    target = target.shadowRoot.activeElement;
  }
  const event = new window.KeyboardEvent('keydown', {
    key: 'Tab',
    code: 'Tab',
    keyCode: 9,
    shiftKey: Boolean(shift),
    bubbles: true,
    cancelable: true,
    composed: true,
  });
  (target || doc.body).dispatchEvent(event);
}

function innermostId(window) {
  let active = window.document.activeElement;
  while (active?.shadowRoot?.activeElement) {
    active = active.shadowRoot.activeElement;
  }
  return active?.id || null;
}

function cycle(window, count, shift) {
  const ids = [];
  for (let i = 0; i < count; i += 1) {
    pressTab(window, shift);
    ids.push(innermostId(window));
  }
  return ids;
}

// ---- Standalone page (docs/global-tab-order.html + esbuild bundle) ----
{
  const { dom, errors } = await loadPage('docs/global-tab-order.html');
  const { window } = dom;
  const doc = window.document;

  check(
    window.customElements.get('global-order-slot-host'),
    'standalone demo: slot host custom element upgraded'
  );

  doc.getElementById('activate-trap').click();
  await sleep(50);
  check(
    doc.activeElement?.id === 'a-t1-first',
    'standalone: activation focuses global head',
    doc.activeElement?.id
  );

  const expected = [
    'a-t1-first',
    'a-t1-second',
    'shadow-only',
    'slot-1',
    'slot-3',
    'slot-2',
    'b-t1',
    'a-t2',
    'b-t2',
    'a-default',
    'b-link',
    'b-default',
  ];
  const visited = cycle(window, expected.length);
  check(
    JSON.stringify(visited) ===
      JSON.stringify(expected.slice(1).concat('a-t1-first')),
    'standalone: full forward global cycle',
    visited.join(',')
  );

  pressTab(window, true);
  check(
    doc.activeElement?.id === 'b-default',
    'standalone: shift+tab wraps to tail',
    doc.activeElement?.id
  );

  doc.getElementById('rearrange-slots').click();
  await sleep(50);
  // Swapping slot assignments changes the combined tree order; a full 12-press
  //  cycle (from the outside control focus or the previous tail, both re-enter
  //  at the head/wrap) visits the rearranged sequence exactly once.
  const rearrangedExpected = [
    'a-t1-first',
    'a-t1-second',
    'shadow-only',
    'slot-2',
    'slot-3',
    'slot-1',
    'b-t1',
    'a-t2',
    'b-t2',
    'a-default',
    'b-link',
    'b-default',
  ];
  const afterRearrange = cycle(window, 12);
  check(
    JSON.stringify(afterRearrange) === JSON.stringify(rearrangedExpected),
    'standalone: rearrangement produces the new combined order',
    afterRearrange.join(',')
  );

  doc.getElementById('remove-candidates').click();
  await sleep(80);
  let threw = false;
  try {
    pressTab(window);
  } catch {
    threw = true;
  }
  check(!threw, 'standalone: Tab with all candidates removed does not throw');
  doc.getElementById('restore-candidates').click();
  await sleep(80);
  pressTab(window); // recomputes the restored effective set
  check(
    ['a-t1-first', 'a-t1-second'].includes(doc.activeElement?.id),
    'standalone: navigation recovers after restore',
    doc.activeElement?.id
  );

  const relevantErrors = errors.filter((message) =>
    /focus-trap|global-tab-order|SeedAPI|createFocusTrap/i.test(message)
  );
  check(
    relevantErrors.length === 0,
    'standalone: no library/bundle errors in jsdom',
    relevantErrors.join(' | ')
  );
  if (errors.length) {
    console.log(
      '  (standalone page console/jsdom errors, possibly unrelated):',
      errors.slice(0, 5).join(' | ')
    );
  }
  dom.window.close();
}

// ---- Main docs site page (docs/index.html + rollup demo-bundle) ----
{
  const { dom, errors } = await loadPage('docs/index.html');
  const { window } = dom;
  const doc = window.document;

  check(
    window.customElements.get('gto-slot-host'),
    'docs site: gto slot host upgraded (demo-bundle includes new module)'
  );

  const activate = doc.getElementById('activate-global-tab-order');
  check(Boolean(activate), 'docs site: global-tab-order section present');
  if (activate) {
    activate.click();
    await sleep(50);
    check(
      doc.activeElement?.id === 'gto-a-t1-first',
      'docs site: activation focuses gto global head',
      doc.activeElement?.id
    );

    const expected = [
      'gto-a-t1-first',
      'gto-a-t1-second',
      'gto-shadow-only',
      'gto-slot-1',
      'gto-slot-3',
      'gto-slot-2',
      'gto-b-t1',
      'gto-a-t2',
      'gto-b-t2',
      'gto-a-zero',
      'gto-b-zero',
    ];
    const visited = cycle(window, expected.length);
    check(
      JSON.stringify(visited) ===
        JSON.stringify(expected.slice(1).concat('gto-a-t1-first')),
      'docs site: gto full forward cycle matches global order',
      visited.join(',')
    );

    doc.getElementById('gto-remove-candidates').click();
    await sleep(80);
    let threw = false;
    try {
      pressTab(window);
    } catch {
      threw = true;
    }
    check(!threw, 'docs site: empty-set Tab does not throw');
    doc.getElementById('gto-restore-candidates').click();
    await sleep(80);
  }

  const relevantErrors = errors.filter((message) =>
    /global-tab-order|gto-|createFocusTrap/i.test(message)
  );
  check(
    relevantErrors.length === 0,
    'docs site: no errors from the new demo module',
    relevantErrors.join(' | ')
  );
  if (errors.length) {
    console.log('  (docs page jsdom errors, first 8):');
    errors
      .slice(0, 8)
      .forEach((message) => console.log('    -', message.slice(0, 300)));
  }
  dom.window.close();
}

console.log(
  failures === 0
    ? 'JSDOM_DEMO_SMOKE_OK'
    : `JSDOM_DEMO_SMOKE_FAIL failures=${failures}`
);
process.exit(failures === 0 ? 0 : 1);
