import { parseHTML } from 'linkedom';
import vm from 'node:vm';

// Ordinary HTML only. This feeds complete onWrite chunks, not network packets.
// Script execution and animation frames are deliberately separate operations.
export function browser() {
  const { window } = parseHTML('<!doctype html><html><body><main></main></body></html>');
  const { document } = window;
  // LinkeDOM's iterator returns nodes but omits the standard referenceNode.
  // Keep traversal native, exposing only the missing cursor property.
  const createNodeIterator = document.createNodeIterator.bind(document);
  document.createNodeIterator = (...args) => {
    const iterator = createNodeIterator(...args);
    const nextNode = iterator.nextNode.bind(iterator);
    iterator.referenceNode = args[0];
    iterator.nextNode = () => {
      const node = nextNode();
      if (node) iterator.referenceNode = node;
      return node;
    };
    return iterator;
  };
  const frames = [];
  const requestAnimationFrame = callback => (frames.push(callback), frames.length);
  const context = vm.createContext({
    document, HTMLElement: window.HTMLElement, customElements: window.customElements,
    requestAnimationFrame, console, AbortController, MutationObserver: window.MutationObserver
  });
  const root = document.querySelector('main');
  function append(chunk) {
    const fragment = document.createRange().createContextualFragment(chunk);
    const scripts = [...fragment.querySelectorAll('script')];
    root.appendChild(fragment);
    for (const script of scripts) {
      vm.runInContext(script.textContent, context);
      script.remove();
    }
  }
  function flushFrames() {
    for (const callback of frames.splice(0)) callback(0);
  }
  return { window, document, root, append, flushFrames, frames };
}

export function deferred() {
  let resolve, reject;
  const promise = new Promise((yes, no) => { resolve = yes; reject = no; });
  return { promise, resolve, reject };
}

// Event-loop turns, rather than wall-clock delays, let stream writes settle.
export async function tick(count = 3) {
  for (let i = 0; i < count; i++) await new Promise(resolve => setImmediate(resolve));
}
