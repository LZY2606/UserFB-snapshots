# safe-regex

detect potentially
[catastrophic](http://regular-expressions.mobi/catastrophic.html)
[exponential-time](http://perlgeek.de/blog-en/perl-tips/in-search-of-an-exponetial-regexp.html)
regular expressions by limiting the
[star height](https://en.wikipedia.org/wiki/Star_height) to 1

WARNING: This module merely *seems* to work given all the catastrophic regular
expressions I could find scouring the internet, but I don't have enough of a
background in automata to be absolutely sure that this module will catch all
exponential-time cases.

[![browser support](https://ci.testling.com/substack/safe-regex.png)](https://ci.testling.com/substack/safe-regex)

[![build status](https://secure.travis-ci.org/substack/safe-regex.png)](http://travis-ci.org/substack/safe-regex)

# example

``` js
var safe = require('safe-regex');
var regex = process.argv.slice(2).join(' ');
console.log(safe(regex));
```

```
$ node safe.js '(x+x+)+y'
false
$ node safe.js '(beep|boop)*'
true
$ node safe.js '(a+){10}'
false
$ node safe.js '\blocation\s*:[^:\n]+\b(Oakland|San Francisco)\b'
true
```

# methods

``` js
var safe = require('safe-regex')
```

## var ok = safe(re, opts={})

Return a boolean `ok` whether or not the regex `re` is safe and not possibly
catastrophic.

`re` can be a `RegExp` object or just a string.

If the `re` is a string and is an invalid regex, returns `false`.

* `opts.limit` - maximum number of allowed repetitions in the entire regex.
Default: `25`.

## var session = safe.createSession(re, opts={})

Incremental, parse-only entry point for Node callers that need to check a
large expression in small batches and pause between batches. The expression
is parsed exactly once when the session is constructed; nothing ever
executes the regex (there is no `new RegExp` matching and no input string).

`re` can be a `RegExp` object or a string, exactly like the boolean entry.
A malformed expression throws a `SyntaxError` at construction time so that
parse failures stay distinct from a bad `step` argument.

Options:

* `opts.maxRepetitions` - maximum number of repetitions allowed across the
  whole tree. Default: `25`.
* `opts.maxEvidence` - maximum number of evidence entries kept in a report.
Default: `32`. The list is truncated past this cap; the final conclusion is
not affected.

### session.step(budget)

Checks at most `budget` AST nodes (a positive integer) and returns a fresh
report. Resuming after a pause continues with the remaining nodes; a node
that has already been checked is never walked again. Splitting the work into
different budgets always produces the same evidence order and the same final
conclusion. A non-positive or non-integer budget throws a `RangeError`
before any session state is touched, so an illegal call cannot change the
session. Calling `step` after completion keeps returning the finished report.

### session.snapshot()

Returns an independent, detached report without consuming any node budget:

``` js
{
  done: Boolean,       // false until every reachable node has been checked
  safe: Boolean | null, // null while done is false
  evidence: [ ... ],    // locator entries, capped at maxEvidence
  stats: { ... }        // counters, including truncation flags
}
```

Each report is a separate copy: retaining an old snapshot never makes it
change when the session advances.

### evidence entries

Every entry carries a tree `path` of `option` (alternative branch) and
`sequence` (position inside a child sequence) markers, plus `branch` and
`sequence` locators for the offending repetition and an `ancestorPath` to
the relevant upper node. Two kinds are reported separately:

* `depth` - repetition depth on the actual ancestor chain of one alternative
  branch (the branch-aware star height). A value above `1` is a risk.
  Repetitions in sibling alternatives do not deepen each other.
* `repetitions` - the single cross-tree repetition total; one counter for
  the whole expression regardless of which branch a repetition sits in.

Choices nested inside a repeated node (for example `((a+)|b)*`) are
descended into, and their evidence names the enclosing branch, sequence
position and repeated ancestor.

# scope: the two modes

Both modes are static: they only parse the expression with the bundled `ret`
parser and walk the resulting syntax tree; they never run the expression.

* The boolean `safe(re, opts)` is the original one-shot entry. It keeps its
  original rules (`limit`, star height capped at 1, total repetition cap)
  and its original input types: `RegExp`, string, or any value coercible
  with `String()`. An unparseable expression returns `false`; it never
  throws.
* `safe.createSession(re, opts)` is the Node session entry. It is
  resumable, reports progress and AST-located evidence, rejects malformed
  syntax with a `SyntaxError` and bad budgets with a `RangeError`, and
  applies the same star-height and repetition-total rules while counting
  depth per alternative branch and totals across the whole tree.

# install

With [npm](https://npmjs.org) do:

```
npm install safe-regex
```

# license

MIT
