export interface ContextMenuItem {
  /** Text of the menu item. */
  label: string;
  /** Write `label` as HTML instead of text. Only for HTML you trust. */
  html?: boolean;
  /** Called with the id of the leaf the menu was opened on; `this` is the item. */
  action(this: ContextMenuItem, id: string): void;
}

/** The cursor a page request is made with; `null` asks for the first page. */
export interface LoadChildrenContext {
  /** The cursor returned by the previous page, or `null` for the first page. */
  cursor: string | null;
  /** Aborted when the branch is closed, removed or destroyed before the page commits. */
  signal: AbortSignal;
}

/** One page of lazy children. */
export interface LoadChildrenPage {
  /** Leaf options for the page; the component forces `parent` to the requesting leaf. */
  items: LeafOptions[];
  /** Cursor for the next page, a non-empty string, or `null` when the branch is exhausted. */
  nextCursor: string | null;
}

/** Loads one page of children for a lazy leaf. */
export type LoadChildren = (id: string, context: LoadChildrenContext) => Promise<LoadChildrenPage>;

export interface VanillaTreeOptions {
  /** Text shown while the tree has no leaves. */
  placeholder?: string;
  /** Items of the menu that opens on a right click, the context menu key or Shift+F10 on a leaf. */
  contextmenu?: ContextMenuItem[];
  /** `'dark'` adds the `vtree-dark` class to the tree; `'auto'` follows `prefers-color-scheme`. */
  theme?: 'light' | 'dark' | 'auto';
  /** Loads pages of children for leaves added with `lazy: true`. */
  loadChildren?: LoadChildren;
}

export interface LeafOptions {
  /** Text of the leaf. */
  label: string;
  /** Unique id; generated (`vtree-1`, `vtree-2`, …) when omitted. Lazy page items must give one explicitly. */
  id?: string | number;
  /** Id of the parent leaf; a root leaf when omitted. Pages loaded by `loadChildren` are attached to the requesting leaf. */
  parent?: string | number;
  /** Write `label` as HTML instead of text. Only for HTML you trust. */
  html?: boolean;
  /** Show the children; closed by default. */
  opened?: boolean;
  /** Select the leaf once it is added. */
  selected?: boolean;
  /** `false`: the leaf can't be selected; a click on its label opens or closes it instead. */
  selectable?: boolean;
  /** The leaf's children are loaded page by page through `options.loadChildren`; it stays expandable with no children yet. */
  lazy?: boolean;
}

export interface VanillaTreeEventDetail {
  id: string;
}

export interface VanillaTreeLoadErrorDetail {
  id: string;
  error: unknown;
}

type Key = string | number;
type Root = string | Element | ArrayLike<Element>;

interface LazyIntent {
  /** `first-child`: enter the first node of the arriving first/empty-branch page. */
  kind: 'first-child' | 'page';
  /** The leaf focus must still rest on when the page commits. */
  anchorId: string;
}

interface LazyPageRequest {
  /** The cursor this shared request was started with. */
  cursor: string | null;
  controller: AbortController;
  whenDone: Promise<unknown>;
  resolve: (value?: unknown) => void;
  reject: (reason?: unknown) => void;
  /** Set when close/remove/destroy invalidated the request; its result is dropped. */
  invalid: boolean;
}

interface LazyState {
  /** Cursor for the next request (`null` for the first page). */
  cursor: string | null;
  /** The last committed page returned `nextCursor: null`. */
  exhausted: boolean;
  /** `open` starts the pending cursor again after a failure or an invalidated request. */
  needRequest: boolean;
  /** Non-null cursors used by successfully committed pages (loop detection). */
  consumed: Set<string>;
  /** The single in-flight request for this branch and page, shared by every trigger. */
  request: LazyPageRequest | null;
  /** A keyboard-only delayed focus intention; `loadMore` and programmatic `open` never set it. */
  intent: LazyIntent | null;
}

// tsimmes (https://github.com/finom/tsimmes) without its HTML parsing: a selector (inside a context), a node or an
// array-like of nodes becomes an array
const $ = (s: Root | null | undefined, context?: Element): Element[] => {
  let found: ArrayLike<Element> = [];
  if (s) {
    if ((s as Element).dispatchEvent) found = [s as Element];
    else if (typeof s === 'string') found = (context || document).querySelectorAll(s);
    else found = s as ArrayLike<Element>;
  }
  const items: Element[] = [];
  for (let i = 0; i < found.length; i++) items.push(found[i]);
  return items;
};

