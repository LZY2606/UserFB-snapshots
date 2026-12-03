import { waitFor } from '@testing-library/dom';

import { createFocusTrap } from '../../index';

// NOTE: in jest/jsdom the only display check that's expected to work is 'none'
//  because jsDom doesn't lay out the page; the real-browser demo/harness covers
//  the default 'full' check.
const tabbableOptions = { displayCheck: 'none' };

/**
 * Returns the innermost element that currently has focus, recursing into open
 * shadow roots (mirrors focus-trap's own active-element resolution).
 * @returns {Element|null}
 */
const getInnermostActiveElement = (root = document) => {
  const activeElement = root.activeElement;
  if (activeElement?.shadowRoot?.activeElement) {
    return getInnermostActiveElement(activeElement.shadowRoot);
  }
  return activeElement;
};

/**
 * Dispatches a real (composed, cancelable) Tab keydown on the focused element.
 * The trap's capture-phase document listener handles it and moves focus
 * synchronously, so the focused id can be read immediately after dispatch.
 * @param {boolean} [shiftKey]
 * @returns {KeyboardEvent}
 */
const pressTab = (shiftKey = false) => {
  const target = getInnermostActiveElement() || document.body;
  const event = new KeyboardEvent('keydown', {
    key: 'Tab',
    code: 'Tab',
    keyCode: 9,
    which: 9,
    shiftKey,
    bubbles: true,
    cancelable: true,
    composed: true,
  });
  target.dispatchEvent(event);
  return event;
};

const focusedId = () => getInnermostActiveElement()?.id || null;

const tick = () => new Promise((resolve) => setTimeout(resolve, 0));

/**
 * Presses Tab `count` times and returns the focused id after every press.
 * @param {number} count
 * @param {boolean} [shift]
 * @returns {Array<string|null>}
 */
const tabSequence = (count, shift = false) => {
  const ids = [];
  for (let i = 0; i < count; i += 1) {
    pressTab(shift);
    ids.push(focusedId());
  }
  return ids;
};

/**
 * Builds two non-adjacent panels with page content (including focusable nodes
 * and positive tabindexes) between them. The middle content must never become
 * part of the trap's sequence.
 * @returns {{ panelA: HTMLElement, panelB: HTMLElement, middle: HTMLElement, ids: Object<string, HTMLElement> }}
 */
const renderTwoNonAdjacentPanels = () => {
  document.body.innerHTML = `
    <main id="page">
      <section id="panel-a" class="panel" aria-label="Panel A">
        <button id="a-t2" tabindex="2">A tabindex 2</button>
        <button id="a-t1-first" tabindex="1">A tabindex 1 first</button>
        <button id="a-t1-second" tabindex="1">A tabindex 1 second</button>
        <button id="a-zero">A default</button>
      </section>
      <section id="middle-content" class="middle">
        <button id="middle-t1" tabindex="1">MIDDLE positive 1</button>
        <button id="middle-zero">MIDDLE default</button>
      </section>
      <section id="panel-b" class="panel" aria-label="Panel B">
        <button id="b-t1" tabindex="1">B tabindex 1</button>
        <button id="b-t2" tabindex="2">B tabindex 2</button>
        <button id="b-zero">B default</button>
      </section>
    </main>
  `;

  const ids = {};
  document.querySelectorAll('[id]').forEach((el) => {
    ids[el.id] = el;
  });

  return {
    panelA: document.getElementById('panel-a'),
    panelB: document.getElementById('panel-b'),
    middle: document.getElementById('middle-content'),
    ids,
  };
};

