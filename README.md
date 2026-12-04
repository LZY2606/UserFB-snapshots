# VanillaTree

[![npm](https://img.shields.io/npm/v/vanillatree.svg)](https://www.npmjs.com/package/vanillatree)
[![CI](https://github.com/finom/vanillatree/actions/workflows/ci.yml/badge.svg)](https://github.com/finom/vanillatree/actions/workflows/ci.yml)
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/finom/vanillatree/badge)](https://scorecard.dev/viewer/?uri=github.com/finom/vanillatree)
[![OpenSSF Best Practices](https://www.bestpractices.dev/projects/15742/badge)](https://www.bestpractices.dev/projects/15742)

A tree view with no dependencies: one minified script (3.4 kB gzipped) and a stylesheet. Keyboard and screen reader support, a dark theme, TypeScript types. Runs in every current browser and in Internet Explorer 10 and 11.

**[Live demo](https://finom.github.io/vanillatree/)**

![VanillaTree in the light and the dark theme](https://finom.github.io/vanillatree/screenshot.png)

## Install

### npm

```sh
npm install vanillatree
```

```js
import VanillaTree from 'vanillatree';
import 'vanillatree/vanillatree.css';
```

CommonJS works too: `const VanillaTree = require('vanillatree');`. The types come with the package, for both.

### Script tag

```html
<link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/vanillatree@1/dist/vanillatree.css">
<script src="https://cdn.jsdelivr.net/npm/vanillatree@1/dist/vanillatree.min.js"></script>
<script>
  var tree = new VanillaTree('#tree');
</script>
```

The script defines a `VanillaTree` global. It also works with AMD loaders.

### ES module from a CDN

```html
<link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/vanillatree@1/dist/vanillatree.css">
<script type="module">
  import VanillaTree from 'https://cdn.jsdelivr.net/npm/vanillatree@1/dist/vanillatree.min.mjs';

  const tree = new VanillaTree('#tree');
</script>
```

## Browsers

| Build | Browsers |
| --- | --- |
| `vanillatree.min.js` (script tag, CommonJS, AMD) | Chrome, Edge, Firefox, Safari, iOS Safari, Chrome for Android, Internet Explorer 10 and 11 |
| `vanillatree.min.mjs` (ES module) | Browsers that run ES modules: Chrome 61+, Edge 16+, Firefox 60+, Safari 10.1+ |

In IE 10 and 11 the stylesheet uses plain colors, so the CSS variables below have no effect there.

## Usage

```js
const tree = new VanillaTree('#tree', {
  placeholder: 'Nothing here yet',
  contextmenu: [
    { label: 'Rename', action(id) { /* … */ } },
    { label: 'Remove', action(id) { tree.remove(id); } }
  ]
});

tree.add({ label: 'src', id: 'src', opened: true, selectable: false });
tree.add({ label: 'index.ts', id: 'index', parent: 'src', selected: true });
tree.add({ label: 'README.md' });
```

### Options

- `placeholder` (string): text shown while the tree has no leaves.
- `contextmenu` (array): a menu that opens on a right click on a label, on the context menu key, or on Shift+F10. Each item is `{ label, action(id), html? }`. `action` gets the leaf's id, and `this` is the item.
- `theme` (`'light'`, `'dark'` or `'auto'`): `'dark'` adds the `vtree-dark` class to the tree, and `'auto'` follows the system's `prefers-color-scheme`. The default is light. You can also put `vtree-dark` on any ancestor, such as `<html>`.
- `loadChildren(id, { cursor, signal })`: loads a page of children for a leaf added with `lazy: true`. Must return a promise of `{ items, nextCursor }`, where `items` are [leaf options](#leaf-options) (the component attaches them to `id`), and `nextCursor` is a non-empty string for the next page or `null` when the branch is exhausted. The first request uses `cursor: null`. `signal` is an `AbortSignal` aborted when the branch is closed, removed or destroyed before the page commits.

The first argument is a selector, an element, or an array-like of elements (the first one is used).

### Leaf options

`add(options)` takes:

- `label` (string, required): the text of the leaf.
- `id` (string or number): unique. When omitted, it is generated (`vtree-1`, `vtree-2`, …). An id that is already there throws.
- `parent` (id): the parent leaf. Without it, the leaf is a root leaf.
- `opened` (boolean): show the children. Leaves are closed by default.
- `selected` (boolean): select the leaf once it is added.
- `selectable` (boolean): `false` for a leaf that can't be selected, like a folder in a file picker. A click on its label opens or closes it.
- `html` (boolean): write `label` as HTML. Labels are text by default.
- `lazy` (boolean): the leaf's children are loaded page by page with the tree's `loadChildren` option. A lazy leaf stays expandable (with an accurate `aria-expanded`) even before its first page arrives; an empty page with `nextCursor: null` turns it into an ordinary leaf.

### Methods

Each method that changes the tree returns the tree, so calls chain. A method that gets an unknown id throws.

- `add(options)`: adds a leaf.
- `move(id, parentId)`: moves a leaf under another parent, or to the root without `parentId`. Moving a leaf under itself or its own child throws.
- `remove(id)`: removes a leaf and its children.
- `open(id)`, `close(id)`, `toggle(id)`: show or hide the children. `open` on a lazy leaf starts the first (or the interrupted) page request and still returns the tree synchronously; background failures are reported through `vtree-loaderror`, never as unhandled rejections.
- `loadMore(id)`: requests the next page of a lazy leaf and returns `Promise<this>`. It resolves with the tree after a successful commit, when the branch is exhausted, or when `close`/`remove`/`destroy` invalidates the request; it rejects with the original error when the current request fails. `open`, `loadMore` and the keyboard for the same node and cursor share one request.
- `select(id)`: selects a leaf. Does nothing for a leaf added with `selectable: false`.
- `getSelected()`: the id of the selected leaf, or `null`.
- `getParent(id)`: the parent's id, or `null` for a root leaf.
- `getPath(id)`: ids from the root leaf down to this one, as an array.
- `hasChildren(id)`: whether the leaf has children.
- `getLeaf(id, notThrow)`: the leaf's `li` element. With `notThrow`, an unknown id gives `undefined`.
- `getChildList(id)`: the `ul` with the leaf's children, made when missing. Without an id, the root list.
- `destroy()`: removes the tree from the page and every listener it added, including the one on `document` for the context menu. Call it before you drop a tree that has a context menu, or the listener stays.

Properties: `container` (the element you passed), `tree` (the root `ul.vtree`), `leafs` (the options each leaf was added with, by id).

### Events

Events are dispatched on the leaf, or on the root list for `vtree-remove`, and bubble. The leaf's id is in `evt.detail.id`.

- `vtree-add`
- `vtree-move`
- `vtree-remove`
- `vtree-open`
- `vtree-close`
- `vtree-select`
- `vtree-loaderror`: a lazy page request failed or its page was invalid. `evt.detail` is `{ id, error }`; existing children, the cursor and focus are kept, the busy state is cleared, and the next action retries the same page.

```js
const container = document.querySelector('#tree');
container.addEventListener('vtree-select', (evt) => {
  console.log(`${evt.detail.id} is selected`);
});
```

## Lazy pagination

Large directories don't have to be rendered in one go. Mark a leaf `lazy: true` and provide `loadChildren`:

```js
const tree = new VanillaTree('#tree', {
  loadChildren(id, { cursor, signal }) {
    return fetch(`/api/dir/${encodeURIComponent(id)}?cursor=${cursor ?? ''}`, { signal })
      .then((response) => response.json());
    // resolves to { items: LeafOptions[], nextCursor: string | null }
  }
});

tree.add({ id: 'src', label: 'src/', lazy: true });
```

The component forces the requesting leaf as the parent of every page item. A page is validated as a whole before anything is inserted: every item needs an explicit non-empty id that is unique inside the page and absent from the tree, and `nextCursor` must be a non-empty string (or `null`) that neither equals the current request cursor nor returns to a cursor already consumed. Concurrent `open`, `loadMore` and keyboard triggers for the same node and page share one request and append the page only once.

While a page is loading, the parent `treeitem` has `aria-busy="true"` (and the `vtree-loading` class); the stylesheet turns the existing expand toggle into a CSS spinner, so no loading placeholder or extra navigable node enters the visible sequence. A lazy branch stays expandable with an accurate `aria-expanded` until an empty page with `nextCursor: null` turns it into an ordinary leaf.

Keyboard behavior:

- `→` on a closed lazy leaf opens it and requests page one with `cursor: null`; that press only expands and leaves focus on the parent.
- `→` again on the expanded but still childless branch remembers the intent to enter the first child when the page commits.
- `↓` on the last visible descendant of an expanded lazy branch that still has pages requests the next page, holds focus on the page-end node, and moves focus to the first node of the new page on success. If several ancestors reach their page end at once, the deepest branch is served first. When the branch is exhausted, `↓` continues to the outer sibling.
- The asynchronous focus move happens only while the user is still at the waiting anchor, the branch is still open and no newer navigation intent exists. Pressing another navigation key, moving focus with the mouse, or moving focus out of the tree still commits the page, but focus is never stolen back. `loadMore` and programmatic `open` do not create a delayed focus intent.
- `close` (or `←` on an open lazy leaf), `remove` and `destroy` abort the in-flight request and cancel the waiting intent; successfully loaded pages are retained. Reopening continues with the cursor of the page that never committed. `remove` invalidates the whole subtree, so an old promise can never write into a node rebuilt with the same id.
- A failed request or an invalid page keeps the existing children, cursor and focus, clears the busy state and emits `vtree-loaderror` with `{ id, error }`; the next action retries the same page.

`node task_support/build-browser.mjs` generates `browser/vanillatree.js` (an importable ES module) from `src/vanillatree.ts`. The browser example [`examples/lazy-directory.html`](examples/lazy-directory.html) simulates a paginated, nested directory with latency and an optional flaky first request. Serve the repository root, for example `python3 -m http.server`, and open `examples/lazy-directory.html` to load directories continuously with the arrow keys. The five behavior groups are covered by `test/lazy-navigation.test.mjs`, run with `node task_support/run-target.mjs`.

## Keyboard and screen readers

The tree follows the [WAI-ARIA tree view pattern](https://www.w3.org/WAI/ARIA/apg/patterns/treeview/): `role="tree"`, `treeitem` and `group`, with `aria-expanded` and `aria-selected`. One leaf is in the tab order at a time.

| Key | Action |
| --- | --- |
| Tab | Into the tree: to the selected leaf, or the first one |
| ↓ ↑ | Next and previous visible leaf |
| → | Open a closed leaf; on an open one, go to its first child |
| ← | Close an open leaf; otherwise go to its parent |
| Home, End | First and last visible leaf |
| Enter, Space | Select; open or close a leaf that can't be selected |
| Shift+F10, context menu key | Open the context menu; arrows, Home, End, Enter, Space and Esc work inside it |

On `lazy` branches, `↓` at the end of the loaded page and `→` into an expanded empty branch transparently request the next page and move focus into the new nodes; see [Lazy pagination](#lazy-pagination) for the full flow.

Give the tree an accessible name, for example `tree.tree.setAttribute('aria-label', 'Project files')`.

## Styling

Every color is a CSS variable, set on `.vtree` or any ancestor:

```css
.vtree {
  --vtree-hover-background: #e7f4f9;
  --vtree-hover-outline: #d8f0fa;
  --vtree-selected-background: #beebff;
  --vtree-selected-outline: #99defd;
  --vtree-focus: #0b6bcb;
  --vtree-menu-background: #eee;
  --vtree-menu-border: #ccc;
  --vtree-menu-color: #333;
  --vtree-menu-active-background: #3399ff;
  --vtree-menu-active-color: #fff;
}
```

A variable set this way applies to both themes; set it inside `.vtree-dark` for the dark one only. The class names (`vtree-leaf`, `vtree-leaf-label`, `vtree-toggle`, `vtree-selected`, `closed`, `vtree-has-children`, `vtree-contextmenu`) are stable.

## Upgrading from 0.0.x

1.0.0 changes:

- A label is text. Pass `html: true` for a label written as HTML. The same goes for `placeholder` (always text) and context menu items.
- Adding a leaf with an id that is already there throws.
- `add` no longer fires `vtree-close` for each closed leaf it adds.
- The files moved to `dist/`: `vanillatree/vanillatree.css` still resolves through the package's exports; on a CDN use `dist/vanillatree.min.js` and `dist/vanillatree.css`.
- The root list has no padding of its own now.

The [CHANGELOG](./CHANGELOG.md) has the full list.

## License

MIT. The image sprite comes from the [jsTree](https://www.jstree.com/) project.