// IE 10 and 11 name some keys differently
const OLD_KEYS: Record<string, string> = {
  Down: 'ArrowDown',
  Up: 'ArrowUp',
  Left: 'ArrowLeft',
  Right: 'ArrowRight',
  Spacebar: ' ',
  Esc: 'Escape',
  Apps: 'ContextMenu'
};
const keyOf = (evt: KeyboardEvent) =>
  // biome-ignore lint/suspicious/noPrototypeBuiltins: Object.hasOwn is newer than IE 11
  Object.prototype.hasOwnProperty.call(OLD_KEYS, evt.key) ? OLD_KEYS[evt.key] : evt.key;

const NAV_KEYS = new Set(['ArrowDown', 'ArrowUp', 'ArrowLeft', 'ArrowRight', 'Home', 'End']);

let instances = 0;

const create = (tagName: string, className: string, attributes?: Record<string, string>): HTMLElement => {
  const element = document.createElement(tagName);
  element.className = className;
  for (const name in attributes) element.setAttribute(name, attributes[name]);
  return element;
};

const write = (element: HTMLElement, text: string, html?: boolean) => {
  if (html) element.innerHTML = text;
  else element.textContent = text;
};

const has = (element: Element, className: string) => element.classList.contains(className);

// classList.toggle's second argument doesn't work in IE 10 and 11
const setClass = (element: Element, className: string, on: boolean) => {
  if (on) element.classList.add(className);
  else element.classList.remove(className);
};

const dispatch = (target: EventTarget, name: string, id: string) => {
  const type = `vtree-${name}`;
  const detail: VanillaTreeEventDetail = { id };
  let event: CustomEvent<VanillaTreeEventDetail>;
  if (typeof CustomEvent === 'function') {
    event = new CustomEvent(type, { bubbles: true, cancelable: true, detail });
  } else {
    // IE 10 and 11
    event = document.createEvent('CustomEvent');
    event.initCustomEvent(type, true, true, detail);
  }
  target.dispatchEvent(event);
};

export default class VanillaTree {
  /** The element the tree is rendered into. */
  container: Element;
  /** The tree's root list, `ul.vtree`. */
  tree: HTMLElement;
  placeholder?: string;
  /** The options each leaf was added with, by id. */
  leafs: Record<string, LeafOptions>;

  _options: VanillaTreeOptions;
  _nodes: Record<string, HTMLElement>;
  _lazy: Record<string, LazyState>;
  _prefix: string;
  _count: number;
  _selected: string | null;
  _tabbable: string | null;
  _menu: HTMLElement | null;
  _destroyed: boolean;
  _onClick: (evt: MouseEvent) => void;
  _onKeyDown: (evt: KeyboardEvent) => void;
  _onFocus: (evt: FocusEvent) => void;
  _onContextMenu: (evt: MouseEvent) => void;
  _onDocumentClick: (evt: MouseEvent) => void;
  _onScheme: () => void;
  _scheme: MediaQueryList | null;

  constructor(container: Root, options?: VanillaTreeOptions) {
    const element = $(container)[0];
    if (!element) throw Error(`VanillaTree: no element for ${String(container)}`);
    this.container = element;
    this._options = options || {};
    this.placeholder = this._options.placeholder;
    this.leafs = Object.create(null);
    this._nodes = Object.create(null);
    this._lazy = Object.create(null);
    this._prefix = `vtree-${++instances}-`;
    this._count = 0;
    this._selected = null;
    this._tabbable = null;
    this._menu = null;
    this._scheme = null;
    this._destroyed = false;

    const tree = create('ul', 'vtree', { role: 'tree' });
    this.tree = tree;
    this._onClick = (evt) => this._click(evt);
    this._onKeyDown = (evt) => this._keyDown(evt);
    this._onFocus = (evt) => this._focusIn(evt);
    this._onContextMenu = (evt) => this._contextMenu(evt);
    this._onDocumentClick = (evt) => {
      if (evt.button !== 2) this._closeMenu();
    };
    this._onScheme = () => setClass(tree, 'vtree-dark', !!this._scheme?.matches);

    tree.addEventListener('click', this._onClick);
    tree.addEventListener('keydown', this._onKeyDown);
    tree.addEventListener('focus', this._onFocus, true);
    if (this._options.contextmenu) {
      tree.addEventListener('contextmenu', this._onContextMenu);
      document.addEventListener('click', this._onDocumentClick);
    }

    const { theme } = this._options;
    if (theme === 'dark') tree.classList.add('vtree-dark');
    else if (theme === 'auto' && typeof matchMedia === 'function') {
      this._scheme = matchMedia('(prefers-color-scheme: dark)');
      // addListener: Safari before 14 has no addEventListener on a media query list
      this._scheme.addListener(this._onScheme);
      this._onScheme();
    }

    element.appendChild(tree);
    this._placeholder();
  }

