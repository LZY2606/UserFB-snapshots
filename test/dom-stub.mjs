// test/dom-stub.mjs —— 驱动 VirtualList / TreeApp 所需的最小 DOM 桩。
// 不引入任何第三方库；仅实现产品代码实际用到的 API。
class El {
  constructor(tag = 'div') {
    this.tagName = tag.toUpperCase();
    this.children = [];
    this.style = {};
    this.dataset = {};
    this.attributes = {};
    this.className = '';
    this._text = '';
    this._html = '';
    this._listeners = new Map();
    this.scrollTop = 0;
    this.clientHeight = 0;
    this.onclick = null;
  }
  get textContent() { return this._text; }
  set textContent(v) { this._text = String(v); }
  get innerHTML() { return this._html; }
  // 测试桩不解析 HTML；TreeApp 仅通过 querySelector(#id) 访问壳内元素，
  // 由 Document 注册表在 set innerHTML 时按 id 建立元素。
  set innerHTML(v) {
    this._html = String(v);
    if (this._root) this._root._registerIds(this._html, this);
  }
  append(...kids) { for (const k of kids) this.children.push(k); }
  appendChild(k) { this.children.push(k); return k; }
  prepend(k) { this.children.unshift(k); }
  remove() { /* 视图层直接 replaceChildren，单节点移除仅占位 */ }
  replaceChildren(frag) {
    this.children = frag ? [...frag.children] : [];
  }
  addEventListener(type, fn) {
    if (!this._listeners.has(type)) this._listeners.set(type, []);
    this._listeners.get(type).push(fn);
  }
  dispatch(type, event) {
    for (const fn of this._listeners.get(type) || []) fn(event);
  }
  setAttribute(k, v) { this.attributes[k] = String(v); }
  querySelector(sel) { return this._root ? this._root.querySelector(sel) : null; }
  get classList() {
    const self = this;
    const names = () => new Set(self.className.split(/\s+/).filter(Boolean));
    const write = (set) => { self.className = [...set].join(' '); };
    return {
      toggle(name, on) {
        const set = names();
        if (on === undefined) on = !set.has(name);
        on ? set.add(name) : set.delete(name);
        write(set);
      },
      add(...ns) { const set = names(); for (const n of ns) set.add(n); write(set); },
      remove(...ns) { const set = names(); for (const n of ns) set.delete(n); write(set); },
      contains(n) { return names().has(n); },
    };
  }
}

class Frag {
  constructor() { this.children = []; }
  appendChild(k) { this.children.push(k); return k; }
}

class StubDocument {
  constructor() {
    this.ids = new Map();
  }
  createElement(tag) {
    const el = new El(tag);
    el._root = this;
    return el;
  }
  createDocumentFragment() { return new Frag(); }
  // 从 innerHTML 片段里提取 id，为壳元素建立可查询的子元素注册表。
  _registerIds(html, scope) {
    const re = /id="([^"]+)"/g;
    let m;
    while ((m = re.exec(html))) {
      if (!this.ids.has(m[1])) {
        const el = new El('div');
        el._root = this;
        this.ids.set(m[1], el);
      }
    }
  }
  querySelector(sel) {
    if (sel.startsWith('#')) {
      const id = sel.slice(1);
      if (!this.ids.has(id)) {
        const el = new El('div');
        el._root = this;
        this.ids.set(id, el);
      }
      return this.ids.get(id);
    }
    return null;
  }
}

export function installDom() {
  const doc = new StubDocument();
  globalThis.document = doc;
  globalThis.localStorage = {
    _m: new Map(),
    getItem(k) { return this._m.has(k) ? this._m.get(k) : null; },
    setItem(k, v) { this._m.set(k, String(v)); },
    removeItem(k) { this._m.delete(k); },
  };
  return doc;
}

export { StubDocument, El };
