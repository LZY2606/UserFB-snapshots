import { Window } from './vendor/node_modules/happy-dom/lib/index.js';
import HTMLElementBase from './vendor/node_modules/happy-dom/lib/nodes/html-element/HTMLElement.js';

// DOM events, element trees and focus are provided by Happy DOM. It has no
// browser layout engine; geometry here is only explicit pixel fixture sizes.
export function createDOM() {
  const window = new Window({ url: 'http://localhost/' });
  const { document } = window;
  for (const name of ['window', 'document', 'HTMLElement', 'Element', 'Node',
    'CustomEvent', 'KeyboardEvent', 'MouseEvent', 'Event', 'AbortController']) {
    globalThis[name] = name === 'window' ? window : name === 'document' ? document : window[name];
  }
  globalThis.getComputedStyle = window.getComputedStyle.bind(window);
  Object.defineProperty(HTMLElementBase.prototype, 'offsetHeight', {
    configurable: true, get() { return Number.parseFloat(this.style.height) || 0; }
  });
  let serial = 0;
  const frames = new Map();
  window.requestAnimationFrame = fn => { frames.set(++serial, fn); return serial; };
  window.cancelAnimationFrame = id => frames.delete(id);
  globalThis.requestAnimationFrame = window.requestAnimationFrame;
  globalThis.cancelAnimationFrame = window.cancelAnimationFrame;
  return {
    window, document,
    frame() {
      const batch = [...frames];
      for (const [id, fn] of batch) if (frames.delete(id)) fn(16 * id);
    },
    pendingFrames() { return frames.size; },
    async close() { frames.clear(); await window.happyDOM.close(); }
  };
}