  /** The leaf's `li` element; throws for an unknown id unless `notThrow` is set. */
  getLeaf(id: Key, notThrow: true): HTMLElement | undefined;
  getLeaf(id: Key, notThrow?: boolean): HTMLElement;
  getLeaf(id: Key, notThrow?: boolean): HTMLElement | undefined {
    const leaf = this._nodes[id];
    if (!leaf && !notThrow) throw Error(`No VanillaTree leaf with id "${id}"`);
    return leaf;
  }

  /** The `ul` holding the leaf's children (created when missing), or the root list without an id. */
  getChildList(id?: Key | null): HTMLElement {
    if (id == null) return this.tree;
    const leaf = this.getLeaf(id);
    let list = this._subtree(leaf);
    if (!list) list = leaf.appendChild(create('ul', 'vtree-subtree', { role: 'group' }));
    return list;
  }

  /** The id of the leaf's parent, `null` for a root leaf. */
  getParent(id: Key): string | null {
    const list = this.getLeaf(id).parentNode as HTMLElement;
    return list === this.tree ? null : this._id(list.parentNode as HTMLElement);
  }

  /** Ids from the root leaf down to the leaf itself. */
  getPath(id: Key): string[] {
    const path: string[] = [];
    for (let current: string | null = this._id(this.getLeaf(id)); current !== null; current = this.getParent(current)) {
      path.unshift(current);
    }
    return path;
  }

  /** The id of the selected leaf, `null` when none is. */
  getSelected(): string | null {
    return this._selected;
  }

  /** Whether the leaf has children in the DOM (loaded pages or added leaves). */
  hasChildren(id: Key): boolean {
    const list = this._subtree(this.getLeaf(id));
    return !!list && list.children.length > 0;
  }

  add(options: LeafOptions): this {
    const id = options.id == null || options.id === '' ? this._newId() : String(options.id);
    if (this._nodes[id]) throw Error(`VanillaTree leaf with id "${id}" already exists`);
    const parentList = this.getChildList(options.parent);
    const labelId = this._prefix + ++this._count;
    const leaf = create('li', 'vtree-leaf', {
      'data-vtree-id': id,
      role: 'treeitem',
      tabindex: '-1',
      'aria-labelledby': labelId
    });
    leaf.appendChild(create('span', 'vtree-toggle', { 'aria-hidden': 'true' }));
    write(leaf.appendChild(create('a', 'vtree-leaf-label', { id: labelId })), options.label, options.html);
    if (options.selectable !== false) leaf.setAttribute('aria-selected', 'false');
    if (!options.opened) leaf.classList.add('closed');

    parentList.appendChild(leaf);
    this._nodes[id] = leaf;
    this.leafs[id] = options;
    if (options.lazy === true) {
      this._lazy[id] = this._newLazyState();
      // a lazy leaf is expandable before its first page arrives, with an accurate aria-expanded
      this._sync(leaf);
    }
    if (parentList !== this.tree) this._sync(parentList.parentNode as HTMLElement);

    if (options.selected) this.select(id);
    this._placeholder()._fixTabbable();
    dispatch(leaf, 'add', id);
    return this;
  }

  /** Moves the leaf under another parent, or to the root without `parentId`. */
  move(id: Key, parentId?: Key | null): this {
    const leaf = this.getLeaf(id);
    const key = this._id(leaf);
    if (parentId != null) {
      for (
        let current: string | null = this._id(this.getLeaf(parentId));
        current !== null;
        current = this.getParent(current)
      ) {
        if (current === key) throw Error(`VanillaTree can't move leaf "${key}" into itself`);
      }
    }
    const oldList = leaf.parentNode as HTMLElement;
    this.getChildList(parentId).appendChild(leaf);
    this.leafs[key].parent = parentId == null ? undefined : String(parentId);
    this._syncList(oldList);
    this._syncList(leaf.parentNode as HTMLElement);
    this._placeholder()._fixTabbable();
    dispatch(leaf, 'move', key);
    return this;
  }

  /** Removes the leaf and its children; in-flight lazy requests for the whole subtree are invalidated. */
  remove(id: Key): this {
    const leaf = this.getLeaf(id);
    const key = this._id(leaf);
    const list = leaf.parentNode as HTMLElement;
    if (this._menu && leaf.contains(this._menu)) this._closeMenu();
    const removed = [leaf, ...$(leaf.querySelectorAll('li.vtree-leaf'))];
    for (const node of removed) {
      const nodeId = this._id(node);
      // invalidate before dropping the state: waiters resolve with this and stale pages are dropped
      this._invalidateLazy(nodeId);
      delete this._nodes[nodeId];
      delete this.leafs[nodeId];
      delete this._lazy[nodeId];
      if (this._selected === nodeId) this._selected = null;
      if (this._tabbable === nodeId) this._tabbable = null;
    }
    const focused = leaf.contains(document.activeElement);
    list.removeChild(leaf);
    this._syncList(list);
    this._placeholder()._fixTabbable();
    if (focused && this._tabbable !== null) this._nodes[this._tabbable].focus();
    dispatch(this.tree, 'remove', key);
    return this;
  }

