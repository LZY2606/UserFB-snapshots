import { waitFor } from '@testing-library/dom';
import { userEvent } from '@testing-library/user-event';

import { createFocusTrap } from '../../index';

// NOTE: in jest, the only display check that's expected to work is 'none' because
//  jsDom doesn't support the APIs needed to make the other modes work
const tabbableOptions = { displayCheck: 'none' };

/**
 * Creates a button with the given ID and, if specified, tabindex.
 * @param {string} id
 * @param {number} [tabindex]
 * @returns {HTMLButtonElement}
 */
const createButton = (id, tabindex) => {
  const button = document.createElement('button');
  button.id = id;
  button.textContent = id;
  if (tabindex !== undefined) {
    button.tabIndex = tabindex;
  }
  return button;
};

describe('globalTabOrder option', () => {
  let trap;

  afterEach(() => {
    trap?.deactivate({ returnFocus: false });
    trap = undefined;
  });

  /**
   * Renders two non-adjacent panels with page content (including a tabbable
   *  button) before, between, and after them, and activates a
   *  `globalTabOrder: true` trap on the two panels.
   * @param {Array<[string, number|undefined]>} panelAButtons ID/tabindex pairs.
   * @param {Array<[string, number|undefined]>} panelBButtons ID/tabindex pairs.
   * @param {Object} [options] Extra trap options.
   * @param {boolean} [options.panelsInReverseDomOrder] True to append panel B to
   *  the DOM __before__ panel A while still passing panel A first to the trap.
   * @param {Object} [trapOptions] Extra focus-trap options.
   * @returns {{ panelA: HTMLElement, panelB: HTMLElement, between: HTMLElement }}
   */
  const renderTwoPanelTrap = (
    panelAButtons,
    panelBButtons,
    { panelsInReverseDomOrder = false, ...trapOptions } = {}
  ) => {
    const panelA = document.createElement('div');
    panelA.id = 'panel-a';
    panelAButtons.forEach(([id, tabindex]) =>
      panelA.appendChild(createButton(id, tabindex))
    );

    const panelB = document.createElement('div');
    panelB.id = 'panel-b';
    panelBButtons.forEach(([id, tabindex]) =>
      panelB.appendChild(createButton(id, tabindex))
    );

    const before = createButton('before');
    const between = createButton('between');
    const after = createButton('after');

    document.body.appendChild(before);
    if (panelsInReverseDomOrder) {
      document.body.appendChild(panelB);
      document.body.appendChild(between);
      document.body.appendChild(panelA);
    } else {
      document.body.appendChild(panelA);
      document.body.appendChild(between);
      document.body.appendChild(panelB);
    }
    document.body.appendChild(after);

    trap = createFocusTrap([panelA, panelB], {
      delayInitialFocus: false,
      tabbableOptions,
      globalTabOrder: true,
      ...trapOptions,
    });
    trap.activate();

    return { panelA, panelB, between };
  };

  it('navigates two non-adjacent panels in global order, cycling within the panels', async () => {
    const { between } = renderTwoPanelTrap(
      [
        ['a1', 2],
        ['a2', 0],
      ],
      [
        ['b1', 1],
        ['b2', 0],
      ]
    );

    // global order: positive tabindexes ascending across both panels (b1, a1),
    //  then zero-tabindex nodes in container order (a2, b2)
    expect(document.getElementById('b1')).toHaveFocus(); // initial focus

    await userEvent.tab();
    expect(document.getElementById('a1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('a2')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('b2')).toHaveFocus();

    // wraps around to the first candidate: focus must not jump to the page
    //  content between (or around) the two panels
    await userEvent.tab();
    expect(document.getElementById('b1')).toHaveFocus();
    expect(between).not.toHaveFocus();

    // same set, backward
    await userEvent.tab({ shift: true });
    expect(document.getElementById('b2')).toHaveFocus();

    await userEvent.tab({ shift: true });
    expect(document.getElementById('a2')).toHaveFocus();

    await userEvent.tab({ shift: true });
    expect(document.getElementById('a1')).toHaveFocus();

    await userEvent.tab({ shift: true });
    expect(document.getElementById('b1')).toHaveFocus();
  });

  it('orders equal positive tabindexes by container order, then tree order within a container', async () => {
    // panel B is BEFORE panel A in the document, but panel A is given to the
    //  trap first: container order (not document order) must break the ties
    renderTwoPanelTrap(
      [
        ['a1', 1],
        ['a2', 1],
      ],
      [
        ['b1', 1],
        ['b2', 2],
      ],
      { panelsInReverseDomOrder: true }
    );

    // global order: a1, a2 (panel A first, tree order for the tie), b1, b2
    expect(document.getElementById('a1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('a2')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('b1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('b2')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('a1')).toHaveFocus();
  });

  it('re-enters the same candidate set from a non-candidate element inside the trap', async () => {
    const { panelA } = renderTwoPanelTrap(
      [
        ['a1', 2],
        ['a2', 0],
      ],
      [
        ['b1', 1],
        ['b2', 0],
      ]
    );

    // a focusable (tabindex=-1) but non-tabbable node between a1 and a2
    const nonCandidate = document.createElement('div');
    nonCandidate.id = 'non-candidate';
    nonCandidate.tabIndex = -1;
    panelA.insertBefore(nonCandidate, document.getElementById('a2'));

    nonCandidate.focus();
    expect(nonCandidate).toHaveFocus();

    // forward: next tabbable node after it in the merged order
    await userEvent.tab();
    expect(document.getElementById('a2')).toHaveFocus();

    nonCandidate.focus();

    // backward: previous tabbable node before it in the merged order
    await userEvent.tab({ shift: true });
    expect(document.getElementById('a1')).toHaveFocus();
  });

  it('decides focus from the candidate set that is valid at key press time', async () => {
    renderTwoPanelTrap(
      [
        ['a1', 2],
        ['a2', 0],
      ],
      [
        ['b1', 1],
        ['b2', 0],
      ]
    );

    const a1 = document.getElementById('a1');
    const a2 = document.getElementById('a2');

    // DISABLED: a1 is skipped once disabled, before the key is pressed
    expect(document.getElementById('b1')).toHaveFocus();
    a1.disabled = true;
    await userEvent.tab();
    expect(a2).toHaveFocus();
    a1.disabled = false;

    // REMOVED: a1 is skipped once removed from the DOM, before the key is pressed
    document.getElementById('b1').focus();
    a1.remove();
    await userEvent.tab();
    expect(a2).toHaveFocus();

    // RETABINDEXED: changing a2 to tabindex=1 puts it first in the set
    //  ([a2, b1, b2]), so tabbing from b1 now goes to b2, not a2
    a2.tabIndex = 1;
    document.getElementById('b1').focus();
    await userEvent.tab();
    expect(document.getElementById('b2')).toHaveFocus();
  });

  it('does not include nodes reachable from multiple containers more than once', async () => {
    // inner panel nested inside the outer panel: both contain the inner buttons
    const outer = document.createElement('div');
    outer.appendChild(createButton('o1', 0));

    const inner = document.createElement('div');
    inner.appendChild(createButton('i1', 1));
    inner.appendChild(createButton('i2', 0));
    outer.appendChild(inner);

    document.body.appendChild(outer);

    trap = createFocusTrap([outer, inner], {
      delayInitialFocus: false,
      tabbableOptions,
      globalTabOrder: true,
    });
    trap.activate();

    // de-duplicated global order: i1 (positive), o1, i2 (zero, first seen via
    //  the outer container)
    expect(document.getElementById('i1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('o1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('i2')).toHaveFocus();

    // wraps directly back to i1: i2 must not be visited twice per cycle
    await userEvent.tab();
    expect(document.getElementById('i1')).toHaveFocus();
  });

  it('recovers after all candidates temporarily disappear', async () => {
    const { panelA, panelB } = renderTwoPanelTrap([['a1', 0]], [['b1', 0]], {
      fallbackFocus: () => document.getElementById('fallback'),
    });

    // focusable but non-tabbable fallback node inside panel A
    const fallback = document.createElement('div');
    fallback.id = 'fallback';
    fallback.tabIndex = -1;
    panelA.insertBefore(fallback, document.getElementById('a1'));

    expect(document.getElementById('a1')).toHaveFocus();

    // remove ALL candidates: focus falls back to the configured fallback node
    const a1 = document.getElementById('a1');
    const b1 = document.getElementById('b1');
    a1.remove();
    b1.remove();

    await waitFor(() => expect(fallback).toHaveFocus());

    // tabbing while there are no candidates keeps focus on the fallback node
    await userEvent.tab();
    expect(fallback).toHaveFocus();

    // restore the candidates: the trap must recompute its set and resume
    //  normal navigation, re-entering it from the non-candidate fallback node
    panelA.appendChild(a1);
    panelB.appendChild(b1);

    await userEvent.tab();
    expect(document.getElementById('a1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('b1')).toHaveFocus();

    await userEvent.tab();
    expect(document.getElementById('a1')).toHaveFocus();
  });

  it('still throws for positive tabindexes in multiple containers without the option', () => {
    const panelA = document.createElement('div');
    panelA.appendChild(createButton('a1', 1));
    const panelB = document.createElement('div');
    panelB.appendChild(createButton('b1', 0));
    document.body.appendChild(panelA);
    document.body.appendChild(panelB);

    trap = createFocusTrap([panelA, panelB], {
      delayInitialFocus: false,
      tabbableOptions,
    });

    expect(() => trap.activate()).toThrow(
      /positive tabindexes are only supported in single-container focus-traps/i
    );
  });

  describe('with shadow DOM and slots', () => {
    const defineSlotHost = () => {
      if (customElements.get('gto-slot-host')) {
        return;
      }

      class SlotHost extends HTMLElement {
        constructor() {
          super();
          const shadowRoot = this.attachShadow({ mode: 'open' });
          // NOTE: the "second" slot comes first in the composed tree
          shadowRoot.innerHTML = `
            <slot name="second"></slot>
            <slot name="first"></slot>
          `;
        }
      }

      customElements.define('gto-slot-host', SlotHost);
    };

    it('uses composed tree order for slotted candidates and follows slot rearrangement', async () => {
      defineSlotHost();

      const panelA = document.createElement('div');
      const host = document.createElement('gto-slot-host');

      const s1 = createButton('s1', 1);
      s1.setAttribute('slot', 'first');
      const s2 = createButton('s2', 1);
      s2.setAttribute('slot', 'second');
      // light DOM order is s1, s2 -- the opposite of the composed tree order
      host.appendChild(s1);
      host.appendChild(s2);
      panelA.appendChild(host);

      const panelB = document.createElement('div');
      panelB.appendChild(createButton('b1', 1));

      document.body.appendChild(panelA);
      document.body.appendChild(panelB);

      trap = createFocusTrap([panelA, panelB], {
        delayInitialFocus: false,
        tabbableOptions: { ...tabbableOptions, getShadowRoot: true },
        globalTabOrder: true,
      });
      trap.activate();

      // equal positive tabindexes: composed tree order wins within panel A
      //  (slot "second" precedes slot "first"), so s2 comes before s1, and
      //  each slotted candidate appears exactly once
      expect(s2).toHaveFocus();

      await userEvent.tab();
      expect(s1).toHaveFocus();

      await userEvent.tab();
      expect(document.getElementById('b1')).toHaveFocus();

      await userEvent.tab();
      expect(s2).toHaveFocus();

      // rearrange the slots so that "first" now precedes "second" in the
      //  composed tree
      const shadowRoot = host.shadowRoot;
      const firstSlot = shadowRoot.querySelector('slot[name="first"]');
      const secondSlot = shadowRoot.querySelector('slot[name="second"]');
      firstSlot.name = 'second';
      secondSlot.name = 'first';

      // the next key press must use the rearranged order ([s1, s2, b1]):
      //  from b1, tab wraps to s1
      document.getElementById('b1').focus();
      await userEvent.tab();
      expect(s1).toHaveFocus();

      await userEvent.tab();
      expect(s2).toHaveFocus();

      await userEvent.tab();
      expect(document.getElementById('b1')).toHaveFocus();
    });
  });
});
