/* Browser-side verification scenario for focus-trap globalTabOrder mode.
 * Runs in headless Chrome against the bundled index.js (global `SeedAPI`).
 * Writes PASS/FAIL lines plus a final BROWSER_CHECK_OK/FAIL marker into #out.
 */
(function () {
  'use strict';

  const results = [];
  let failureCount = 0;

  function record(passed, message) {
    results.push((passed ? 'PASS' : 'FAIL') + ' — ' + message);
    if (!passed) failureCount += 1;
  }

  function assertEqual(actual, expected, message) {
    const isArray = Array.isArray(actual) || Array.isArray(expected);
    const same = isArray
      ? JSON.stringify(actual) === JSON.stringify(expected)
      : actual === expected;
    record(
      same,
      message +
        ' [got ' +
        JSON.stringify(actual) +
        ', expected ' +
        JSON.stringify(expected) +
        ']'
    );
  }

  function assertTruthy(value, message) {
    record(Boolean(value), message + (value ? '' : ' [falsy]'));
  }

  const tick = (ms) => new Promise((resolve) => setTimeout(resolve, ms || 40));

  function innermostActive(root) {
    const active = (root || document).activeElement;
    if (active && active.shadowRoot && active.shadowRoot.activeElement) {
      return innermostActive(active.shadowRoot);
    }
    return active;
  }

  function pressTab(shiftKey) {
    const target = innermostActive() || document.body;
    const event = new KeyboardEvent('keydown', {
      key: 'Tab',
      code: 'Tab',
      keyCode: 9,
      which: 9,
      shiftKey: Boolean(shiftKey),
      bubbles: true,
      cancelable: true,
      composed: true,
    });
    target.dispatchEvent(event);
    return event;
  }

  const focusedId = () => (innermostActive() && innermostActive().id) || null;

  function tabCycle(count, shift) {
    const ids = [];
    for (let i = 0; i < count; i += 1) {
      pressTab(shift);
      ids.push(focusedId());
    }
    return ids;
  }

  const fixtureRoot = document.createElement('div');
  fixtureRoot.id = 'fixtures';
  document.body.appendChild(fixtureRoot);

  function setFixture(html) {
    fixtureRoot.innerHTML = html;
  }

  function cleanupTraps(traps) {
    traps.forEach((trap) => {
      try {
        trap.deactivate({ returnFocus: false });
      } catch (error) {
        /* already gone */
      }
    });
    fixtureRoot.innerHTML = '';
  }

  async function scenarioGlobalOrder() {
    const traps = [];
    setFixture(`
      <section id="b-panel-a">
        <button id="b-a-t2" tabindex="2">A2</button>
        <button id="b-a-t1-first" tabindex="1">A1f</button>
        <button id="b-a-t1-second" tabindex="1">A1s</button>
        <button id="b-a-zero">A0</button>
      </section>
      <section id="b-middle">
        <button id="b-mid-t1" tabindex="1">M1</button>
        <button id="b-mid-zero">M0</button>
      </section>
      <section id="b-panel-b">
        <button id="b-b-t1" tabindex="1">B1</button>
        <button id="b-b-t2" tabindex="2">B2</button>
        <button id="b-b-zero">B0</button>
      </section>
    `);

    const trap = SeedAPI.createFocusTrap(
      [
        document.getElementById('b-panel-a'),
        document.getElementById('b-panel-b'),
      ],
      { globalTabOrder: true, delayInitialFocus: false }
    );
    traps.push(trap);
    trap.activate();

    const expected = [
      'b-a-t1-first',
      'b-a-t1-second',
      'b-b-t1',
      'b-a-t2',
      'b-b-t2',
      'b-a-zero',
      'b-b-zero',
    ];

    assertEqual(
      focusedId(),
      expected[0],
      'global order: initial focus is sequence head'
    );
    assertEqual(
      tabCycle(expected.length),
      expected.slice(1).concat(expected[0]),
      'global order: forward Tab cycle with wrap inside panels'
    );
    const secondCycle = tabCycle(expected.length);
    assertEqual(
      secondCycle,
      expected.slice(1).concat(expected[0]),
      'global order: second cycle stable'
    );
    secondCycle.forEach((id) => {
      record(
        !id.startsWith('b-mid'),
        'global order: middle content never visited (' + id + ')'
      );
      record(
        Boolean(document.getElementById(id).closest('#b-panel-a, #b-panel-b')),
        'global order: visited node ' + id + ' belongs to a panel'
      );
    });
    assertTruthy(
      !document.getElementById('b-mid-t1').matches(':focus'),
      'middle positive button not focused'
    );

    pressTab(true);
    assertEqual(
      focusedId(),
      expected[expected.length - 1],
      'shift+tab from head wraps to sequence tail'
    );
    assertEqual(
      tabCycle(expected.length - 1, true),
      expected
        .slice(0, -1)
        .reverse()
        .concat(expected[0])
        .slice(0, expected.length - 1),
      'global order: Shift+Tab reverse sequence'
    );

    cleanupTraps(traps);
  }

  async function scenarioTies() {
    const traps = [];
    setFixture(`
      <section id="t-panel-a">
        <button id="t-a-2-first" tabindex="2">A2f</button>
        <button id="t-a-2-second" tabindex="2">A2s</button>
        <button id="t-a-1" tabindex="1">A1</button>
        <button id="t-a-zero">A0</button>
      </section>
      <section id="t-panel-b">
        <button id="t-b-2" tabindex="2">B2</button>
        <button id="t-b-1" tabindex="1">B1</button>
        <button id="t-b-zero">B0</button>
      </section>
      <button id="t-middle" tabindex="1">mid</button>
    `);

    const trap = SeedAPI.createFocusTrap(
      [
        document.getElementById('t-panel-a'),
        document.getElementById('t-panel-b'),
      ],
      { globalTabOrder: true, delayInitialFocus: false }
    );
    traps.push(trap);
    trap.activate();

    const expected = [
      't-a-1',
      't-b-1',
      't-a-2-first',
      't-a-2-second',
      't-b-2',
      't-a-zero',
      't-b-zero',
    ];
    assertEqual(focusedId(), expected[0], 'ties: initial head');
    assertEqual(
      tabCycle(expected.length),
      expected.slice(1).concat(expected[0]),
      'ties: value then container then tree order'
    );
    pressTab(true);
    assertEqual(focusedId(), 't-b-zero', 'ties: shift+tab wraps to last');
    assertEqual(
      tabCycle(3, true),
      ['t-a-zero', 't-b-2', 't-a-2-second'],
      'ties: reverse tie order'
    );

    cleanupTraps(traps);
  }

  async function scenarioSlots() {
    const traps = [];
    class SlotHost extends HTMLElement {
      constructor() {
        super();
        const root = this.attachShadow({ mode: 'open' });
        root.innerHTML =
          '<button id="s-shadow-only" tabindex="1">shadow</button>' +
          '<div><slot name="slot-a"></slot></div>' +
          '<div><slot name="slot-b"></slot></div>';
      }
    }
    if (!customElements.get('browser-slot-host')) {
      customElements.define('browser-slot-host', SlotHost);
    }

    setFixture(`
      <section id="s-panel-a">
        <browser-slot-host id="s-host">
          <button id="s-1" slot="slot-a" tabindex="1">1</button>
          <button id="s-2" slot="slot-b" tabindex="1">2</button>
          <button id="s-3" slot="slot-a" tabindex="1">3</button>
        </browser-slot-host>
        <button id="s-light-a" tabindex="1">lightA</button>
      </section>
      <section id="s-panel-b">
        <button id="s-light-b" tabindex="1">lightB</button>
      </section>
    `);

    const panelA = document.getElementById('s-panel-a');
    const panelB = document.getElementById('s-panel-b');
    const host = document.getElementById('s-host');

    const trap = SeedAPI.createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions: { getShadowRoot: true },
    });
    traps.push(trap);
    trap.activate();

    const initial = [
      's-shadow-only',
      's-1',
      's-3',
      's-2',
      's-light-a',
      's-light-b',
    ];
    assertEqual(
      focusedId(),
      's-shadow-only',
      'slots: shadow+slot combined order head'
    );
    const cycle = tabCycle(initial.length);
    assertEqual(
      cycle,
      initial.slice(1).concat('s-shadow-only'),
      'slots: full cycle order'
    );
    assertEqual(
      new Set(cycle).size,
      initial.length,
      'slots: no duplicate candidates in cycle'
    );

    // Rearrange slot assignment (swap s-1 and s-2 slot names).
    document.getElementById('s-1').setAttribute('slot', 'slot-b');
    document.getElementById('s-2').setAttribute('slot', 'slot-a');
    await tick();
    document.getElementById('s-2').focus();
    assertEqual(
      tabCycle(5),
      ['s-3', 's-1', 's-light-a', 's-light-b', 's-shadow-only'],
      'slots: rearrangement changes combined order'
    );

    // Reorder light DOM nodes.
    host.insertBefore(
      document.getElementById('s-3'),
      document.getElementById('s-2')
    );
    await tick();
    document.getElementById('s-3').focus();
    assertEqual(
      tabCycle(2),
      ['s-2', 's-1'],
      'slots: light-DOM reorder reflected'
    );

    // Duplicate container argument -> dedup.
    trap.deactivate({ returnFocus: false });
    traps.pop();
    document.getElementById('s-1').blur();
    const dupTrap = SeedAPI.createFocusTrap([panelA, panelA], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions: { getShadowRoot: true },
    });
    traps.push(dupTrap);
    dupTrap.activate();
    assertEqual(
      focusedId(),
      's-shadow-only',
      'dedup: doubled container starts at head'
    );
    const dupCycle = tabCycle(5);
    assertEqual(
      dupCycle,
      ['s-3', 's-2', 's-1', 's-light-a', 's-shadow-only'],
      'dedup: doubled container yields one unique sequence'
    );
    assertEqual(new Set(dupCycle).size, 5, 'dedup: no repeated nodes');

    cleanupTraps(traps);
  }

  async function scenarioRecovery() {
    const traps = [];
    setFixture(`
      <section id="r-panel-a">
        <button id="r-a1">A1</button><button id="r-a2">A2</button><button id="r-a3">A3</button>
      </section>
      <button id="r-middle">middle</button>
      <section id="r-panel-b">
        <button id="r-b1">B1</button><button id="r-b2">B2</button><button id="r-b3">B3</button>
      </section>
    `);

    const panelA = document.getElementById('r-panel-a');
    const panelB = document.getElementById('r-panel-b');
    const middle = document.getElementById('r-middle');

    const trap = SeedAPI.createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
    });
    traps.push(trap);
    trap.activate();
    assertEqual(focusedId(), 'r-a1', 'recovery: initial');
    tabCycle(2);
    assertEqual(focusedId(), 'r-a3', 'recovery: reached r-a3');

    panelA.innerHTML = '';
    panelB.innerHTML = '';
    await tick(120);

    record(
      trap.active === true,
      'recovery: trap stays active after all removed'
    );
    record(
      !middle.matches(':focus'),
      'recovery: middle not focused while empty'
    );

    let threw = false;
    try {
      pressTab();
      await tick(40);
    } catch (error) {
      threw = true;
    }
    record(!threw, 'recovery: Tab on empty set does not throw');
    record(
      trap.active === true,
      'recovery: still active after empty-round Tab'
    );
    record(
      !middle.matches(':focus'),
      'recovery: empty-round Tab does not escape to middle'
    );

    panelA.innerHTML =
      '<button id="r-a1">A1n</button><button id="r-a2">A2n</button><button id="r-a3">A3n</button>';
    panelB.innerHTML =
      '<button id="r-b1">B1n</button><button id="r-b2">B2n</button><button id="r-b3">B3n</button>';
    await tick(120);

    pressTab();
    assertEqual(
      focusedId(),
      'r-a1',
      'recovery: restored set re-enters at sequence head'
    );
    assertEqual(
      tabCycle(5),
      ['r-a2', 'r-a3', 'r-b1', 'r-b2', 'r-b3'],
      'recovery: full sequence works after restore'
    );
    pressTab();
    assertEqual(focusedId(), 'r-a1', 'recovery: wrap after restore');

    // Disable-all variant.
    trap.deactivate({ returnFocus: false });
    traps.pop();
    const trap2 = SeedAPI.createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
    });
    traps.push(trap2);
    trap2.activate();
    assertEqual(focusedId(), 'r-a1', 'recovery(disable): initial');
    fixtureRoot
      .querySelectorAll('#r-panel-a button, #r-panel-b button')
      .forEach((button) => {
        button.disabled = true;
      });
    await tick(60);
    threw = false;
    try {
      pressTab();
    } catch (error) {
      threw = true;
    }
    record(!threw, 'recovery(disable): Tab with all disabled does not throw');
    record(!middle.matches(':focus'), 'recovery(disable): no escape to middle');
    fixtureRoot
      .querySelectorAll('#r-panel-a button, #r-panel-b button')
      .forEach((button) => {
        button.disabled = false;
      });
    await tick(60);
    document.getElementById('r-a2').focus();
    pressTab();
    assertEqual(
      focusedId(),
      'r-a3',
      'recovery(disable): navigation resumes after re-enable'
    );

    cleanupTraps(traps);
  }

  async function scenarioEffectiveSet() {
    const traps = [];
    setFixture(`
      <section id="e-panel-a">
        <button id="e-a1">A1</button><button id="e-a2">A2</button><button id="e-a3">A3</button>
      </section>
      <button id="e-middle">mid</button>
      <section id="e-panel-b">
        <button id="e-b1">B1</button><button id="e-b2">B2</button>
      </section>
    `);

    const trap = SeedAPI.createFocusTrap(
      [
        document.getElementById('e-panel-a'),
        document.getElementById('e-panel-b'),
      ],
      { globalTabOrder: true, delayInitialFocus: false }
    );
    traps.push(trap);
    trap.activate();

    assertEqual(focusedId(), 'e-a1', 'effective: initial');
    pressTab();
    assertEqual(focusedId(), 'e-a2', 'effective: first tab');

    document.getElementById('e-a3').disabled = true;
    pressTab();
    assertEqual(
      focusedId(),
      'e-b1',
      'effective: disabled node skipped this round'
    );

    const a3 = document.getElementById('e-a3');
    a3.disabled = false;
    a3.setAttribute('tabindex', '3');
    pressTab();
    assertEqual(focusedId(), 'e-b2', 'effective: tab-index change step 1');
    pressTab();
    assertEqual(
      focusedId(),
      'e-a3',
      'effective: changed tabindex reorders sequence (wrap to new head)'
    );

    document.getElementById('e-b2').remove();
    pressTab();
    assertEqual(focusedId(), 'e-a1', 'effective: removed node shrinks set');
    assertEqual(
      tabCycle(3),
      ['e-a2', 'e-b1', 'e-a3'],
      'effective: cycle after removal'
    );
    record(
      !document.getElementById('e-middle').matches(':focus'),
      'effective: middle never focused'
    );

    cleanupTraps(traps);
  }

  async function scenarioReentry() {
    const traps = [];
    setFixture(`
      <section id="f-panel-a">
        <button id="f-a-t1" tabindex="1">A1</button>
        <button id="f-a-zero">A0</button>
      </section>
      <section id="f-middle">
        <button id="f-mid-zero">middle</button>
      </section>
      <section id="f-panel-b">
        <button id="f-b-zero">B0</button>
      </section>
    `);

    const panelA = document.getElementById('f-panel-a');
    const trap = SeedAPI.createFocusTrap(
      [panelA, document.getElementById('f-panel-b')],
      { globalTabOrder: true, delayInitialFocus: false }
    );
    traps.push(trap);
    trap.activate();
    assertEqual(focusedId(), 'f-a-t1', 'reentry: initial head (positive)');

    panelA.tabIndex = -1;
    panelA.focus();
    assertEqual(focusedId(), 'f-panel-a', 'reentry: container itself focused');
    pressTab();
    assertEqual(
      focusedId(),
      'f-a-t1',
      'reentry: Tab from non-candidate enters at head'
    );

    panelA.focus();
    pressTab(true);
    assertEqual(
      focusedId(),
      'f-b-zero',
      'reentry: Shift+Tab from non-candidate enters at tail'
    );

    document.getElementById('f-mid-zero').focus();
    await tick(80);
    record(
      !document.getElementById('f-mid-zero').matches(':focus'),
      'reentry: outside focus pulled back'
    );
    record(
      ['f-a-t1', 'f-a-zero', 'f-b-zero'].includes(focusedId()),
      'reentry: recovered node is in global sequence (' + focusedId() + ')'
    );

    cleanupTraps(traps);
  }

  async function scenarioDefaultMode() {
    const traps = [];
    setFixture(`
      <section id="d-panel-a"><button id="d-a" tabindex="1">A</button></section>
      <section id="d-panel-b"><button id="d-b" tabindex="1">B</button></section>
    `);
    const a = document.getElementById('d-panel-a');
    const b = document.getElementById('d-panel-b');

    const legacy = SeedAPI.createFocusTrap([a, b], {
      delayInitialFocus: false,
    });
    let threw = false;
    try {
      legacy.activate();
    } catch (error) {
      threw =
        /Positive tabindexes are only supported in single-container focus-traps/.test(
          error.message
        );
    }
    record(
      threw,
      'default mode: multi-container positive tabindex still throws'
    );
    try {
      legacy.deactivate({ returnFocus: false });
    } catch (error) {
      /* noop */
    }

    const aliasTrap = SeedAPI.createFocusTrap([a, b], {
      crossContainerTabOrder: true,
      delayInitialFocus: false,
    });
    traps.push(aliasTrap);
    aliasTrap.activate();
    assertEqual(
      focusedId(),
      'd-a',
      'alias: crossContainerTabOrder enables mode'
    );
    pressTab();
    assertEqual(focusedId(), 'd-b', 'alias: container order navigation');
    pressTab();
    assertEqual(focusedId(), 'd-a', 'alias: wrap');

    cleanupTraps(traps);
  }

  async function main() {
    try {
      await scenarioGlobalOrder();
      await scenarioTies();
      await scenarioSlots();
      await scenarioRecovery();
      await scenarioEffectiveSet();
      await scenarioReentry();
      await scenarioDefaultMode();
    } catch (error) {
      results.push(
        'FAIL — scenario runner threw: ' +
          (error && error.stack ? error.stack : error)
      );
      failureCount += 1;
    }

    const marker =
      failureCount === 0 ? 'BROWSER_CHECK_OK' : 'BROWSER_CHECK_FAIL';
    const pre = document.createElement('pre');
    pre.id = 'browser-check-output';
    pre.textContent =
      results.join('\n') + '\n' + marker + ' failures=' + failureCount;
    document.body.appendChild(pre);
    // Also expose for manual inspection.
    window.__browserCheck = { marker, failureCount, results };
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', main);
  } else {
    main();
  }
})();