  /**
   * Shows the leaf's children. For a lazy leaf the first page (or the cursor whose request was
   * interrupted by a close) is requested; this method returns synchronously and never rejects.
   */
  open(id: Key): this {
    const leaf = this.getLeaf(id);
    const key = this._id(leaf);
    leaf.classList.remove('closed');
    this._sync(leaf);
    const state = this._lazy[key];
    if (this.leafs[key].lazy === true && state && !state.exhausted && !state.request && state.needRequest) {
      // programmatic open has no focus intention; the catch keeps background failures quiet
      void this._startRequest(key).catch(() => {});
    }
    dispatch(leaf, 'open', key);
    return this;
  }

  /** Hides the leaf's children; an in-flight page request is aborted and its focus intention dropped. */
  close(id: Key): this {
    const leaf = this.getLeaf(id);
    const key = this._id(leaf);
    leaf.classList.add('closed');
    this._invalidateLazy(key);
    this._sync(leaf);
    const active = document.activeElement;
    if (active !== leaf && leaf.contains(active)) leaf.focus();
    this._fixTabbable();
    dispatch(leaf, 'close', key);
    return this;
  }

  /** Opens a closed leaf, closes an open one. */
  toggle(id: Key): this {
    return has(this.getLeaf(id), 'closed') ? this.open(id) : this.close(id);
  }

  /**
   * Requests the next page of a lazy leaf. Resolves with this tree after a successful commit or when
   * the branch is already exhausted / the request was invalidated; rejects with the original error
   * when the current request fails. Requests for the same node and cursor are shared.
   */
  loadMore(id: Key): Promise<this> {
    const leaf = this.getLeaf(id);
    const key = this._id(leaf);
    const state = this._lazy[key];
    if (!state || this._options.loadChildren == null) return Promise.resolve(this);
    if (state.exhausted) return Promise.resolve(this);
    if (state.request) return state.request.whenDone as Promise<this>;
    return this._startRequest(key);
  }

  /** Selects the leaf; does nothing for a leaf added with `selectable: false`. */
  select(id: Key): this {
    const leaf = this.getLeaf(id);
    const key = this._id(leaf);
    if (this.leafs[key].selectable === false || this._selected === key) return this;
    if (this._selected !== null) {
      const previous = this._nodes[this._selected];
      previous.classList.remove('vtree-selected');
      previous.setAttribute('aria-selected', 'false');
    }
    leaf.classList.add('vtree-selected');
    leaf.setAttribute('aria-selected', 'true');
    this._selected = key;
    this._setTabbable(key);
    this._fixTabbable();
    dispatch(leaf, 'select', key);
    return this;
  }

  /** Removes the tree from the page and every listener it added; the instance can't be used after it. */
  destroy(): void {
    const { tree } = this;
    this._closeMenu();
    for (const id of Object.keys(this._lazy)) this._invalidateLazy(id);
    this._lazy = Object.create(null);
    this._destroyed = true;
    tree.removeEventListener('click', this._onClick);
    tree.removeEventListener('keydown', this._onKeyDown);
    tree.removeEventListener('focus', this._onFocus, true);
    tree.removeEventListener('contextmenu', this._onContextMenu);
    document.removeEventListener('click', this._onDocumentClick);
    if (this._scheme) this._scheme.removeListener(this._onScheme);
    this._scheme = null;
    if (tree.parentNode) tree.parentNode.removeChild(tree);
    this.leafs = Object.create(null);
    this._nodes = Object.create(null);
    this._selected = null;
    this._tabbable = null;
  }

  _id(leaf: Element): string {
    return leaf.getAttribute('data-vtree-id') as string;
  }

  _newId(): string {
    let id: string;
    do id = `vtree-${++this._count}`;
    while (this._nodes[id]);
    return id;
  }

  _subtree(leaf: Element): HTMLElement | undefined {
    const { children } = leaf;
    for (let i = 0; i < children.length; i++) if (has(children[i], 'vtree-subtree')) return children[i] as HTMLElement;
  }

  _newLazyState(): LazyState {
    return {
      cursor: null,
      exhausted: false,
      needRequest: true,
      consumed: new Set<string>(),
      request: null,
      intent: null
    };
  }

  // a lazy branch keeps its expand affordance until a terminal empty page arrives
  _lazyExpandable(id: string): boolean {
    const state = this._lazy[id];
    return !!state && !state.exhausted;
  }

