Run the original production baseline with:
node --experimental-vm-modules task_support/baseline.mjs

The browser fixture loads src/postmate.js unchanged in separate VM realms. It simulates only the WindowProxy/message/load/interval boundary, not browser rendering or real navigation. The message queue can be paused/reordered; frame.contentWindow retains identity when child() replaces its document window. Call flush() to drain deliveries and promise continuations. Frame listeners and queued messages are observable.

For new tests import scenario from ./task_support/check.mjs (relative to your test file). Use scenario(name, async check => {...}), where check exposes Node strict assert methods. Required names: ordinary, sibling, navigation, async-result, handshake-repeat, destroy. Each must execute assertions. run-target.mjs checks the TAP status and these assertion markers. It does not determine whether assertions cover the requested semantics.
