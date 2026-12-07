# [MathQuill](http://mathquill.com)

by [Han](http://github.com/laughinghan), [Jeanine](http://github.com/jneen), and [Mary](http://github.com/stufflebear) (<maintainers@mathquill.com>)

MathQuill is a web formula editor designed to make typing math easy and beautiful.

[<img alt="homepage demo" src="https://cloud.githubusercontent.com/assets/225809/15163580/1bc048c4-16be-11e6-98a6-de467d00cff1.gif" width="260">](http://mathquill.com)

The MathQuill project is supported by its [partners](http://mathquill.com/partners.html). We hold ourselves to a compassionate [Code of Conduct](http://docs.mathquill.com/en/latest/Code_of_Conduct/).

MathQuill is resuming active development and we're committed to getting things running smoothly. Find a dusty corner? Go ahead and create a pull request!

## Getting Started

MathQuill has a simple interface. This brief example creates a MathQuill element and renders, then reads a given input:
```javascript
var htmlElement = document.getElementById('some_id');
var config = {
  handlers: { edit: function(){ ... } },
  restrictMismatchedBrackets: true
};
var mathField = MQ.MathField(htmlElement, config);

mathField.latex('2^{\\frac{3}{2}}'); // Renders the given LaTeX in the MathQuill field
mathField.latex(); // => '2^{\\frac{3}{2}}'
```

Check out our [Getting Started Guide](http://docs.mathquill.com/en/latest/Getting_Started/) for setup instructions and basic MathQuill usage.

## Structure-preserving branch ranges

Pass `branchRangeEditing: true` to a `MathField` to opt in to cross-branch
selection that preserves command shells. Dragging from the middle of a
fraction numerator into the denominator highlights and deletes only the
traversed numerator tail and denominator head — the fraction line and the
untraversed characters stay, so `x+\frac{ab}{cd}+y` selected from after `a`
to after `c` and deleted becomes `x+\frac{a}{d}+y` (typing `z` then yields
`x+\frac{az}{d}+y`). The same rules apply to nested fractions, radicals and
superscript/subscript blocks; without the option the classic selection
behavior is unchanged.

The same selection logic is available programmatically on the configured
field:

```javascript
field.selectBranchRange(
  { path: [[2, 0]], offset: 1 }, // root child 2 = \frac; its block 0 = numerator; gap after child 1 (a)
  { path: [[2, 1]], offset: 1 }  // same command's block 1 = denominator; gap after child 1 (c)
);
field.branchRange(); // { anchor: {...}, head: {...} } — anchor/head direction is preserved
field.keystroke('Backspace'); // or Del; typedText()/write() also replace the range
```

Each `path` pair is `[zero-based command index in the current block, index of
that command's child block]`; block order is the recursive left-to-right
expansion (fraction numerator then denominator, SupSub blocks in linked
order). The final `offset` is the gap between child nodes in the resolved
block (`0` = before the first child); the root block uses an empty `path`.
Invalid paths or out-of-range offsets throw before the selection changes; a
same-gap range is a collapsed caret and deletes nothing. Highlight classes
follow the real math nodes and are released on `latex()`, `empty()` and
`revert()`.

A runnable demo lives at `demo/branch-range.html` (regenerate its bundle with
`node demo/build-bundle.mjs`); the behavioral suite is
`tests/branch-range.mjs`, run with
`node task_support/run.mjs tests/branch-range.mjs BRANCH_RANGE_OK`
(offline DOM host: `node task_support/baseline.mjs tests/branch-range.mjs BRANCH_RANGE_OK`).

## Docs

Most documentation for MathQuill is located on [ReadTheDocs](http://docs.mathquill.com/en/latest/).

Some older documentation still exists on the [Wiki](https://github.com/mathquill/mathquill/wiki).

## Open-Source License

The Source Code Form of MathQuill is subject to the terms of the Mozilla Public
License, v. 2.0: [http://mozilla.org/MPL/2.0/](http://mozilla.org/MPL/2.0/)

The quick-and-dirty is you can do whatever if modifications to MathQuill are in
public GitHub forks. (Other ways to publicize modifications are also fine, as
are private use modifications. See also: [MPL 2.0 FAQ](https://www.mozilla.org/en-US/MPL/2.0/FAQ/))