  // the leaf's has-children class and aria-expanded follow its child list, or its lazy state
  _sync(leaf: HTMLElement): void {
    const id = this._id(leaf);
    const parent = this.hasChildren(id);
    const lazy = this.leafs[id]?.lazy === true && this._lazyExpandable(id);
    const expandable = parent || lazy;
    setClass(leaf, 'vtree-has-children', expandable);
    if (expandable) leaf.setAttribute('aria-expanded', String(!has(leaf, 'closed')));
    else leaf.removeAttribute('aria-expanded');
  }

  _syncList(list: HTMLElement): void {
    if (list !== this.tree) this._sync(list.parentNode as HTMLElement);
  }

  _placeholder(): this {
    const { tree } = this;
    const current = $('.vtree-placeholder', tree)[0];
    const empty = !$('li.vtree-leaf', tree).length;
    if (empty && this.placeholder && !current) {
      write(tree.appendChild(create('li', 'vtree-placeholder', { role: 'none' })), this.placeholder);
    } else if (!empty && current) {
      tree.removeChild(current);
    }
    return this;
  }

  // the leaf itself, or its outermost closed ancestor when a parent hides it
  _visible(leaf: HTMLElement): HTMLElement {
    let visible = leaf;
    for (let node = leaf.parentNode as HTMLElement; node !== this.tree; node = node.parentNode as HTMLElement) {
      if (has(node, 'vtree-leaf') && has(node, 'closed')) visible = node;
    }
    return visible;
  }

  // a list of the visible leaves, top to bottom, as the keyboard walks them
  _visibleLeaves(): HTMLElement[] {
    const leaves: HTMLElement[] = [];
    const walk = (list: Element) => {
      const { children } = list;
      for (let i = 0; i < children.length; i++) {
        // only leaves: the placeholder is there only while there are none
        const leaf = children[i] as HTMLElement;
        leaves.push(leaf);
        const subtree = this._subtree(leaf);
        if (subtree && !has(leaf, 'closed')) walk(subtree);
      }
    };
    walk(this.tree);
    return leaves;
  }

  // one leaf has tabindex 0, so Tab reaches the tree once (roving tabindex)
  _setTabbable(id: string): void {
    if (this._tabbable === id) return;
    if (this._tabbable !== null) this._nodes[this._tabbable].setAttribute('tabindex', '-1');
    this._tabbable = id;
    this._nodes[id].setAttribute('tabindex', '0');
  }

  // the tabbable leaf stays visible: a closed parent takes it over, and an empty slot goes to the selected or first leaf
  _fixTabbable(): void {
    const id = this._tabbable ?? this._selected;
    if (id !== null && this._nodes[id]) {
      this._setTabbable(this._id(this._visible(this._nodes[id])));
    } else {
      const first = $('li.vtree-leaf', this.tree)[0];
      if (first) this._setTabbable(this._id(first));
    }
  }

  _focus(leaf: HTMLElement): void {
    this._setTabbable(this._id(leaf));
    leaf.focus();
  }

  // the leaf of this tree an event happened in; with a class name, only inside an element with that class
  _leafOf(target: EventTarget | null, className?: string): HTMLElement | undefined {
    let matched = !className;
    for (let node = target as HTMLElement | null; node && node !== this.tree; node = node.parentNode as HTMLElement) {
      if (has(node, 'vtree-contextmenu')) return;
      if (className && has(node, className)) matched = true;
      // a leaf of another tree, rendered inside a label's HTML, is not this tree's
      if (has(node, 'vtree-leaf')) return matched && this._nodes[this._id(node)] === node ? node : undefined;
    }
  }

  _click(evt: MouseEvent): void {
    const toggled = this._leafOf(evt.target, 'vtree-toggle');
    if (toggled) {
      this.toggle(this._id(toggled));
      return;
    }
    const labelled = this._leafOf(evt.target, 'vtree-leaf-label');
    if (!labelled) return;
    const id = this._id(labelled);
    if (this.leafs[id].selectable === false) {
      if (this.hasChildren(id) || (this.leafs[id].lazy === true && this._lazyExpandable(id))) this.toggle(id);
    } else this.select(id);
  }

  _focusIn(evt: FocusEvent): void {
    const leaf = this._leafOf(evt.target);
    if (leaf && leaf === evt.target) this._setTabbable(this._id(leaf));
  }

  // Drop every pending keyboard focus intention: the newest navigation gesture wins. The anchor
  // check at commit time is the backstop for mouse focus changes and focus leaving the tree.
  _clearIntents(): void {
    for (const id of Object.keys(this._lazy)) this._lazy[id].intent = null;
  }

  _armFirstChildIntent(id: string): void {
    const state = this._lazy[id];
    if (!state) return;
    state.intent = { kind: 'first-child', anchorId: id };
    void this._startRequest(id).catch(() => {});
  }