describe('globalTabOrder mode', () => {
  let trap;

  afterEach(() => {
    trap?.deactivate({ returnFocus: false });
    trap = undefined;
    document.body.innerHTML = '';
  });

  it('orders two non-adjacent containers as one global sequence and never reaches middle content', () => {
    const { panelA, panelB } = renderTwoNonAdjacentPanels();

    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();

    // Positive tabindex first by value; equal values use container order then
    // tree order inside the container; tabindex=0 nodes come last.
    const expectedForward = [
      'a-t1-first',
      'a-t1-second',
      'b-t1',
      'a-t2',
      'b-t2',
      'a-zero',
      'b-zero',
    ];

    // Activation starts at the first node of the global sequence.
    expect(focusedId()).toBe(expectedForward[0]);

    // One full forward cycle, including wrap from the last panel-B node back to
    // the first panel-A node.
    expect(tabSequence(expectedForward.length)).toEqual(
      expectedForward.slice(1).concat(expectedForward[0])
    );

    // A second cycle repeats the same sequence: every visited node belongs to
    //  one of the two panels; the middle page content (even its positive
    //  tabindex button) is never visited.
    const allVisited = tabSequence(expectedForward.length);
    expect(allVisited).toEqual(
      expectedForward.slice(1).concat(expectedForward[0])
    );
    allVisited.forEach((id) => {
      expect(id).not.toMatch(/^middle/);
      expect(
        document.getElementById(id)?.closest('#panel-a, #panel-b')
      ).not.toBeNull();
    });
    expect(document.getElementById('middle-t1')).not.toHaveFocus();
    expect(document.getElementById('middle-zero')).not.toHaveFocus();

    // Shift+Tab walks the same sequence in reverse and wraps at the boundaries
    // inside the two panels.
    expect(pressTab(true).defaultPrevented).toBe(true);
    expect(focusedId()).toBe(expectedForward[expectedForward.length - 1]);
    expect(tabSequence(expectedForward.length - 1, true)).toEqual(
      expectedForward
        .slice(0, -1)
        .reverse()
        .concat(expectedForward[0])
        .slice(0, expectedForward.length - 1)
    );
  });

  it('breaks equal positive tabindex ties by container order and within-container tree order', () => {
    document.body.innerHTML = `
      <section id="tie-panel-a">
        <button id="a-t2-first" tabindex="2">A t2 first (DOM first)</button>
        <button id="a-t2-second" tabindex="2">A t2 second (DOM second)</button>
        <button id="a-t1" tabindex="1">A t1</button>
        <button id="a-zero">A zero</button>
      </section>
      <section id="tie-panel-b">
        <button id="b-t2" tabindex="2">B t2</button>
        <button id="b-t1" tabindex="1">B t1</button>
        <button id="b-zero">B zero</button>
      </section>
      <button id="tie-middle" tabindex="1">middle</button>
    `;

    const panelA = document.getElementById('tie-panel-a');
    const panelB = document.getElementById('tie-panel-b');

    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();

    // t=1: A's node (container 0) before B's, regardless of DOM position of
    //  the t=2 nodes; t=2: A's two nodes in tree order, then B's; then zeros.
    const expected = [
      'a-t1',
      'b-t1',
      'a-t2-first',
      'a-t2-second',
      'b-t2',
      'a-zero',
      'b-zero',
    ];

    expect(focusedId()).toBe(expected[0]);
    expect(tabSequence(expected.length)).toEqual(
      expected.slice(1).concat(expected[0])
    );

    // Reverse from the first node wraps to the last (B zero), then walks back.
    pressTab(true);
    expect(focusedId()).toBe('b-zero');
    expect(tabSequence(3, true)).toEqual(['a-zero', 'b-t2', 'a-t2-second']);
  });

  it('handles open ShadowRoot and slot rearrangement without duplicate candidates', async () => {
    class GlobalSlotHost extends HTMLElement {
      constructor() {
        super();
        const shadowRoot = this.attachShadow({ mode: 'open' });
        shadowRoot.innerHTML = `
          <button id="shadow-only" tabindex="1">shadow only</button>
          <div class="slot-wrap">
            <slot name="slot-a"></slot>
            <slot name="slot-b"></slot>
          </div>
        `;
      }
    }
    if (!customElements.get('global-slot-host')) {
      customElements.define('global-slot-host', GlobalSlotHost);
    }

    document.body.innerHTML = `
      <section id="slot-panel-a">
        <global-slot-host id="slot-host">
          <button id="slot-1" slot="slot-a" tabindex="1">slotted 1</button>
          <button id="slot-2" slot="slot-b" tabindex="1">slotted 2</button>
          <button id="slot-3" slot="slot-a" tabindex="1">slotted 3</button>
        </global-slot-host>
        <button id="light-a" tabindex="1">light A sibling</button>
      </section>
      <section id="slot-panel-b">
        <button id="light-b" tabindex="1">light B</button>
      </section>
    `;

    const panelA = document.getElementById('slot-panel-a');
    const panelB = document.getElementById('slot-panel-b');
    const host = document.getElementById('slot-host');
    const shadowOnly = host.shadowRoot.getElementById('shadow-only');

    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions: { ...tabbableOptions, getShadowRoot: true },
    });
    trap.activate();

    // All candidates share tabindex=1, so the order is container order plus
    //  tabbable's combined tree traversal: shadow-internal button, then the
    //  first slot's assigned nodes (tree order), the second slot's assigned
    //  node, the light-DOM sibling after the host, then panel B.
    const initialSequence = [
      'shadow-only',
      'slot-1',
      'slot-3',
      'slot-2',
      'light-a',
      'light-b',
    ];

    expect(focusedId()).toBe('shadow-only');
    expect(shadowOnly).toBeInstanceOf(HTMLElement);

    // A full cycle visits every candidate exactly once: no duplicates.
    const cycle = tabSequence(initialSequence.length);
    expect(cycle).toEqual(initialSequence.slice(1).concat('shadow-only'));
    const visitedInCycle = new Set(cycle);
    expect(visitedInCycle.size).toBe(initialSequence.length);

    // Rearrange slot assignment: swap the slot names of slot-1 and slot-2.
    //  Named-slot assigned nodes follow light-DOM tree order within each slot,
    //  and the shadow's slot order is unchanged, so the combined order changes.
    document.getElementById('slot-1').setAttribute('slot', 'slot-b');
    document.getElementById('slot-2').setAttribute('slot', 'slot-a');
    await tick();

    document.getElementById('slot-2').focus();
    const afterSwap = tabSequence(initialSequence.length - 1);
    expect(afterSwap).toEqual([
      'slot-3', // slot-a assigned tree order: slot-2, slot-3 -> from slot-2 next is slot-3
      'slot-1', // slot-b now holds slot-1
      'light-a',
      'light-b',
      'shadow-only', // wrap to the first combined-tree node
    ]);

    // Rearrange again by moving a slotted node in light-DOM tree order.
    const slot3 = document.getElementById('slot-3');
    const slot2 = document.getElementById('slot-2');
    host.insertBefore(slot3, slot2);
    await tick();

    slot3.focus();
    expect(tabSequence(2)).toEqual(['slot-2', 'slot-1']);

    // Passing the same container twice must not duplicate candidates. Deactivate
    //  first so blurring the current node is not pulled back into the old trap.
    trap.deactivate({ returnFocus: false });
    document.getElementById('slot-1').blur();
    trap = createFocusTrap([panelA, panelA], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions: { ...tabbableOptions, getShadowRoot: true },
    });
    trap.activate();
    // The rearranged panel-A-only sequence is [shadow-only, slot-3, slot-2,
    //  slot-1, light-a]; doubling the container does not double any node.
    expect(focusedId()).toBe('shadow-only');
    const duplicateCycle = tabSequence(5);
    expect(duplicateCycle).toEqual([
      'slot-3',
      'slot-2',
      'slot-1',
      'light-a',
      'shadow-only',
    ]);
    expect(new Set(duplicateCycle).size).toBe(5);
  });

  it('recovers navigation after all candidates temporarily disappear and return', async () => {
    document.body.innerHTML = `
      <section id="recovery-panel-a">
        <button id="rec-a1">A1</button>
        <button id="rec-a2">A2</button>
        <button id="rec-a3">A3</button>
      </section>
      <button id="rec-middle">middle content</button>
      <section id="recovery-panel-b">
        <button id="rec-b1">B1</button>
        <button id="rec-b2">B2</button>
        <button id="rec-b3">B3</button>
      </section>
    `;

    const panelA = document.getElementById('recovery-panel-a');
    const panelB = document.getElementById('recovery-panel-b');
    const middle = document.getElementById('rec-middle');

    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();

    expect(focusedId()).toBe('rec-a1');
    tabSequence(2); // a1 -> a2 -> a3
    expect(focusedId()).toBe('rec-a3');

    // All candidates vanish at once (the focused node is removed too).
    panelA.innerHTML = '';
    panelB.innerHTML = '';
    await tick(); // let the MutationObserver recovery run

    expect(trap.active).toBe(true);
    expect(middle).not.toHaveFocus();

    // Pressing Tab while the effective set is empty must not throw and must
    //  not let focus escape to the middle page content.
    expect(() => pressTab()).not.toThrow();
    await tick();
    expect(trap.active).toBe(true);
    expect(middle).not.toHaveFocus();

    // Candidates come back (fresh nodes). The next navigation round rebuilds
    //  the effective set and the global sequence works again.
    panelA.innerHTML = `
      <button id="rec-a1">A1 new</button>
      <button id="rec-a2">A2 new</button>
      <button id="rec-a3">A3 new</button>
    `;
    panelB.innerHTML = `
      <button id="rec-b1">B1 new</button>
      <button id="rec-b2">B2 new</button>
      <button id="rec-b3">B3 new</button>
    `;
    await tick();

    pressTab(); // re-entry from the non-candidate/body anchor -> first candidate
    expect(focusedId()).toBe('rec-a1');
    expect(tabSequence(5)).toEqual([
      'rec-a2',
      'rec-a3',
      'rec-b1',
      'rec-b2',
      'rec-b3',
    ]);
    pressTab(); // wrap
    expect(focusedId()).toBe('rec-a1');

    // The same recovery holds when candidates are disabled rather than removed.
    trap.deactivate({ returnFocus: false });
    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();
    expect(focusedId()).toBe('rec-a1');

    document
      .querySelectorAll('#recovery-panel-a button, #recovery-panel-b button')
      .forEach((button) => {
        button.disabled = true;
      });
    await tick();
    expect(() => pressTab()).not.toThrow();
    expect(middle).not.toHaveFocus();

    document
      .querySelectorAll('#recovery-panel-a button, #recovery-panel-b button')
      .forEach((button) => {
        button.disabled = false;
      });
    await tick();
    document.getElementById('rec-a2').focus();
    pressTab();
    expect(focusedId()).toBe('rec-a3');
  });

  it('decides each navigation round from the current effective set (disabled/removed/tabindex)', () => {
    document.body.innerHTML = `
      <section id="live-panel-a">
        <button id="live-a1">A1</button>
        <button id="live-a2">A2</button>
        <button id="live-a3">A3</button>
      </section>
      <button id="live-middle">middle</button>
      <section id="live-panel-b">
        <button id="live-b1">B1</button>
        <button id="live-b2">B2</button>
      </section>
    `;

    const panelA = document.getElementById('live-panel-a');
    const panelB = document.getElementById('live-panel-b');

    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();

    expect(focusedId()).toBe('live-a1');
    pressTab();
    expect(focusedId()).toBe('live-a2');

    // A button is disabled before the next key is handled: the disabled node
    //  is excluded from this round's set and navigation crosses to panel B.
    document.getElementById('live-a3').disabled = true;
    pressTab();
    expect(focusedId()).toBe('live-b1');
    expect(document.getElementById('live-a3')).toBeDisabled();

    // Re-enable and give the node a positive tabindex: the rebuilt global order
    //  puts it first, and the wrap from the last zero node lands on it.
    const a3 = document.getElementById('live-a3');
    a3.disabled = false;
    a3.setAttribute('tabindex', '3');

    pressTab(); // from live-b1 -> live-b2
    expect(focusedId()).toBe('live-b2');
    pressTab(); // wrap -> the newly positive live-a3 (global first)
    expect(focusedId()).toBe('live-a3');

    // Removing another candidate shrinks the sequence for the next round.
    document.getElementById('live-b2').remove();
    pressTab(); // from live-a3 -> live-a1
    expect(focusedId()).toBe('live-a1');
    expect(tabSequence(3)).toEqual(['live-a2', 'live-b1', 'live-a3']);

    expect(document.getElementById('live-middle')).not.toHaveFocus();
  });

  it('uses the same sequence when re-entering from a non-candidate element', async () => {
    const { panelA, panelB, ids } = renderTwoNonAdjacentPanels();

    trap = createFocusTrap([panelA, panelB], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();

    const first = 'a-t1-first';
    const last = 'b-zero';
    expect(focusedId()).toBe(first);

    // Focus the panel container itself (a non-tabbable, tabindex-less container
    //  in this setup is not a candidate): Tab re-enters at the sequence start.
    panelA.tabIndex = -1;
    panelA.focus();
    expect(focusedId()).toBe('panel-a');
    pressTab();
    expect(focusedId()).toBe(first);

    // Shift+Tab from the same non-candidate anchors at the sequence end.
    panelA.focus();
    pressTab(true);
    expect(focusedId()).toBe(last);

    // Programmatic focus escaping to the middle page content triggers the
    //  focusin recovery, which pulls focus back into the same global sequence.
    ids['middle-zero'].focus();
    await waitFor(() => expect(ids['middle-zero']).not.toHaveFocus());
    expect([
      first,
      last,
      'a-t1-second',
      'b-t1',
      'a-t2',
      'b-t2',
      'a-zero',
    ]).toContain(focusedId());
    expect(focusedId()).not.toMatch(/^middle/);
  });

  it('keeps the legacy rules in default mode and accepts the mode via its option', () => {
    // Default mode (globalTabOrder unset): the multi-container positive
    //  tabindex restriction and its error are preserved.
    const a = document.createElement('section');
    const buttonA = document.createElement('button');
    buttonA.id = 'legacy-a';
    buttonA.setAttribute('tabindex', '1');
    a.appendChild(buttonA);

    const b = document.createElement('section');
    const buttonB = document.createElement('button');
    buttonB.id = 'legacy-b';
    buttonB.setAttribute('tabindex', '1');
    b.appendChild(buttonB);

    document.body.appendChild(a);
    document.body.appendChild(b);

    const legacyTrap = createFocusTrap([a, b], {
      delayInitialFocus: false,
      tabbableOptions,
    });
    expect(() => legacyTrap.activate()).toThrow(
      /Positive tabindexes are only supported in single-container focus-traps/
    );
    legacyTrap.deactivate({ returnFocus: false });

    // The same layout works when the explicit opt-in is enabled via the
    //  documented option name.
    trap = createFocusTrap([a, b], {
      globalTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();
    // Equal tabindex, container order -> A then B.
    expect(focusedId()).toBe('legacy-a');
    pressTab();
    expect(focusedId()).toBe('legacy-b');
    pressTab();
    expect(focusedId()).toBe('legacy-a');
  });

  it('also accepts the crossContainerTabOrder alias', () => {
    const panel = document.createElement('section');
    panel.innerHTML =
      '<button id="alias-1">1</button><button id="alias-2">2</button>';
    document.body.appendChild(panel);

    trap = createFocusTrap(panel, {
      crossContainerTabOrder: true,
      delayInitialFocus: false,
      tabbableOptions,
    });
    trap.activate();
    expect(focusedId()).toBe('alias-1');
    pressTab();
    expect(focusedId()).toBe('alias-2');
  });
});
