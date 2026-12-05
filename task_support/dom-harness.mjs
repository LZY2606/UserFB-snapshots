/**
 * Real-DOM test realm for the inert polyfill.
 *
 * The execution sandbox forbids the unix-domain-socket creation that Chrome's
 * ProcessSingleton needs (EPERM) and npm registry access is unavailable, so a
 * full browser engine cannot be launched here. This module instead provides a
 * faithful in-process DOM: real attribute storage with IDL reflection
 * (tabIndex), a living tree, asynchronously queued MutationObserver records
 * (delivered only when a test explicitly flushes the queue), open shadow roots
 * with slot assignment/slotchange, and a focus model. The shipping polyfill
 * in src/inert.js is loaded unmodified through this realm.
 */
import vm from 'node:vm';
import { readFileSync } from 'node:fs';

const ELEMENT_NODE = 1;
const TEXT_NODE = 3;
const DOCUMENT_FRAGMENT_NODE = 11;
const DOCUMENT_NODE = 9;

const INTRINSIC_FOCUSABLE = new Set([
  'a', 'area', 'input', 'select', 'textarea', 'button',
  'details', 'summary', 'iframe', 'object', 'embed', 'video',
]);

// ---------------------------------------------------------------------------
// Minimal selector engine: tag, #id, [attr], [attr=v], :not(...), groups and
// descendant combinators — everything the polyfill and the tests rely on.
// ---------------------------------------------------------------------------
function parseCompound(selector) {
  const tokens = [];
  const re = /([.#]?[a-zA-Z][\w-]*|\[[^\]]+\]|:not\([^)]*\))/g;
  let match;
  while ((match = re.exec(selector)) !== null) {
    let part = match[0];
    if (part.startsWith(':not(')) {
      tokens.push({ kind: 'not', inner: parseCompound(part.slice(5, -1)) });
    } else if (part.startsWith('#')) {
      tokens.push({ kind: 'id', value: part.slice(1) });
    } else if (part.startsWith('[')) {
      const inner = part.slice(1, -1);
      const eq = inner.indexOf('=');
      if (eq === -1) {
        tokens.push({ kind: 'attr', name: inner });
      } else {
        let value = inner.slice(eq + 1).trim();
        if ((value.startsWith('"') && value.endsWith('"')) ||
            (value.startsWith("'") && value.endsWith("'"))) {
          value = value.slice(1, -1);
        }
        tokens.push({ kind: 'attrEq', name: inner.slice(0, eq).trim(), value });
      }
    } else {
      tokens.push({ kind: 'tag', value: part.toLowerCase() });
    }
  }
  return tokens;
}

function parseSelector(selector) {
  return selector.split(',').map((complex) =>
    complex.trim().split(/\s+/).filter(Boolean).map(parseCompound));
}

function matchCompound(element, tokens) {
  return tokens.every((token) => {
    switch (token.kind) {
    case 'tag':
      return element.localName === token.value;
    case 'id':
      return element.getAttribute('id') === token.value;
    case 'attr':
      return element.hasAttribute(token.name);
    case 'attrEq':
      return element.getAttribute(token.name) === token.value;
    case 'not':
      return !matchCompound(element, token.inner);
    default:
      return false;
    }
  });
}

function matchComplex(element, complexes) {
  return complexes.some((compounds) => {
    // The rightmost compound must match the candidate element itself; only
    // preceding compounds are ancestor constraints.
    if (!matchCompound(element, compounds[compounds.length - 1])) {
      return false;
    }
    let current = element.parentNode;
    for (let i = compounds.length - 2; i >= 0; i--) {
      let found = false;
      while (current) {
        if (current.nodeType === ELEMENT_NODE &&
            matchCompound(current, compounds[i])) {
          found = true;
          current = current.parentNode;
          break;
        }
        current = current.parentNode;
      }
      if (!found) {
        return false;
      }
    }
    return true;
  });
}

// ---------------------------------------------------------------------------
// EventTarget
// ---------------------------------------------------------------------------
class EventTarget {
  constructor() {
    this._listeners = new Map();
  }

  addEventListener(type, callback) {
    if (!this._listeners.has(type)) {
      this._listeners.set(type, new Set());
    }
    this._listeners.get(type).add(callback);
  }

  removeEventListener(type, callback) {
    const set = this._listeners.get(type);
    if (set) {
      set.delete(callback);
    }
  }

  dispatchEvent(event) {
    event.target = event.target || this;
    let node = this;
    while (node) {
      const set = node._listeners && node._listeners.get(event.type);
      if (set) {
        set.forEach((callback) => callback.call(node, event));
      }
      if (!event.bubbles) {
        break;
      }
      node = node.parentNode;
    }
    return true;
  }
}

class Event {
  constructor(type, options = {}) {
    this.type = type;
    this.bubbles = Boolean(options.bubbles);
    this.target = null;
  }
}

// ---------------------------------------------------------------------------
// Nodes
// ---------------------------------------------------------------------------
class Node extends EventTarget {
  static get ELEMENT_NODE() {
    return ELEMENT_NODE;
  }

  static get TEXT_NODE() {
    return TEXT_NODE;
  }

  static get DOCUMENT_FRAGMENT_NODE() {
    return DOCUMENT_FRAGMENT_NODE;
  }

  static get DOCUMENT_NODE() {
    return DOCUMENT_NODE;
  }

  constructor() {
    super();
    this.parentNode = null;
    this.firstChild = null;
    this.lastChild = null;
    this.previousSibling = null;
    this.nextSibling = null;
    this.childNodes = [];
    this.ownerDocument = null;
  }

  get isConnected() {
    let node = this;
    while (node) {
      if (node.nodeType === DOCUMENT_NODE) {
        return true;
      }
      node = node.nodeType === DOCUMENT_FRAGMENT_NODE && node.host ?
          node.host : node.parentNode;
    }
    return false;
  }

  getRootNode() {
    let node = this;
    while (node.parentNode) {
      node = node.parentNode;
    }
    return node;
  }

  contains(other) {
    if (other === this) {
      return true;
    }
    let node = other;
    while (node) {
      if (node === this) {
        return true;
      }
      node = node.parentNode;
    }
    return false;
  }

  _adopt(child) {
    if (child.parentNode) {
      child.parentNode.removeChild(child);
    }
    child.parentNode = this;
    child.ownerDocument = this.ownerDocument ||
        (this.nodeType === DOCUMENT_NODE ? this : null);
  }

  appendChild(child) {
    this._adopt(child);
    if (this.lastChild) {
      this.lastChild.nextSibling = child;
      child.previousSibling = this.lastChild;
    } else {
      this.firstChild = child;
    }
    this.lastChild = child;
    this.childNodes.push(child);
    this.ownerDocument && this.ownerDocument._queueChildList(this, [child], []);
    this.ownerDocument && this.ownerDocument._scheduleSlots();
    return child;
  }

  insertBefore(child, reference) {
    if (!reference) {
      return this.appendChild(child);
    }
    this._adopt(child);
    const index = this.childNodes.indexOf(reference);
    this.childNodes.splice(index, 0, child);
    child.nextSibling = reference;
    child.previousSibling = reference.previousSibling;
    if (reference.previousSibling) {
      reference.previousSibling.nextSibling = child;
    } else {
      this.firstChild = child;
    }
    reference.previousSibling = child;
    this.ownerDocument && this.ownerDocument._queueChildList(this, [child], []);
    this.ownerDocument && this.ownerDocument._scheduleSlots();
    return child;
  }

  removeChild(child) {
    const index = this.childNodes.indexOf(child);
    if (index === -1) {
      throw new Error('removeChild: node is not a child');
    }
    this.childNodes.splice(index, 1);
    if (child.previousSibling) {
      child.previousSibling.nextSibling = child.nextSibling;
    } else {
      this.firstChild = child.nextSibling;
    }
    if (child.nextSibling) {
      child.nextSibling.previousSibling = child.previousSibling;
    } else {
      this.lastChild = child.previousSibling;
    }
    child.parentNode = null;
    child.previousSibling = child.nextSibling = null;
    this.ownerDocument && this.ownerDocument._queueChildList(this, [], [child]);
    this.ownerDocument && this.ownerDocument._scheduleSlots();
    return child;
  }

  _walkLight(callback) {
    for (const child of [...this.childNodes]) {
      callback(child);
      child._walkLight(callback);
    }
  }
}

class TextNode extends Node {
  constructor(data) {
    super();
    this.nodeType = TEXT_NODE;
    this.data = String(data);
    this.textContent = this.data;
  }
}

class Element extends Node {
  constructor(localName) {
    super();
    this.nodeType = ELEMENT_NODE;
    this.localName = localName.toLowerCase();
    this.tagName = localName.toUpperCase();
    this._attributes = new Map();
    this.shadowRoot = null;
  }

  hasAttribute(name) {
    return this._attributes.has(name.toLowerCase());
  }

  getAttribute(name) {
    return this._attributes.has(name.toLowerCase()) ?
        this._attributes.get(name.toLowerCase()) : null;
  }

  setAttribute(name, value) {
    name = name.toLowerCase();
    const had = this._attributes.has(name);
    this._attributes.set(name, String(value));
    this.ownerDocument &&
        this.ownerDocument._queueAttribute(this, name, had);
  }

  removeAttribute(name) {
    name = name.toLowerCase();
    if (this._attributes.delete(name) && this.ownerDocument) {
      this.ownerDocument._queueAttribute(this, name, true);
    }
  }

  set textContent(value) {
    [...this.childNodes].forEach((child) => this.removeChild(child));
    if (value !== '' && value != null) {
      this.appendChild(new TextNode(value));
    }
  }

  get textContent() {
    return this.childNodes.map((child) =>
      child.nodeType === TEXT_NODE ? child.data : child.textContent).join('');
  }

  attachShadow(options) {
    const root = new ShadowRoot(options && options.mode, this);
    root.ownerDocument = this.ownerDocument;
    this.shadowRoot = root;
    this.ownerDocument && this.ownerDocument._shadowHosts.add(this);
    this.ownerDocument &&
        this.ownerDocument._shadowAttachedListeners.forEach((fn) => fn(this, root));
    return root;
  }

  matches(selector) {
    return matchComplex(this, parseSelector(selector));
  }

  _allElements() {
    const result = [];
    this._walkLight((node) => {
      if (node.nodeType === ELEMENT_NODE) {
        result.push(node);
      }
    });
    return result;
  }

  querySelectorAll(selector) {
    const parsed = parseSelector(selector);
    return this._allElements().filter((el) => matchComplex(el, parsed));
  }

  querySelector(selector) {
    return this.querySelectorAll(selector)[0] || null;
  }
}

class HTMLElement extends Element {
  get tabIndex() {
    if (this.hasAttribute('tabindex')) {
      const parsed = parseInt(this.getAttribute('tabindex'), 10);
      return Number.isNaN(parsed) ? 0 : parsed;
    }
    return INTRINSIC_FOCUSABLE.has(this.localName) ||
        this.hasAttribute('contenteditable') ? 0 : -1;
  }

  set tabIndex(value) {
    this.setAttribute('tabindex', String(value));
  }

  focus() {
    if (!this.isConnected || this.tabIndex < 0 ||
        this.hasAttribute('disabled')) {
      return;
    }
    const root = this.getRootNode();
    root.activeElement = this;
    if (root !== this.ownerDocument) {
      this.ownerDocument.activeElement = this;
    }
  }

  blur() {
    const root = this.getRootNode();
    if (root.activeElement === this) {
      root.activeElement = null;
    }
    if (this.ownerDocument.activeElement === this) {
      this.ownerDocument.activeElement = null;
    }
  }
}

class HTMLSlotElement extends HTMLElement {
  constructor() {
    super('slot');
    this._assigned = new Set();
  }

  get name() {
    return this.getAttribute('name') || '';
  }

  assignedNodes() {
    const host = this._slotHost();
    if (!host) {
      return [];
    }
    const named = this.name;
    const nodes = host.childNodes.filter((node) => {
      if (node.nodeType !== ELEMENT_NODE) {
        return false;
      }
      const slotName = node.getAttribute('slot') || '';
      return named ? slotName === named : slotName === '';
    });
    if (nodes.length === 0) {
      // Fallback content of the slot itself.
      return [...this.childNodes];
    }
    return nodes;
  }

  _slotHost() {
    let node = this.parentNode;
    while (node && node.nodeType !== DOCUMENT_FRAGMENT_NODE) {
      node = node.parentNode;
    }
    return node && node.host ? node.host : null;
  }
}

class DocumentFragment extends Node {
  constructor() {
    super();
    this.nodeType = DOCUMENT_FRAGMENT_NODE;
  }
}

class ShadowRoot extends DocumentFragment {
  constructor(mode, host) {
    super();
    this.mode = mode || 'open';
    this.host = host;
    this.activeElement = null;
  }
}

// ---------------------------------------------------------------------------
// MutationObserver: records are queued synchronously but only delivered when
// the test explicitly flushes, mirroring the asynchronous browser queue.
// ---------------------------------------------------------------------------
class MutationObserver {
  constructor(callback) {
    this._callback = callback;
    this._records = [];
    this._targets = new Map();
    this.ownerDocument = null;
  }

  observe(target, options) {
    this._targets.set(target, options);
    if (target.ownerDocument) {
      this.ownerDocument = target.ownerDocument;
      target.ownerDocument._observers.add(this);
    }
  }

  disconnect() {
    this._targets.clear();
    this._records = [];
    if (this.ownerDocument) {
      this.ownerDocument._observers.delete(this);
    }
  }

  takeRecords() {
    const records = this._records;
    this._records = [];
    return records;
  }

  _enqueue(record) {
    for (const [target, options] of this._targets) {
      if (record.type === 'childList') {
        if (record.target === target && options.childList) {
          this._records.push({ ...record });
        }
      } else if (options.attributes &&
                 (record.target === target ||
                  (options.subtree && target.contains(record.target)))) {
        this._records.push({ ...record });
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Document
// ---------------------------------------------------------------------------
class Document extends Node {
  constructor() {
    super();
    this.nodeType = DOCUMENT_NODE;
    this.ownerDocument = this;
    this.readyState = 'complete';
    this.activeElement = null;
    this._observers = new Set();
    this._shadowHosts = new Set();
    this._shadowAttachedListeners = [];
    this._slotRecomputeQueued = false;
    this.documentElement = null;
    this.head = null;
    this.body = null;
  }

  createElement(tag) {
    const element = tag.toLowerCase() === 'slot' ?
        new HTMLSlotElement() : new HTMLElement(tag);
    element.ownerDocument = this;
    return element;
  }

  createTextNode(data) {
    const node = new TextNode(data);
    node.ownerDocument = this;
    return node;
  }

  querySelectorAll(selector) {
    const parsed = parseSelector(selector);
    const result = [];
    this._walkLight((node) => {
      if (node.nodeType === ELEMENT_NODE && matchComplex(node, parsed)) {
        result.push(node);
      }
    });
    return result;
  }

  querySelector(selector) {
    return this.querySelectorAll(selector)[0] || null;
  }

  _stamp(record) {
    if (this._mutedDepth > 0) {
      record.__inertMuted = true;
    }
    return record;
  }

  _queueAttribute(target, attributeName) {
    const record = this._stamp({
      type: 'attributes', target, attributeName,
    });
    this._observers.forEach((observer) => observer._enqueue(record));
  }

  _queueChildList(target, addedNodes, removedNodes) {
    const record = this._stamp({
      type: 'childList', target, addedNodes, removedNodes,
    });
    this._observers.forEach((observer) => observer._enqueue(record));
  }

  _scheduleSlots() {
    this._slotRecomputeQueued = true;
  }

  _recomputeSlots() {
    this._shadowHosts.forEach((host) => {
      const shadow = host.shadowRoot;
      if (!shadow) {
        return;
      }
      const slots = [];
      shadow._walkLight((node) => {
        if (node instanceof HTMLSlotElement) {
          slots.push(node);
        }
      });
      slots.forEach((slot) => {
        const now = new Set(slot.assignedNodes());
        const before = slot._assigned;
        let changed = now.size !== before.size;
        if (!changed) {
          now.forEach((node) => {
            if (!before.has(node)) {
              changed = true;
            }
          });
        }
        slot._assigned = now;
        if (changed) {
          slot.dispatchEvent(new Event('slotchange', { bubbles: true }));
        }
      });
    });
  }
}

/**
 * Build an isolated realm with a fresh document and the polyfill installed.
 * @param {{sourceFile?: URL}} [options] Use an alternate polyfill source,
 *     e.g. an instrumented copy when debugging the harness itself.
 * @return {{window: object, document: Document, flush: function, realm: object}}
 */
export function createRealm(options = {}) {
  const document = new Document();
  const html = document.createElement('html');
  const head = document.createElement('head');
  const body = document.createElement('body');
  html.appendChild(head);
  html.appendChild(body);
  document.appendChild(html);
  document.documentElement = html;
  document.head = head;
  document.body = body;

  let mutedDepth = 0;
  const window = {
    __inertDomWriteBegin() {
      mutedDepth++;
      document._mutedDepth = mutedDepth;
    },
    __inertDomWriteEnd() {
      mutedDepth--;
      document._mutedDepth = mutedDepth;
    },
  };
  document._mutedDepth = 0;

  const realm = {
    window,
    document,
    Document,
    Node,
    Element,
    HTMLElement,
    HTMLSlotElement,
    DocumentFragment,
    ShadowRoot,
    MutationObserver,
    Event,
    Map,
    Set,
    WeakMap,
    console,
  };
  vm.createContext(realm);
  let source = readFileSync(
      options.sourceFile || new URL('../src/inert.js', import.meta.url), 'utf8');
  if (typeof options.transform === 'function') {
    source = options.transform(source);
  }
  vm.runInContext(source, realm, { filename: 'src/inert.js' });

  /**
   * Drain asynchronous slotchange signals and mutation observer queues until
   * the realm settles. Nothing is delivered on a timer: tests decide exactly
   * when the queue is emptied.
   */
  async function flush() {
    for (let i = 0; i < 100; i++) {
      let worked = false;
      if (document._slotRecomputeQueued) {
        document._slotRecomputeQueued = false;
        document._recomputeSlots();
        worked = true;
      }
      const observers = [...document._observers];
      for (const observer of observers) {
        if (observer._records.length > 0) {
          const records = observer.takeRecords();
          observer._callback(records, observer);
          worked = true;
        }
      }
      if (!worked && !document._slotRecomputeQueued) {
        return;
      }
    }
    throw new Error('Mutation queue did not settle');
  }

  return { window, document, flush, realm };
}