  _armPageIntent(branchId: string, anchorId: string): void {
    const state = this._lazy[branchId];
    if (!state) return;
    state.intent = { kind: 'page', anchorId };
    void this._startRequest(branchId).catch(() => {});
  }

  // The deepest expanded lazy branch whose currently loaded content ends at `leaf`. The probe is
  // the next visible leaf: if it belongs to the candidate branch, the branch has a later node and
  // a plain ArrowDown move is enough; otherwise `leaf` is the branch's page end.
  _pageEndBranch(leaf: HTMLElement, leaves: HTMLElement[], index: number): HTMLElement | null {
    if (index < 0) return null;
    const next = index < leaves.length - 1 ? leaves[index + 1] : null;
    const candidates: HTMLElement[] = [leaf];
    for (let node = leaf.parentNode as HTMLElement | null; node && node !== this.tree; node = node.parentNode as HTMLElement) {
      if (has(node, 'vtree-leaf')) candidates.push(node);
    }
    for (const candidate of candidates) {
      const cid = this._id(candidate);
      const state = this._lazy[cid];
      if (
        this.leafs[cid]?.lazy === true &&
        state &&
        !state.exhausted &&
        !has(candidate, 'closed') &&
        (!next || !candidate.contains(next))
      ) {
        return candidate;
      }
    }
    return null;
  }

  _keyDown(evt: KeyboardEvent): void {
    const leaf = evt.target as HTMLElement;
    if (!has(leaf, 'vtree-leaf') || this._leafOf(leaf) !== leaf) return;
    const key = keyOf(evt);
    const id = this._id(leaf);
    if (NAV_KEYS.has(key)) this._clearIntents();

    const hasKids = this.hasChildren(id);
    const closed = has(leaf, 'closed');
    const opened = hasKids && !closed;
    const leaves = this._visibleLeaves();
    const index = leaves.indexOf(leaf);

    if (key === 'ArrowDown') {
      const pageBranch = this._pageEndBranch(leaf, leaves, index);
      if (pageBranch) {
        // hold focus on the page-end node; the commit moves it to the new page's first node
        this._armPageIntent(this._id(pageBranch), id);
      } else if (index < leaves.length - 1) {
        this._focus(leaves[index + 1]);
      }
    } else if (key === 'ArrowUp') {
      if (index > 0) this._focus(leaves[index - 1]);
    } else if (key === 'Home') {
      if (leaves.length) this._focus(leaves[0]);
    } else if (key === 'End') {
      if (leaves.length) this._focus(leaves[leaves.length - 1]);
    } else if (key === 'ArrowRight') {
      if (this.leafs[id].lazy === true) {
        if (!closed) {
          // already expanded: enter the loaded first child, or wait for the empty branch's page
          if (hasKids) this._focus(leaves[index + 1]);
          else if (this._lazy[id] && !this._lazy[id].exhausted) this._armFirstChildIntent(id);
        } else {
          // first expansion press only opens and requests page one; focus stays on the parent
          this.open(id);
        }
      } else if (opened) {
        this._focus(leaves[index + 1]);
      } else if (hasKids) {
        this.open(id);
      }
    } else if (key === 'ArrowLeft') {
      const lazyOpen = this.leafs[id].lazy === true && !closed;
      if (opened || lazyOpen) {
        this.close(id);
      } else {
        const parentId = this.getParent(id);
        if (parentId !== null) this._focus(this._nodes[parentId]);
      }
    } else if (key === 'Enter' || key === ' ') {
      if (this.leafs[id].selectable !== false) this.select(id);
      else if (hasKids || (this.leafs[id].lazy === true && this._lazyExpandable(id))) this.toggle(id);
    } else if (key === 'ContextMenu' || (key === 'F10' && evt.shiftKey)) {
      if (!this._options.contextmenu) return;
      this._openMenu(leaf);
    } else return;
    evt.preventDefault();
  }

  /** Starts the single shared request for the branch's current cursor and returns its settlement promise. */
  _startRequest(id: string): Promise<this> {
    const state = this._lazy[id];
    if (!state || state.exhausted) return Promise.resolve(this);
    if (state.request) return state.request.whenDone as Promise<this>;
    const loader = this._options.loadChildren;
    const leaf = this._nodes[id];
    if (typeof loader !== 'function' || !leaf) return Promise.resolve(this);

    let resolveDone!: (value: this) => void;
    let rejectDone!: (reason?: unknown) => void;
    const whenDone = new Promise<this>((resolve, reject) => {
      resolveDone = resolve;
      rejectDone = reject;
    });
    const controller = new AbortController();
    const req: LazyPageRequest = {
      cursor: state.cursor,
      controller,
      whenDone,
      resolve: resolveDone as (value?: unknown) => void,
      reject: rejectDone,
      invalid: false
    };
    state.request = req;
    state.needRequest = false;
    leaf.setAttribute('aria-busy', 'true');
    leaf.classList.add('vtree-loading');

    let pagePromise: Promise<LoadChildrenPage>;
    try {
      pagePromise = Promise.resolve(loader(id, { cursor: state.cursor, signal: controller.signal }));
    } catch (error) {
      this._failRequest(id, req, error);
      return whenDone;
    }
    pagePromise.then(
      (page) => {
        try {
          this._settlePage(id, req, page);
        } catch (error) {
          this._failRequest(id, req, error);
        }
      },
      (error) => this._failRequest(id, req, error)
    );
    return whenDone;
  }

