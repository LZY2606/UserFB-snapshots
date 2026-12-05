# linkify-element

[![npm version](https://badge.fury.io/js/linkify-element.svg)](https://www.npmjs.com/package/linkify-element)

[Linkify](https://linkify.js.org/) DOM Element Interface. Use `linkify-element` to detect URLs, email addresses and more within native HTML elements and replace them with anchor tags.

Note that `linkify-element` is included with `linkify-jquery`, so you do not have to install it if you are using `linkify-jquery`.

## Installation

Install from the command line with NPM

```
npm install linkifyjs linkify-element
```

Import into your JavaScript with `require`

```js
const linkifyElement = require('linkify-element');
```

or with ES modules

```js
import linkifyElement from 'linkify-element';
```

## Cross-inline-node mode

The default `linkifyElement(element, opts)` linkifies each text node
independently, so a URL split by inline markup is not recognized as one link
(e.g. `https://exa<strong>mple</strong>.org` leaves `https://exa` as a
fragment).

The cross-inline-node mode concatenates the text of maximal sequences of
ordinary inline nodes first, runs linkify on the combined string, and maps the
recognized token range back onto the original text nodes. The new anchor wraps
the exact mapped range while preserving the original inline elements
(`<strong>`, `<em>`, …) as the same DOM objects with their existing event
listeners; content is moved with DOM APIs, never replaced via `innerHTML`.

```js
import linkifyElement, { linkifyElementCross } from 'linkify-element';

// Option A: explicit entry point — returns an undo handle
const handle = linkifyElementCross(document.querySelector('#rich'), {
  className: 'link',
  target: '_blank',
});

handle.links; // [{ anchor, href, type, text }, ...]
handle.undo(); // remove only this run's anchors and restore original order/text

// Option B: switch the default entry point via an option (same handle return)
const handle2 = linkifyElement(el, { mode: 'cross-inline' }); // or { crossInline: true }
handle2.undo();
```

Concatenation stops at block boundaries, `<br>`, existing `<a>`, `<code>`,
`<script>`, `contenteditable="false"` and nodes matched by `ignoreTags` /
`ignoreClasses`. Re-running the mode never nests links (created anchors are
themselves barriers). `undo()` is surgical: it unwraps this run's anchors,
collapses the text splits and restores the original node order; nodes or
attributes added by other code while the handle is live are left untouched.

A live two-mode showcase lives in [`../../demo/index.html`](../../demo/index.html).

## Usage

[Read the full documentation](https://linkify.js.org/docs/linkify-element.html).

## License

MIT
