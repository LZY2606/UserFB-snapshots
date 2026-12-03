
KeyboardJS
==========

---

> **Note**
> Please Note: I've create a new libary called
> [Keystrokes](https://github.com/RobertWHurst/Keystrokes) which serves the same purpose
> as KeyboardJS, but is more refined, and takes full advantage of modern browsers. If you are
> considering using KeyboardJS in a new project, I recommend checking out
> [Keystrokes](https://github.com/RobertWHurst/Keystrokes) first.

---

[![Build Status](https://img.shields.io/github/actions/workflow/status/RobertWHurst/KeyboardJS/unit-tests.yml?branch=master&style=flat)](https://github.com/RobertWHurst/KeyboardJS/actions)
[![NPM Version](http://img.shields.io/npm/v/keyboardjs.svg?style=flat)](https://www.npmjs.org/package/keyboardjs)
[![Downloads This Week](https://img.shields.io/npm/dw/keyboardjs.svg?style=flat)](https://www.npmjs.org/package/keyboardjs)
[![License](http://img.shields.io/npm/l/keyboardjs.svg?style=flat)](https://www.npmjs.org/package/keyboardjs)

KeyboardJS is a library for use in the browser (node.js compatible). It Allows
developers to easily setup key bindings. Use key combos to setup complex
bindings. KeyboardJS also provides contexts. Contexts are great for single page
applications. They allow you to scope your bindings to various parts of your
application. Out of the box keyboardJS uses a US keyboard locale. If you need
support for a different type of keyboard KeyboardJS provides custom locale
support so you can create with a locale that better matches your needs.

KeyboardJS is available as a NPM module. If you're not using a build system
like webpack, simply add
[keyboard.js](https://github.com/RobertWHurst/KeyboardJS/blob/master/dist/keyboard.js)
or
[keyboard.min.js](https://github.com/RobertWHurst/KeyboardJS/blob/master/dist/keyboard.min.js)
from the dist folder in this repo to your project via a script tag.

```shell
npm install keyboardjs
```

__Importing__

```javascript
import keyboardJS from 'keyboardjs';

// or import only what you need
import { bind, unbind } from 'keyboardjs';

// or with require
const keyboardJS = require('keyboardjs');
```

__TypeScript__

KeyboardJS ships with its own types, so there's no need to install
`@types/keyboardjs`.

```typescript
import keyboardJS, { type KeyEvent } from 'keyboardjs';

keyboardJS.bind('a', (e: KeyEvent) => {
  e.preventRepeat();
});
```

Note that events created by `pressKey`, `releaseKey` and `releaseAllKeys` are
plain objects rather than KeyboardEvents, so properties such as `e.key` may be
undefined.

Note that all key names can be found in [./locales/us.js](https://github.com/RobertWHurst/KeyboardJS/blob/master/locales/us.js).

__Setting up bindings is easy__

```javascript
keyboardJS.bind('a', (e) => {
  console.log('a is pressed');
});
keyboardJS.bind('a + b', (e) => {
  console.log('a and b is pressed');
});
keyboardJS.bind('a + b > c', (e) => {
  console.log('a and b then c is pressed');
});
keyboardJS.bind(['a + b > c', 'z + y > z'], (e) => {
  console.log('a and b then c or z and y then z is pressed');
});
keyboardJS.bind('', (e) => {
  console.log('any key was pressed');
});
//alt, shift, ctrl, etc must be lowercase
keyboardJS.bind('alt + shift > a', (e) => {
  console.log('alt, shift and a is pressed');
});

// keyboardJS.bind === keyboardJS.on === keyboardJS.addListener
```


__keydown vs a keyup__

```javascript
keyboardJS.bind('a', (e) => {
  console.log('a is pressed');
}, (e) => {
  console.log('a is released');
});
keyboardJS.bind('a', null, (e) => {
  console.log('a is released');
});

// or use bindPress and bindRelease
keyboardJS.bindPress('a', (e) => {
  console.log('a is pressed');
});
keyboardJS.bindRelease('a', (e) => {
  console.log('a is released');
});
```


__Prevent keydown repeat__

```javascript
keyboardJS.bind('a', (e) => {
  // this will run once even if a is held
  e.preventRepeat();
  console.log('a is pressed');
});
```


__Unbind things__

```javascript
keyboardJS.unbind('a', previouslyBoundHandler);
// keyboardJS.unbind === keyboardJS.off === keyboardJS.removeListener
```


__Using contexts__

```javascript

  // these will execute in all contexts
  keyboardJS.bind('a', (e) => {});
  keyboardJS.bind('b', (e) => {});
  keyboardJS.bind('c', (e) => {});

  // these will execute in the index context
  keyboardJS.setContext('index');
  keyboardJS.bind('1', (e) => {});
  keyboardJS.bind('2', (e) => {});
  keyboardJS.bind('3', (e) => {});

  // these will execute in the foo context
  keyboardJS.setContext('foo');
  keyboardJS.bind('x', (e) => {});
  keyboardJS.bind('y', (e) => {});
  keyboardJS.bind('z', (e) => {});

  // if we have a router we can activate these contexts when appropriate
  myRouter.on('/', (e) => {
    keyboardJS.setContext('index');
  });
  myRouter.on('/foo', (e) => {
    keyboardJS.setContext('foo');
  });

  // you can always figure out your context too
  const contextName = keyboardJS.getContext();

  // you can also set up handlers for a context without losing the current context
  keyboardJS.withContext('bar', ()  =>{
    // these will execute in the bar context
    keyboardJS.bind('7', (e) => {});
    keyboardJS.bind('8', (e) => {});
    keyboardJS.bind('9', (e) => {});
  });
```


__Context stacks for nested interfaces__

For nested UI (an editor with a tool panel and a command popover on top),
contexts can be stacked. `global` is always the bottom fallback frame.

```javascript
  // editor bindings live in global
  keyboardJS.bind('ctrl + s', saveDocument);

  // register bindings for nested layers without touching the runtime stack
  keyboardJS.withContext('panel', () => {
    keyboardJS.bind('ctrl + s', duplicateSelection); // shadows the global combo
  });
  keyboardJS.withContext('popover', () => {
    keyboardJS.bindRelease('ctrl + s', previewCommand); // release-only still shadows
  });

  // open / close layers; both calls are chainable and return the keyboard
  keyboardJS.pushContext('panel').pushContext('popover');
  keyboardJS.popContext(); // back to the panel

  keyboardJS.getContextStack(); // ['global', 'panel']
```

Matching walks the stack from the top down. The highest frame containing a
given `KeyCombo` answers it entirely; lower frames (including `global`) are
shadowed for that combo, even when the upper binding only has a release
handler. Frames without the combo fall back to their parents. Combo identity
is structural, so `'ctrl + s'` and `'ctrl+s'` are the same combo; the `>`
syntax remains an ordered sub-combo and is not a timed sequence.

`pushContext` throws if the named context is already active (including
`global`); `popContext` throws when only the `global` frame remains. Neither
failure changes the stack. `setContext(name)` resets the runtime stack to
`global` plus the named context. `withContext` only chooses where `bind`
registers handlers: it never changes the runtime stack, the active DOM target
or any in-flight activation.

An activation belongs to the listeners that first received it. Pushing or
popping a layer while keys are held never fakes a key release: the original
release handler still runs once, on the first real keyup that breaks the
combo, and receives that keyup event. `unbind` and `stop` revoke activations
directly without calling release handlers. Stack changes, self-unbind or
`stop()` inside a callback cannot redirect the same physical input to a lower
frame or skip the other listeners already selected on the current frame.


__IME / composition handling__

While an input method is composing (`compositionstart` … `compositionend`,
`event.isComposing`, or keyCode 229), keyboard events cannot trigger drawing
commands. Starting a composition cancels active commands without running their
release handlers, and every key the IME owns is quarantined until its real
keyup — including keys still physically held after `compositionend`. The
trailing 229 event after a composition is ignored. Quarantine also blocks
Locale macro expansion and held-key repeats; the first fresh, non-composing
key press behaves normally.

A runnable three-layer example (editor / panel / popover plus a Chinese IME
field) lives in [`examples/index.html`](./examples/index.html).
```


__pause, resume, and reset__

```javascript

// the keyboard will no longer trigger bindings
keyboardJS.pause();

// the keyboard will once again trigger bindings
keyboardJS.resume();

// all active bindings will released and unbound,
// pressed keys will be cleared
keyboardJS.reset();

// reset only the bindings in a specific context
keyboardJS.withContext('foo', () => keyboardJS.reset());
```


__pressKey, releaseKey, and releaseAllKeys__

```javascript

// pressKey
keyboardJS.pressKey('a');
// or
keyboardJS.pressKey(65);

// releaseKey
keyboardJS.releaseKey('a');
// or
keyboardJS.releaseKey(65);

// releaseAllKeys
keyboardJS.releaseAllKeys();
```


__watch and stop__

```javascript
// bind to the window and document in the current window
keyboardJS.watch();

// or pass your own window and document
keyboardJS.watch(myDoc);
keyboardJS.watch(myWin, myDoc);

// or scope to a specific element
keyboardJS.watch(myForm);
keyboardJS.watch(myWin, myForm);

// detach KeyboardJS from the window and document/element
keyboardJS.stop();
```


__Browser support__

KeyboardJS works in all evergreen browsers (Chrome, Firefox, Safari and Edge).
It can also be used in test environments such as jsdom.


__Testing: offline event replay vs. a real browser__

`node task_support/run-target.cjs` runs `regression/scopes.cjs`, which replays
synthetic DOM key/composition events through the production `lib/` modules
inside a VM with a domino document. The three exported groups
(`shadowing`, `ownership`, `composition`) each take a `check(condition,
message)` predicate and assert real callback order plus event-object identity.

Offline replay covers:

- stack rules: `pushContext`/`popContext` chaining, duplicate-frame and
  last-frame errors with no state change, `setContext` resetting the stack,
  `withContext` registering without touching the runtime stack, `global` as
  the permanent fallback;
- shadowing: top-frame KeyCombo ownership, same-frame listener order,
  release-only bindings shadowing `global`, structural (not string) combo
  equality, longer-combo-first key consumption, and the unchanged ordered
  `>` sub-combo syntax;
- ownership: holding `ctrl+s`, opening another context and releasing `s`
  routes the release to the original listener with the preserved keyup
  event, exactly once; in-callback stack switches, self-unbind and `stop()`
  neither fall through to a lower frame nor skip selected sibling listeners;
  auto-repeat gating, `pause`/`resume`, `blur`, and `watch()` retargeting;
- composition: `compositionstart` cancelling activations without release
  handlers, old and composition-time keys quarantined past
  `compositionend` until their real keyup, absorbed keyups lifting the
  quarantine, 229 and lone `isComposing` handling, macro suppression, and
  the first fresh non-composing press re-arming commands.

The offline harness cannot reproduce real IME engine behavior, OS-level key
auto-repeat timing or focus transitions. Those belong to a browser run:
open `examples/index.html` (served over HTTP or as a file with an
ES-module-capable browser), open the panel and popover, reuse `ctrl+s`
across layers, and type Chinese into the IME field while holding command
keys. The on-page log shows the active stack and every press/release so the
same ownership and quarantine rules can be confirmed against real
`compositionstart`/`compositionend`, `isComposing`, 229 and keyup events.