  // Validates the whole page before anything is inserted: ids must be explicit, non-empty, unique
  // inside the page and absent from the tree; the cursor must not loop back to a consumed one.
  _validatePage(state: LazyState, req: LazyPageRequest, page: unknown): { items: LeafOptions[]; nextCursor: string | null } {
    if (!page || typeof page !== 'object') throw Error('VanillaTree: loadChildren did not return a page object');
    const result = page as Partial<LoadChildrenPage>;
    const { nextCursor } = result;
    if (nextCursor !== null && (typeof nextCursor !== 'string' || nextCursor === '')) {
      throw Error('VanillaTree: loadChildren page has an invalid nextCursor');
    }
    if (typeof nextCursor === 'string') {
      if (nextCursor === req.cursor) throw Error('VanillaTree: nextCursor equals the cursor of this request');
      if (state.consumed.has(nextCursor)) throw Error('VanillaTree: nextCursor returns to a consumed cursor');
    }
    const { items } = result;
    if (!Array.isArray(items)) throw Error('VanillaTree: loadChildren page items must be an array');
    const seen = new Set<string>();
    for (const item of items) {
      if (!item || typeof item !== 'object') throw Error('VanillaTree: page item must be an object');
      const rawId = (item as LeafOptions).id;
      if (
        rawId === undefined ||
        rawId === null ||
        (typeof rawId === 'string' && rawId === '') ||
        (typeof rawId !== 'string' && typeof rawId !== 'number')
      ) {
        throw Error('VanillaTree: page item must have an explicit non-empty id');
      }
      const key = String(rawId);
      if (seen.has(key)) throw Error(`VanillaTree: duplicate page item id "${key}"`);
      seen.add(key);
      if (this._nodes[key]) throw Error(`VanillaTree: page item id "${key}" already exists in the tree`);
    }
    return { items: items as LeafOptions[], nextCursor };
  }

  _settlePage(id: string, req: LazyPageRequest, page: unknown): void {
    const state = this._lazy[id];
    // aborted, invalidated, removed/rebuilt or destroyed: the result is silently dropped
    if (this._destroyed || !state || state.request !== req || req.invalid) return;
    const validated = this._validatePage(state, req, page);

    state.request = null;
    state.needRequest = false;
    const leaf = this._nodes[id];
    leaf?.removeAttribute('aria-busy');
    leaf?.classList.remove('vtree-loading');
    if (req.cursor !== null) state.consumed.add(req.cursor);
    state.cursor = validated.nextCursor;
    state.exhausted = validated.nextCursor === null;

    // Validation passed for the whole page, so the commit is atomic in practice: every id is new.
    const firstId =
      validated.items.length > 0 && validated.items[0].id != null ? String(validated.items[0].id) : null;
    for (const item of validated.items) {
      // the component owns the parent: page items always attach to the requesting branch
      this.add({ ...item, parent: id });
    }
    if (leaf) this._sync(leaf);
    this._fixTabbable();

    const intent = state.intent;
    state.intent = null;
    let focusedTarget = false;
    if (intent) focusedTarget = this._applyIntent(id, intent, firstId);
    if (!focusedTarget && validated.items.length === 0 && !state.exhausted) {
      // an empty page with another cursor: keep the waiting intention and chain the next page
      state.intent = intent ?? { kind: 'page', anchorId: id };
      void this._startRequest(id).catch(() => {});
    }

    req.resolve(this);
  }

  _failRequest(id: string, req: LazyPageRequest, error: unknown): void {
    const state = this._lazy[id];
    if (this._destroyed || !state || state.request !== req || req.invalid) return;
    state.request = null;
    state.needRequest = true;
    state.intent = null;
    const leaf = this._nodes[id];
    if (leaf) {
      leaf.removeAttribute('aria-busy');
      leaf.classList.remove('vtree-loading');
    }
    // existing children, the cursor and focus are untouched; the next action retries this page
    this._dispatchLoadError(id, error);
    req.reject(error);
  }

