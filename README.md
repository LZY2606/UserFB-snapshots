# autoComplete.js :sparkles:

[![License](https://img.shields.io/badge/License-Apache%202.0-blue.svg)](https://opensource.org/licenses/Apache-2.0)
[![GitHub package.json version](https://img.shields.io/github/package-json/v/TarekRaafat/autoComplete.js)](https://badge.fury.io/gh/tarekraafat%2FautoComplete.js)
[![npm](https://img.shields.io/npm/v/@tarekraafat/autocomplete.js)](https://badge.fury.io/js/%40tarekraafat%2Fautocomplete.js)
![100% Javascript](https://img.shields.io/github/languages/top/TarekRaafat/autoComplete.js?color=yellow)
![Zero Dependencies](https://img.shields.io/badge/Dependencies-0-blue.svg)
![Minified Size](https://img.shields.io/badge/Minified-~9%20KB-blue)
![Yes Maintained](https://img.shields.io/badge/Maintained%3F-yes-success)
[![](https://data.jsdelivr.com/v1/package/npm/@tarekraafat/autocomplete.js/badge)](https://www.jsdelivr.com/package/npm/@tarekraafat/autocomplete.js)
![npm](https://img.shields.io/npm/dm/@tarekraafat/autocomplete.js?label=npm)
[![Open Source Love](https://badges.frapsoft.com/os/v1/open-source.svg?v=103)](https://github.com/TarekRaafat/autoComplete.js)

<br>
<br>
<p align="center">
	<a href="https://tarekraafat.github.io/autoComplete.js/">
  		<img src="./docs/img/autoComplete.js.png" alt="autoComplete.js Design" width="50%">
	</a>
</p>
<br>
<br>

> Simple autocomplete pure vanilla Javascript library. :rocket:  <a href="https://tarekraafat.github.io/autoComplete.js/demo/" target="\_blank">Live Demo</a> **v10**

autoComplete.js is a simple, pure vanilla Javascript library progressively designed for speed, high versatility, and seamless integration with a wide range of projects & systems. <sub><sup>(Made for a better developer experience)</sub></sup>

## Features

-  Pure Vanilla Javascript
-  Zero Dependencies
-  Simple & Lightweight
-  Powerful Search Engine with two different modes
-  Diacritics Support
-  Debounce Support
-  Life Cycle Events
-  Useful plugin API
-  WAI-ARIA Compliant
-  Highly Customizable
-  Works on anything <small>(`<input>`, `<textarea>` and `contentEditable` elements)</small>
-  Well Documented

[![autoComplete.js Code Example](./docs/img/autoComplete.init.png "autoComplete.js Code Example")](https://codepen.io/tarekraafat/pen/rQopdW?editors=0010)

## How It Compares

| Library | Size (gzip) | Dependencies | Framework | Drop-in |
|---------|-------------|--------------|-----------|---------|
| **autoComplete.js** | **~3.7 KB** | **0** | **None (vanilla JS)** | **Yes** |
| Downshift | ~8 KB | 5 | React only | No |
| Tom Select | ~16 KB | 1 | None | Yes |
| Select2 | ~17 KB | jQuery | jQuery | Yes |
| Choices.js | ~20 KB | 0 | None | Yes |
| Algolia Autocomplete | ~25 KB | 5 | Any (Preact core) | Yes |
| react-select | ~27 KB | 9 | React only | Yes |

autoComplete.js is the smallest full-featured option in the category. See the [full comparison](https://tarekraafat.github.io/autoComplete.js/#/comparison) for details.

## Getting Started

### Installation:

#### CDN

`JS`

```html
<script src="https://cdn.jsdelivr.net/npm/@tarekraafat/autocomplete.js@10.2.11/dist/autoComplete.min.js"></script>
```

`CSS`

```html
<link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/@tarekraafat/autocomplete.js@10.2.11/dist/css/autoComplete.min.css">
```
#### Package Manager

-   <a href="https://www.npmjs.com/package/@tarekraafat/autocomplete.js">npm</a> install `(Node Package Manager)`

```shell
npm i @tarekraafat/autocomplete.js
```

-   <a href="https://yarn.pm/@tarekraafat/autocomplete.js">Yarn</a> install `(Javascript Package Manager)`

```shell
yarn add @tarekraafat/autocomplete.js
```

<!-- * * * -->

## Grouped (drill-down) mode

Set `grouping: true` to turn the combobox into a drill-down directory picker.
This mode expects `data.cache: false`, `data.keys: ["label"]` and `threshold: 0`,
and a source function `data.src(query, { groupId })`:

- `groupId` is `null` for the root scope and the entered group id inside a group.
- The root scope returns `{ kind: "group", id, label }` and/or `{ kind: "item", id, label }`.
- A group scope returns only `{ kind: "item", id, label }` records.
- `id` is a non-empty string unique within its scope; `label` may repeat.
- The source may return an array or a Promise; an empty query browses the scope.

Group rows are focusable scope entries, not values: activating one (mouse,
ArrowDown + Enter, or `select(index)`) emits `groupchange` with
`{ groupId, query }`, clears the input, fetches the group with an empty query,
and keeps the focus in the input. It never emits `selection` and never writes
the group label into the input. The active group name is shown next to the list
in a polite live region.

`currentGroup` is the active group id or `null`. `leaveGroup()` (or Escape
inside a group) restores the pre-entry root query, refetches root candidates and
restores the active group row by id when it still exists. The public API also
exposes `leaveGroup()`; Escape at the root keeps the existing clear-and-close
behavior.

Every new query, scope change, `close()` and `unInit()` revokes older pending
requests by identity (never by comparing query text), so a late success or
rejection cannot change the store, feedback, list, scope hint or reopen the
dropdown, and cannot emit `response`, `results`, `selection` or `fetcherror`.
IME composition invalidates in-flight work immediately; composition text does
not start the source, keys and mouse are inert while composing, and
`compositionend` searches once with the final text.

The current request failing closes the old list, clears the active row, keeps
the scope and input value, emits one `fetcherror` with `detail.error` set to the
original exception, and allows a retry. `aria-busy` is set on the input while a
request is pending and cleared on completion, failure or invalidation.
`aria-activedescendant` only points at a real, currently rendered row.

See `examples/grouped.html` for an operable demo and `tests/grouped.test.js`
for the event-level tests.

## Documentation:

-   For usage & configuration details check out **autoComplete.js** <a href="https://tarekraafat.github.io/autoComplete.js/">**docs** :notebook_with_decorative_cover:</a>
-   For upcoming releases and planned improvements check out the [**Roadmap**](./ROADMAP.md)

<!-- * * * -->

## Used By

[IBM Carbon](https://github.com/carbon-design-system/carbon-for-ibm-dotcom), [The Guardian](https://github.com/guardian), [Snapcraft (Canonical)](https://github.com/canonical/snapcraft.io), [Weblate](https://github.com/WeblateOrg/weblate), [Blockscout](https://github.com/blockscout/blockscout), [Eclipse Ditto](https://github.com/eclipse-ditto/ditto), and [2,400+ more projects](https://tarekraafat.github.io/autoComplete.js/#/used-by) across many industries and ecosystems.

* * *

## Support

Technical questions and support, please post your question on Stack Overflow using the below tag

- Stack Overflow [autoCompletejs][stackOverflow]


General questions or new ideas for `autoComplete.js` please start a discussion on Github using the below link

- Github [Discussions]

<!-- section links -->
[Discussions]: https://github.com/TarekRaafat/autoComplete.js/discussions
[stackoverflow]: https://stackoverflow.com/questions/tagged/autoCompletejs

* * *

## Author

**Tarek Raafat**

-   Email: tarek.m.raafat@gmail.com
-   Website: [tarekraafat.com](https://www.tarekraafat.com/)
-   Github: [github.com/TarekRaafat](https://github.com/TarekRaafat/)

* * *

## Also by the Author

| Project | Description |
|---------|-------------|
| [Eleva.js](https://github.com/TarekRaafat/eleva) | Ultra-lightweight (~2.5KB) pure vanilla JavaScript framework with signal-based reactivity |
| [Skalex.js](https://github.com/TarekRaafat/skalex) | AI-first, zero-dependency JavaScript database with vector search and encryption |

* * *

## License

Released under the [Apache 2.0 license](https://www.apache.org/licenses/LICENSE-2.0).

© 2026 [Tarek Raafat](https://www.tarekraafat.com)
