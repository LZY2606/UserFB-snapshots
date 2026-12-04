import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import {fileURLToPath} from 'node:url';
import {JSDOM} from './vendor/node_modules/jsdom/lib/api.js';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export function createHost() {
  const dom = new JSDOM('<!doctype html><html><body></body></html>', {url: 'http://localhost/', runScripts: 'outside-only'});
  const {window} = dom;
  const {document} = window;
  const observers = new Set();
  const NativeObserver = window.MutationObserver;
  window.MutationObserver = class extends NativeObserver {
    constructor(callback) { super(callback); observers.add(this); }
  };
  const errors = [];
  window.addEventListener('error', event => errors.push(event.error));
  // jsdom supplies real Range/Selection. This host implements only the
  // insertHTML native command; it does not emulate browser typing or layout.
  document.execCommand = (name, ui, html) => {
    if (name !== 'insertHTML') throw new Error(`Unsupported native command: ${name}`);
    const selection = document.getSelection();
    if (!selection.rangeCount) return false;
    const range = selection.getRangeAt(0);
    const fragment = range.createContextualFragment(html);
    const last = fragment.lastChild;
    range.deleteContents();
    range.insertNode(fragment);
    if (last) range.setStartAfter(last);
    range.collapse(true);
    selection.removeAllRanges(); selection.addRange(range);
    return true;
  };
  const context = dom.getInternalVMContext();
  const cache = new Map();
  const named = new Map();
  // Immutable 3 tests plain-object prototypes. Load it in the same VM realm as
  // Scribe, rather than passing Node-realm constructors into AMD factories.
  vm.runInContext(fs.readFileSync(path.join(root, 'task_support/vendor/node_modules/immutable/dist/immutable.js'), 'utf8'), context);
  function load(filename) {
    if (filename === 'immutable') return context.Immutable;
    if (named.has(filename)) {
      if (cache.has(filename)) return cache.get(filename);
      const {deps, factory} = named.get(filename);
      const value = factory(...deps.map(dep => load(dep.startsWith('.') ? path.posix.normalize(path.posix.join(path.posix.dirname(filename), dep)) : dep)));
      cache.set(filename, value);
      return value;
    }
    const absolute = path.resolve(root, filename.endsWith('.js') ? filename : filename + '.js');
    if (cache.has(absolute)) return cache.get(absolute);
    let declaration;
    context.define = (deps, factory, namedFactory) => {
      if (typeof deps === 'string') { named.set(deps, {deps: factory, factory: namedFactory}); return; }
      declaration = typeof deps === 'function' ? {deps: [], factory: deps} : {deps, factory};
    };
    vm.runInContext(fs.readFileSync(absolute, 'utf8'), context, {filename: absolute});
    if (!declaration) throw new Error(`Missing AMD declaration: ${absolute}`);
    const args = declaration.deps.map(dep => load(dep === 'immutable' || named.has(dep) ? dep : path.resolve(path.dirname(absolute), dep)));
    const value = declaration.factory(...args);
    cache.set(absolute, value);
    return value;
  }
  const Scribe = load('src/scribe.js');
  return {window, document, Scribe, load, close: () => {
    // Scribe has no observer teardown. Disposing the entire test document must
    // disconnect live observers before jsdom removes its document global.
    for (const observer of observers) observer.disconnect();
    window.close();
    if (errors.length) throw errors[0];
  }};
}
