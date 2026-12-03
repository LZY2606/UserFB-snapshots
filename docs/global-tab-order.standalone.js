// Standalone native-browser demo for the opt-in `globalTabOrder` mode.
// Bundled with esbuild into `global-tab-order.bundle.js` (tabbable included),
// so `global-tab-order.html` can be opened directly from the filesystem.
import { createFocusTrap } from '../index.js';

const panelA = document.getElementById('panel-a');
const panelB = document.getElementById('panel-b');
const logEl = document.getElementById('focus-log');
const statusEl = document.getElementById('trap-status');

// An open shadow root containing a shadow-only button and two named slots that
// project light-DOM buttons living inside panel A. This exercises tabbable's
// combined shadow/slot traversal and deduplication.
class GlobalOrderSlotHost extends HTMLElement {
  constructor() {
    super();
    const shadowRoot = this.attachShadow({ mode: 'open' });
    shadowRoot.innerHTML = `
      <style>
        :host { display: block; margin: 0.75rem 0; padding: 0.6rem;
          border: 1px dashed #8a6d3b; border-radius: 8px; background: #fcf8e3; }
        .slot-row { display: flex; flex-wrap: wrap; gap: 0.4rem; margin-top: 0.4rem; }
        .slot-label { font-size: 0.75rem; color: #8a6d3b; font-weight: 700; }
      </style>
      <button id="shadow-only" type="button" tabindex="1">shadow-only button</button>
      <div class="slot-row">
        <span class="slot-label">slot-a →</span>
        <slot name="slot-a"></slot>
      </div>
      <div class="slot-row">
        <span class="slot-label">slot-b →</span>
        <slot name="slot-b"></slot>
      </div>
    `;
  }
}

if (!customElements.get('global-order-slot-host')) {
  customElements.define('global-order-slot-host', GlobalOrderSlotHost);
}

// The toolbar controls live outside the two trapped panels (they are demo
// chrome, not candidates), so allow outside clicks to reach them. Keyboard
// navigation is still fully owned by the trap and bounded to the panels.
const trap = createFocusTrap([panelA, panelB], {
  globalTabOrder: true,
  allowOutsideClick: true,
  delayInitialFocus: false,
  onActivate: () => {
    statusEl.textContent =
      'trap active — Tab / Shift+Tab navigate the global sequence';
    statusEl.className = 'status is-active';
    log('— trap activated —');
  },
  onDeactivate: () => {
    statusEl.textContent = 'trap inactive';
    statusEl.className = 'status';
    log('— trap deactivated —');
  },
});

function log(message) {
  const line = document.createElement('li');
  line.textContent = message;
  logEl.prepend(line);
  while (logEl.children.length > 24) {
    logEl.removeChild(logEl.lastChild);
  }
}

function describeNode(node) {
  if (!node) return '(nothing)';
  if (node.id) return `#${node.id}`;
  const text = (node.textContent || '').trim().replace(/\s+/g, ' ');
  return text ? `"${text.slice(0, 28)}"` : node.tagName.toLowerCase();
}

// Record the focus trail inside the two panels (including nodes reached through
//  an open ShadowRoot / slot projection).
document.addEventListener('focusin', (event) => {
  const path =
    typeof event.composedPath === 'function' ? event.composedPath() : [];
  const inside = path.includes(panelA) || path.includes(panelB);
  if (!inside) {
    return;
  }
  const target = path[0] || event.target;
  const tabIndex =
    typeof target.getAttribute === 'function'
      ? target.getAttribute('tabindex')
      : null;
  log(
    `focus → ${describeNode(target)}${tabIndex !== null ? ` [tabindex=${tabIndex}]` : ''}`
  );
});

document.getElementById('activate-trap').addEventListener('click', () => {
  trap.activate();
});
document.getElementById('deactivate-trap').addEventListener('click', () => {
  trap.deactivate({ returnFocus: false });
});

// Slot rearrangement: swap the slot assignments of the two slotted buttons.
document.getElementById('rearrange-slots').addEventListener('click', () => {
  const slot1 = document.getElementById('slot-1');
  const slot2 = document.getElementById('slot-2');
  const slot1NowA = slot1.getAttribute('slot') === 'slot-a';
  slot1.setAttribute('slot', slot1NowA ? 'slot-b' : 'slot-a');
  slot2.setAttribute(
    'slot',
    slot2.getAttribute('slot') === 'slot-a' ? 'slot-b' : 'slot-a'
  );
  log('slots rearranged — next Tab uses the new combined tree order');
});

// Temporarily remove every candidate, then restore the original markup.
const panelsSnapshot = [panelA.innerHTML, panelB.innerHTML];
document.getElementById('remove-candidates').addEventListener('click', () => {
  panelA.innerHTML = '';
  panelB.innerHTML = '';
  log('all candidates removed — navigation round sees an empty set');
});
document.getElementById('restore-candidates').addEventListener('click', () => {
  panelA.innerHTML = panelsSnapshot[0];
  panelB.innerHTML = panelsSnapshot[1];
  log('candidates restored — navigation recomputes the effective set');
});

// Mutate a button's tabindex between key presses to show per-round recomputation.
document.getElementById('bump-tabindex').addEventListener('click', (event) => {
  const button = document.getElementById('a-default');
  const current = button.getAttribute('tabindex');
  if (current === null) {
    button.setAttribute('tabindex', '5');
    event.currentTarget.textContent = 'reset #a-default tabindex';
    log('#a-default changed to tabindex=5 — it now leads the positive group');
  } else {
    button.removeAttribute('tabindex');
    event.currentTarget.textContent = 'give #a-default tabindex=5';
    log('#a-default tabindex removed — back in the tabindex=0 group');
  }
});
