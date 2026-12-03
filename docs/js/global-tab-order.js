const { createFocusTrap } = require('../../index');

// Demo for the opt-in `globalTabOrder: true` mode: one trap spans two
// non-adjacent panels (Panel A, then middle page content, then Panel B) and
// navigates a single globally ordered candidate sequence.
module.exports = () => {
  const panelA = document.getElementById('gto-panel-a');
  const panelB = document.getElementById('gto-panel-b');
  if (!panelA || !panelB) {
    return;
  }

  class GtoSlotHost extends HTMLElement {
    constructor() {
      super();
      const shadowRoot = this.attachShadow({ mode: 'open' });
      shadowRoot.innerHTML = `
        <button id="gto-shadow-only" type="button" tabindex="1">shadow-only</button>
        <div class="gto-slot-row"><span>slot-a →</span><slot name="slot-a"></slot></div>
        <div class="gto-slot-row"><span>slot-b →</span><slot name="slot-b"></slot></div>
      `;
    }
  }

  if (!customElements.get('gto-slot-host')) {
    customElements.define('gto-slot-host', GtoSlotHost);
  }

  const logEl = document.getElementById('gto-log');
  const statusEl = document.getElementById('gto-status');
  const snapshot = [panelA.innerHTML, panelB.innerHTML];

  const log = (message) => {
    if (!logEl) {
      return;
    }
    const line = document.createElement('li');
    line.textContent = message;
    logEl.prepend(line);
    while (logEl.children.length > 20) {
      logEl.removeChild(logEl.lastChild);
    }
  };

  const describeNode = (node) => {
    if (!node) {
      return '(nothing)';
    }
    if (node.id) {
      return `#${node.id}`;
    }
    const text = (node.textContent || '').trim().replace(/\s+/g, ' ');
    return text ? `"${text.slice(0, 24)}"` : node.tagName.toLowerCase();
  };

  // The toolbar buttons (activate/deactivate/mutations) live outside the two
  //  trapped panels as demo chrome; allow outside clicks so they stay usable
  //  while the trap is active. Tab navigation remains bounded to the panels.
  const focusTrap = createFocusTrap([panelA, panelB], {
    globalTabOrder: true,
    allowOutsideClick: true,
    onActivate: () => {
      statusEl.textContent = 'active — Tab / Shift+Tab use the global sequence';
      statusEl.classList.add('is-active');
      log('— trap activated —');
    },
    onDeactivate: () => {
      statusEl.textContent = 'inactive';
      statusEl.classList.remove('is-active');
      log('— trap deactivated —');
    },
  });

  document
    .getElementById('activate-global-tab-order')
    .addEventListener('click', focusTrap.activate);
  document
    .getElementById('deactivate-global-tab-order')
    .addEventListener('click', () =>
      focusTrap.deactivate({ returnFocus: false })
    );

  const rearrangeButton = document.getElementById('gto-rearrange-slots');
  if (rearrangeButton) {
    rearrangeButton.addEventListener('click', () => {
      const slot1 = document.getElementById('gto-slot-1');
      const slot2 = document.getElementById('gto-slot-2');
      if (!slot1 || !slot2) {
        return;
      }
      slot1.setAttribute(
        'slot',
        slot1.getAttribute('slot') === 'slot-a' ? 'slot-b' : 'slot-a'
      );
      slot2.setAttribute(
        'slot',
        slot2.getAttribute('slot') === 'slot-a' ? 'slot-b' : 'slot-a'
      );
      log('slots rearranged — next Tab follows the new combined tree order');
    });
  }

  const removeButton = document.getElementById('gto-remove-candidates');
  if (removeButton) {
    removeButton.addEventListener('click', () => {
      panelA.innerHTML = '';
      panelB.innerHTML = '';
      log('all candidates removed — the next round sees an empty set');
    });
  }

  const restoreButton = document.getElementById('gto-restore-candidates');
  if (restoreButton) {
    restoreButton.addEventListener('click', () => {
      panelA.innerHTML = snapshot[0];
      panelB.innerHTML = snapshot[1];
      log('candidates restored — navigation recomputes the effective set');
    });
  }

  // Focus trail across the two panels, including shadow/slot-projected nodes.
  document.addEventListener('focusin', (event) => {
    const path =
      typeof event.composedPath === 'function' ? event.composedPath() : [];
    if (!path.includes(panelA) && !path.includes(panelB)) {
      return;
    }
    const target = path[0] || event.target;
    const tabIndex =
      typeof target.getAttribute === 'function'
        ? target.getAttribute('tabindex')
        : null;
    log(
      `focus → ${describeNode(target)}${
        tabIndex !== null ? ` [tabindex=${tabIndex}]` : ''
      }`
    );
  });
};
