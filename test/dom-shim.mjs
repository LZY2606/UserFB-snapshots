// dom-shim.mjs — a tiny dependency-free DOM implementation sufficient to instantiate and
// drive the real QuantityInput component in Node. It is NOT a browser; real-browser behavior
// (selection, paste, undo stack) is covered by test/browser-smoke.mjs and the documented manual
// steps. The shim only verifies the component's event wiring and rendering transitions.

class MiniClassList {
  constructor(element) {
    this._el = element;
  }
  _tokens() {
    return (this._el.className || '').split(/\s+/).filter(Boolean);
  }
  add(...names) {
    const set = new Set(this._tokens());
    for (const n of names) set.add(n);
    this._el.className = [...set].join(' ');
  }
  remove(...names) {
    const drop = new Set(names);
    this._el.className = this._tokens().filter((t) => !drop.has(t)).join(' ');
  }
  contains(name) {
    return this._tokens().includes(name);
  }
  toggle(name, force) {
    const has = this.contains(name);
    const want = force === undefined ? !has : force;
    this[want ? 'add' : 'remove'](name);
    return want;
  }
}

class MiniElement {
  constructor(tagName, ownerDocument) {
    this.tagName = String(tagName).toUpperCase();
    this.ownerDocument = ownerDocument;
    this.children = [];
    this.parentNode = null;
    this._attributes = new Map();
    this._listeners = new Map();
    this.classList = new MiniClassList(this);
    this.dataset = {};
    this.style = {};
    this._text = '';
    this.value = '';
    this.checked = false;
    this.disabled = false;
    this.selected = false;
    this.selectionStart = null;
    this.selectionEnd = null;
    this.maxLength = undefined;
    this.type = '';
    this.name = '';
    this.id = '';
    this.title = '';
    this.placeholder = '';
    this.autocomplete = '';
    this.spellcheck = false;
  }

  get className() {
    return this._className || '';
  }
  set className(v) {
    this._className = String(v);
  }

  get textContent() {
    if (this.children.length) {
      return this.children.map((c) => c.textContent).join('');
    }
    return this._text;
  }
  set textContent(v) {
    this._text = String(v);
    this.children = [];
  }

  get childElementCount() {
    return this.children.length;
  }

  get firstElementChild() {
    return this.children[0] ?? null;
  }

  get innerHTML() {
    return this._innerHTML ?? '';
  }
  set innerHTML(v) {
    this._innerHTML = String(v);
    this.children = [];
  }

  setAttribute(name, value) {
    this._attributes.set(name, String(value));
    if (name === 'id') this.id = String(value);
    if (name === 'maxlength') this.maxLength = Number(value);
    if (name === 'for') this.htmlFor = String(value);
    if (name === 'placeholder') this.placeholder = String(value);
    if (name === 'type') this.type = String(value);
    if (name === 'name') this.name = String(value);
  }

  getAttribute(name) {
    return this._attributes.has(name) ? this._attributes.get(name) : null;
  }

  removeAttribute(name) {
    this._attributes.delete(name);
  }

  hasAttribute(name) {
    return this._attributes.has(name);
  }

  appendChild(child) {
    if (child.parentNode) child.parentNode.children = child.parentNode.children.filter((c) => c !== child);
    child.parentNode = this;
    this.children.push(child);
    return child;
  }

  removeChild(child) {
    this.children = this.children.filter((c) => c !== child);
    child.parentNode = null;
    return child;
  }

  remove() {
    if (this.parentNode) this.parentNode.removeChild(this);
  }

  addEventListener(type, fn) {
    if (!this._listeners.has(type)) this._listeners.set(type, new Set());
    this._listeners.get(type).add(fn);
  }

  removeEventListener(type, fn) {
    this._listeners.get(type)?.delete(fn);
  }

  dispatchEvent(event) {
    event.target = event.target || this;
    event.currentTarget = this;
    for (const fn of [...(this._listeners.get(event.type) ?? [])]) {
      fn(event);
    }
    return !event.defaultPrevented;
  }

  /** Test helper: simulate a DOM event on this element. */
  emit(type, init = {}) {
    const event = {
      type,
      bubbles: init.bubbles ?? false,
      defaultPrevented: false,
      preventDefault() { this.defaultPrevented = true; },
      stopPropagation() {},
      ...init,
    };
    this.dispatchEvent(event);
    return event;
  }

  setSelectionRange(start, end) {
    this.selectionStart = start;
    this.selectionEnd = end;
  }

  focus() {
    this.ownerDocument?.activeElementSet?.(this);
  }

  click() {
    this.emit('click');
  }

  querySelector() {
    return null;
  }
  querySelectorAll() {
    return [];
  }
}

class MiniDocument {
  constructor() {
    this._elementsById = new Map();
    this._byId = new Map();
    this.body = new MiniElement('body', this);
    this.activeElement = null;
  }
  createElement(tag) {
    return new MiniElement(tag, this);
  }
  createTextNode(text) {
    const el = new MiniElement('#text', this);
    el._text = String(text);
    return el;
  }
  getElementById(id) {
    let el = this._byId.get(id);
    if (!el) {
      el = new MiniElement('div', this);
      el.id = id;
      this._byId.set(id, el);
    }
    return el;
  }
  querySelector(selector) {
    // Only '#id' lookups are needed by the component/tests.
    if (typeof selector === 'string' && selector.startsWith('#')) {
      return this.getElementById(selector.slice(1));
    }
    return null;
  }
  activeElementSet(el) {
    this.activeElement = el;
  }
}

class MiniCustomEvent {
  constructor(type, init = {}) {
    this.type = type;
    this.detail = init.detail;
    this.bubbles = !!init.bubbles;
  }
}

/** Install the shim as globalThis.document/CustomEvent and return the document. */
export function installMiniDom() {
  const document = new MiniDocument();
  globalThis.document = document;
  if (!globalThis.CustomEvent) globalThis.CustomEvent = MiniCustomEvent;
  return document;
}

/** Create a detached mount element (not attached to body; the component appends its root). */
export function createMount(document) {
  return document.createElement('div');
}
