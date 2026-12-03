# tParts() — structured translations for component-based renderers

`t()` returns one string. When a translated sentence has to contain a link, a bold word or another
component, applications often build that string from HTML and hand it to `innerHTML` (or
`dangerouslySetInnerHTML`). That is unsafe whenever any part of the string comes from data, and it
gives the translator no way to reorder the components.

`tParts(key, options)` is a structured alternative. It returns the translated message as a tree of
two node kinds:

- **text** nodes: `{ node: 'text', value }`. `value` is used as text and is never HTML-encoded;
- **slot** nodes: `{ node: 'slot', slot, component, children }`. `component` is the reference the
  caller registered for that slot name; `children` are the parts the translation put between
  `<name>` and `</name>`.

The caller renders the tree: text becomes a text node, a slot becomes the caller's component with
its children rendered inside. The translator can move a `<link>` anywhere in the sentence without
the application parsing HTML.

## Example

```js
const i18n = i18next.createInstance();
i18n.init({
  lng: 'en',
  resources: {
    en: {
      translation: {
        welcome: 'Welcome <link>{{user}}</link>, $t(common:terms)',
        files_one: 'one file',
        files_other: '{{count}} files',
      },
      common: { terms: 'Terms' },
    },
  },
});

const parts = i18n.tParts('welcome', {
  user: 'Ada',
  slots: { link: ({ children }) => createLink('#', children) },
});

// [
//   { node: 'text', value: 'Welcome ' },
//   { node: 'slot', slot: 'link', component: <Link>, children: [{ node: 'text', value: 'Ada' }] },
//   { node: 'text', value: ', Terms' },
// ]
```

A DOM renderer with `createTextNode` and an explicit component factory:

```js
import i18next from 'i18next';

const slotFactories = {
  link: (props) => {
    const anchor = document.createElement('a');
    anchor.href = props.href || '#';
    return anchor;
  },
  em: () => document.createElement('em'),
};

function renderParts(container, parts) {
  const frag = document.createDocumentFragment();
  const render = (nodes, parent) => {
    for (const node of nodes) {
      if (node.node === 'text') {
        // text is literal: no innerHTML, no entity decoding
        parent.appendChild(document.createTextNode(node.value));
      } else {
        const factory = node.component || slotFactories[node.slot];
        if (!factory) throw new Error(`no renderer for slot "${node.slot}"`);
        const element = factory({ slot: node.slot });
        render(node.children, element);
        parent.appendChild(element);
      }
    }
  };
  render(parts, frag);
  container.replaceChildren(frag);
}

const parts = i18next.tParts('welcome', {
  user: 'Ada',
  slots: {
    link: { component: slotFactories.link },
    em: { component: slotFactories.em },
  },
});
renderParts(document.querySelector('#app'), parts);
```

## Template syntax

- `<name>...</name>` opens and closes a slot. `name` must be registered for the call: either
  `slots: { name: Component }`, `slots: { name: { component, min, max } }`,
  `slotComponents: { name: Component }`, or as an option `name: Component` (when the name is not a
  translation option).
- Tags are slot names, **not HTML**: no attributes (`<link href="...">` is an error), no
  self-closing script-like elements. `<name/>` is an empty slot.
- `{{value}}` / `{{- value}}` and `{{value, formatter}}` are interpolation placeholders, resolved
  exactly as in `t()` (including `skipOnVariables` and missing-variable handling).
- `$t(key)` and `$t(key, { ...options })` are nested translations with their own namespace, language
  fallback, `count` and `context`. They contribute their own text and slot subtree but cannot close
  an outer message tag.

## What stays opaque

Interpolation values and formatter results are **opaque text**. A value that contains `</link>`,
`<admin>`, `{{x}}` or `$t(secret)` stays literal text inside its slot's children. `tParts()` never
calls `t()` and then parses the resulting string; it walks the resource template itself, so data
cannot become structure at any later stage.

Only JSON-expressible primitive values are accepted: strings, numbers, booleans and `null`/`undefined`.
An object or an array as an interpolation value or formatter result is an `invalid-value` error,
because it could smuggle structure into the tree. Component descriptions are references: tParts()
never calls them, and the functions inside a component description are the renderer's business.

## Options

All `t()` options work (`ns`, `lng`, `count`, `context`, `defaultValue`, `interpolation`,
`joinArrays`, `returnObjects` is not supported for the tree). Two additions:

- `slots: { name: Component | { component, render, min, max } }`
- `slotComponents: { name: Component }` for registrations that only declare a range.

`min` (default 0) and `max` (default `Infinity`) are checked on the **synthesized** tree, after the
plural/context branch and all nested translations are resolved. A slot occurring too rarely or too
often is a `slot-count` error. A slot only present in a plural branch that was not selected is not
checked.

## Errors

Structural problems throw a `PartTreeError` (the named export `PartTreeErrorClass`, `.name` is
`'PartTreeError'`, `.code` one of `unknown-slot`,
`invalid-slot`, `unpaired-tag`, `invalid-tag`, `slot-count`, `invalid-value`, `unsupported-value`,
`unsupported-feature`). Each error carries the resource `key`, `ns`, `lng`, the 0-based template
`position` and the nesting `path` of resolved keys, root first. A translation is never silently
replaced with a fallback to hide a structural error.

## The result

`tParts()` returns an array of nodes. It also has read-only named fields describing the resource
that actually resolved: `key` (without the plural/context suffix), `exactKey` (with it), `lng`,
`ns` and `layers` (every layer, root first, each with `key`, `exactKey`, `lng`, `ns` and the nesting
`path`). Each node has a non-enumerable `_meta` with the same resource information and its template
position.

## Support range

- Interpolation values and formatter results: JSON primitives only (string, number, boolean,
  `null`/`undefined`). Synchronous formatters registered on the instance work; a formatter that
  returns an object/array or a function is an `invalid-value` error.
- Resources must be strings (or an array joined with `joinArrays`). Object/array resources are an
  `unsupported-value` error.
- Formatters on a `$t(...)` nesting chain (`$t(key),formatter`) are not supported: they are
  `unsupported-feature`.
- Everything else keeps `t()`'s behavior: namespaces and `fallbackNS`, language fallback, plurals,
  context, default values, parse-missing handlers and interpolation escaping configuration.
  Tree text is not HTML-encoded, so `escapeValue` has no visible effect on it.

## Types

The declarations ship in `index.d.ts` / `index.d.mts`: `PartTree`, `PartNode`, `PartTextNode`,
`PartSlotNode`, `PartLayer`, `PartTreeOptions`, `PartSlotConfig`, `PartTreeError`,
`PartTreeErrorClass` and `TFunctionParts`.
