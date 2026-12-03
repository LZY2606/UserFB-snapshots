import { Window } from 'happy-dom';
export function createDOM(html = '<div id="range"><input><input></div>') {
  const window = new Window({url: 'http://localhost/'});
  window.document.body.innerHTML = html;
  for (const key of ['window','document','navigator','HTMLElement','Element','Node','DocumentFragment','ShadowRoot','CustomEvent','Event','EventTarget','AbortController','AbortSignal','MouseEvent','KeyboardEvent','getComputedStyle']) {
    Object.defineProperty(globalThis, key, {configurable: true, value: typeof window[key] === 'function' && key === 'getComputedStyle' ? window[key].bind(window) : window[key]});
  }
  return window;
}