  // close/remove/destroy: abort the request, cancel the wait and release every loadMore waiter with this
  _invalidateLazy(id: string): void {
    const state = this._lazy[id];
    if (!state) return;
    const req = state.request;
    state.request = null;
    state.needRequest = true;
    state.intent = null;
    const leaf = this._nodes[id];
    if (leaf) {
      leaf.removeAttribute('aria-busy');
      leaf.classList.remove('vtree-loading');
    }
    if (req) {
      req.invalid = true;
      try {
        req.controller.abort();
      } catch {
        // abort is best effort; the invalid flag already drops the late result
      }
      req.resolve(this);
    }
  }

  _dispatchLoadError(id: string, error: unknown): void {
    const detail: VanillaTreeLoadErrorDetail = { id, error };
    let event: CustomEvent<VanillaTreeLoadErrorDetail>;
    if (typeof CustomEvent === 'function') {
      event = new CustomEvent('vtree-loaderror', { bubbles: true, cancelable: true, detail });
    } else {
      event = document.createEvent('CustomEvent');
      event.initCustomEvent('vtree-loaderror', true, true, detail);
    }
    (this._nodes[id] || this.tree).dispatchEvent(event);
  }

  // Async refocus only when the user is still at the waiting anchor, the branch is open and the
  // tree still owns every node; otherwise the committed page stays in the tree without stealing focus.
  // Returns whether focus moved to a node of the committed page.
  _applyIntent(branchId: string, intent: LazyIntent, firstId: string | null): boolean {
    const branch = this._nodes[branchId];
    const anchor = this._nodes[intent.anchorId];
    if (this._destroyed || !branch || !anchor) return false;
    if (has(branch, 'closed')) return false;
    if (document.activeElement !== anchor) return false;

    let targetId = firstId != null && this._nodes[firstId] ? firstId : this._firstChildId(branchId);
    if (!targetId && this._lazy[branchId]?.exhausted) {
      // the wait ended on a terminal empty page: complete the deferred ArrowDown by moving to the
      // next visible leaf after the anchor (the outer sibling)
      const leaves = this._visibleLeaves();
      const at = leaves.indexOf(anchor);
      if (at >= 0 && at < leaves.length - 1) targetId = this._id(leaves[at + 1]);
    }
    if (targetId && this._nodes[targetId]) {
      this._focus(this._nodes[targetId]);
      return true;
    }
    return false;
  }

  _firstChildId(branchId: string): string | null {
    const branch = this._nodes[branchId];
    const list = branch ? this._subtree(branch) : undefined;
    if (list) {
      for (const child of Array.prototype.slice.call(list.children) as HTMLElement[]) {
        if (has(child, 'vtree-leaf')) return this._id(child);
      }
    }
    return null;
  }

  _contextMenu(evt: MouseEvent): void {
    const leaf = this._leafOf(evt.target, 'vtree-leaf-label');
    if (!leaf) return;
    evt.preventDefault();
    evt.stopPropagation();
    this._openMenu(leaf);
  }

  _openMenu(leaf: HTMLElement): void {
    // one context menu on the page at a time, as a native one
    for (const open of $('.vtree-contextmenu')) (open.parentNode as Element).removeChild(open);
    const id = this._id(leaf);
    const label = $('.vtree-leaf-label', leaf)[0] as HTMLElement;
    const menu = create('menu', 'vtree-contextmenu', { role: 'menu' });
    this._menu = menu;
    menu.style.top = `${label.offsetTop + label.getBoundingClientRect().height}px`;
    menu.style.left = `${label.offsetLeft}px`;
    menu.style.display = 'block';

    const items = (this._options.contextmenu as ContextMenuItem[]).map((item) => {
      const element = menu.appendChild(create('li', 'vtree-contextmenu-item', { role: 'menuitem', tabindex: '-1' }));
      write(element, item.label, item.html);
      element.addEventListener('click', () => {
        // focus goes back to the leaf before the action, which may move it on
        this._closeMenu();
        leaf.focus();
        item.action.call(item, id);
      });
      return element;
    });

    menu.addEventListener('keydown', (evt) => {
      const key = keyOf(evt);
      const index = items.indexOf(evt.target as HTMLElement);
      if (key === 'ArrowDown') items[(index + 1) % items.length].focus();
      else if (key === 'ArrowUp') items[(index + items.length - 1) % items.length].focus();
      else if (key === 'Home') items[0].focus();
      else if (key === 'End') items[items.length - 1].focus();
      else if (key === 'Enter' || key === ' ') items[index].click();
      else if (key === 'Escape' || key === 'Tab') {
        this._closeMenu();
        leaf.focus();
      } else return;
      evt.preventDefault();
      evt.stopPropagation();
    });

    leaf.appendChild(menu);
    if (items.length) items[0].focus();
  }

  _closeMenu(): void {
    const menu = this._menu;
    if (menu?.parentNode) menu.parentNode.removeChild(menu);
    this._menu = null;
  }
}

export { VanillaTree };
