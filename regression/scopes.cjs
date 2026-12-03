'use strict';

// Offline event-replay regression checks for the context stack, activation
// ownership and IME composition isolation work. Every group receives a
// check(condition, message) predicate supplied by task_support/run-target.cjs
// and asserts real callback ordering plus DOM event object identity.

const load = require('../task_support/load.cjs');

// Shadowing: which layer answers a given KeyCombo, and the stack API rules.
async function shadowing(check) {
  const { keyboard: k, event } = await load();
  const log = [];

  k.bind(
    'ctrl+s',
    (e) => log.push(['global-press', e]),
    (e) => log.push(['global-release', e])
  );

  // Note the spaced source string: combo identity is structural (KeyCombo
  // equality), so this is the same combo as the global 'ctrl+s' binding even
  // though the strings differ.
  k.withContext('panel', () => {
    k.bind(
      'ctrl + s',
      (e) => log.push(['panel-press-a', e]),
      (e) => log.push(['panel-release-a', e])
    );
    k.bind('ctrl+s', (e) => log.push(['panel-press-b', e]));
  });

  // withContext must not move the runtime stack.
  check(k.getContext() === 'global', 'withContext leaves the runtime context untouched');
  check(k.getContextStack().join('>') === 'global', 'runtime stack is still only global');

  k.setContext('panel');
  check(k.getContextStack().join('>') === 'global>panel', 'setContext resets the stack to global plus the named context');

  const ctrlDown = event('keydown', 17);
  const sDown = event('keydown', 83);

  check(
    log.map((entry) => entry[0]).join(',') === 'panel-press-a,panel-press-b',
    'only the highest frame holding the combo fires, and its listeners keep registration order'
  );
  check(log[0][1] === sDown && log[1][1] === sDown, 'press callbacks receive the real keydown event');
  check(!log.some((entry) => entry[0] === 'global-press'), 'the global combo is shadowed while the panel is open');
  check(ctrlDown !== sDown, 'sanity: replayed events keep distinct identities');

  // A frame without the combo falls back to the frame below, then global.
  k.pushContext('popover');
  check(k.getContextStack().join('>') === 'global>panel>popover', 'pushContext stacks a new frame');

  k.withContext('global', () => k.bind('a', (e) => log.push(['global-a', e])));
  const aDown = event('keydown', 65);
  check(log[log.length - 1][0] === 'global-a' && log[log.length - 1][1] === aDown,
    'a combo absent from upper frames falls back through parents to global');

  // Duplicate active context names are rejected without mutating state.
  let threw = false;
  try { k.pushContext('panel'); } catch (error) { threw = true; }
  check(threw, 'pushing an already active context name throws');
  check(k.getContextStack().join('>') === 'global>panel>popover', 'failed pushContext leaves the stack unchanged');

  threw = false;
  try { k.pushContext('global'); } catch (error) { threw = true; }
  check(threw, 'pushing the reserved global frame throws');

  // popContext removes exactly the top frame.
  k.popContext();
  check(k.getContext() === 'panel' && k.getContextStack().join('>') === 'global>panel',
    'popContext returns to the parent frame');

  threw = false;
  k.setContext('global');
  try { k.popContext(); } catch (error) { threw = true; }
  check(threw, 'popping the last remaining frame throws');
  check(k.getContext() === 'global' && k.getContextStack().join('>') === 'global',
    'failed popContext leaves global as the sole frame');

  // A release-only binding on an upper frame still shadows a full global one.
  const { keyboard: k2, event: send2 } = await load();
  const releaseOnlyLog = [];
  k2.bind(
    'ctrl+s',
    () => releaseOnlyLog.push('global-press'),
    () => releaseOnlyLog.push('global-release')
  );
  k2.withContext('menu', () => {
    k2.bindRelease('ctrl+s', () => releaseOnlyLog.push('menu-release-only'));
  });
  k2.pushContext('menu');
  send2('keydown', 17);
  send2('keydown', 83);
  check(releaseOnlyLog.length === 0, 'a release-only upper binding blocks the global press handler');
  send2('keyup', 83);
  check(
    releaseOnlyLog.join(',') === 'menu-release-only',
    'the release-only upper binding owns the combo and shadows the global release'
  );

  // Existing longer-combo-first and key consumption rules survive.
  const { keyboard: k3, event: send3 } = await load();
  const comboLog = [];
  k3.bind('a', () => comboLog.push('a'));
  k3.bind('a + b', () => comboLog.push('a+b'));
  send3('keydown', 65);
  send3('keydown', 66);
  check(comboLog.join(',') === 'a,a+b', 'longer combos still take priority and consume their keys');

  // The '>' key-order syntax remains an ordered sub-combo, not a timed sequence:
  // releasing 'a' before pressing 'b' must not replay the combo, while holding
  // both in order still matches synchronously.
  const { keyboard: k4, event: send4 } = await load();
  const orderedLog = [];
  k4.bind('a > b', () => orderedLog.push('a>b'));
  send4('keydown', 65);
  send4('keyup', 65);
  send4('keydown', 66);
  check(orderedLog.length === 0, 'the > syntax has no timed-sequence memory after keys are released');
  send4('keyup', 66);
  send4('keydown', 65);
  send4('keydown', 66);
  check(orderedLog.join(',') === 'a>b', 'the > ordering syntax still matches held keys in order');
  k4.stop();

  k3.stop();
  k2.stop();
  k.stop();
}

// Ownership: an activation belongs to the listeners that first received it,
// across stack changes, unbind, stop, pause and target swaps.
async function ownership(check) {
  const { keyboard: k, window, event } = await load();
  const log = [];

  k.bind(
    'ctrl+s',
    (e) => log.push(['global-press', e]),
    (e) => log.push(['global-release', e])
  );
  k.withContext('panel', () => {
    k.bind(
      'ctrl+s',
      (e) => log.push(['panel-press', e]),
      (e) => log.push(['panel-release', e])
    );
  });
  k.withContext('popover', () => {
    k.bind(
      'ctrl+s',
      (e) => log.push(['popover-press', e]),
      (e) => log.push(['popover-release', e])
    );
  });

  k.setContext('panel');
  event('keydown', 17);
  const sDown = event('keydown', 83);
  check(log.map((x) => x[0]).join(',') === 'panel-press', 'only the panel layer activates for ctrl+s');
  check(log[0][1] === sDown, 'the press handler owns the actual s keydown event');

  // Open another layer while the combo is physically held. The stack change
  // must not look like a key release.
  k.pushContext('popover');
  check(log.length === 1, 'opening a layer while keys are held fires no callbacks');

  const sUp = event('keyup', 83);
  check(
    log.map((x) => x[0]).join(',') === 'panel-press,panel-release',
    'the first real keyup releases the original panel activation, not the popover layer'
  );
  check(log[1][1] === sUp, 'the release handler receives the preserved keyup event object');

  event('keyup', 17);
  check(
    log.filter((x) => x[0] === 'panel-release').length === 1 &&
      !log.some((x) => x[0] === 'global-release' || x[0] === 'popover-release'),
    'one activation releases exactly once and never falls through to another layer'
  );

  // setContext also rewrites the stack while keys are held: no fake release,
  // and the original panel activation still owns the next real keyup.
  k.popContext();
  event('keydown', 17);
  event('keydown', 83);
  check(log[log.length - 1][0] === 'panel-press', 'the panel layer re-activates after popping the popover');
  const beforeSet = log.length;
  k.setContext('popover');
  check(log.length === beforeSet, 'setContext while keys are held fires no callbacks');
  event('keyup', 83);
  check(log[log.length - 1][0] === 'panel-release', 'setContext does not redirect the owned release');
  event('keyup', 17);
  k.stop();

  // Self-unbind inside a press callback: no lower-frame fallback, no release.
  const { keyboard: k2, event: send2 } = await load();
  const log2 = [];
  send2; // binding targets below
  k2.bind('a', () => log2.push('global-a'));
  const selfRemoving = () => {
    log2.push('panel-a');
    k2.unbind('a', selfRemoving);
  };
  k2.withContext('panel', () => k2.bind('a', selfRemoving));
  k2.pushContext('panel');
  send2('keydown', 65);
  send2('keyup', 65);
  check(log2.join(',') === 'panel-a', 'unbinding inside the callback blocks the lower layer and suppresses release');

  // Switching the stack inside a callback cannot redirect the same physical
  // input, and remaining same-layer listeners selected for this input still run.
  const { keyboard: k3, event: send3 } = await load();
  const log3 = [];
  k3.withContext('panel', () => {
    k3.bind('a', () => {
      log3.push('panel-a-switch');
      k3.pushContext('popover');
    });
    k3.bind('a', () => log3.push('panel-a-sibling'));
  });
  k3.withContext('popover', () => k3.bind('a', () => log3.push('popover-a')));
  k3.setContext('panel');
  send3('keydown', 65);
  check(
    log3.join(',') === 'panel-a-switch,panel-a-sibling',
    'in-callback stack changes neither fall through nor skip selected sibling listeners'
  );
  check(k3.getContext() === 'popover', 'the in-callback stack change itself still takes effect');
  send3('keyup', 65);
  check(log3.length === 2, 'the new layer does not inherit a combo that was already held when it gained focus');
  k3.stop();

  // stop() inside a callback revokes activations with no synthetic release.
  const { keyboard: k4, event: send4 } = await load();
  const log4 = [];
  k4.bind(
    'b',
    () => { log4.push('b-press'); k4.stop(); },
    () => log4.push('b-release')
  );
  send4('keydown', 66);
  send4('keyup', 66);
  check(log4.join(',') === 'b-press', 'stop() inside a callback revokes the activation without a release callback');

  // Auto repeat remains governed by preventRepeat / preventRepeatByDefault.
  const { keyboard: k5, event: send5 } = await load();
  let repeatCount = 0;
  k5.bind('a', () => { repeatCount += 1; }, null, true);
  send5('keydown', 65);
  send5('keydown', 65);
  send5('keydown', 65);
  check(repeatCount === 1, 'preventRepeatByDefault suppresses held-key auto repeat');
  send5('keyup', 65);
  send5('keydown', 65);
  check(repeatCount === 2, 'a fresh physical press after keyup triggers again');
  k5.stop();

  // watch() retargeting leaves no activation behind and the old target goes deaf.
  const { keyboard: k6, event: send6 } = await load();
  const log6 = [];
  k6.bind('a', () => log6.push('a-press'), () => log6.push('a-release'));
  send6('keydown', 65);
  check(log6.join(',') === 'a-press', 'activation exists before retargeting');
  const otherElement = window.document.createElement('div');
  k6.watch(window, otherElement);
  check(log6.join(',') === 'a-press', 'retargeting revokes activations without faking releases');
  send6('keydown', 65);
  check(log6.length === 1, 'the old DOM target can no longer drive commands');
  const ev = window.document.createEvent('Event');
  ev.initEvent('keydown', true, true);
  Object.assign(ev, { keyCode: 65 });
  otherElement.dispatchEvent(ev);
  check(log6.join(',') === 'a-press,a-press', 'the new DOM target owns command dispatch after watch()');
  k6.stop();

  // pause/resume and focus loss leave nothing dangling.
  const { keyboard: k7, event: send7 } = await load();
  const log7 = [];
  k7.bind('a', () => log7.push('press'), () => log7.push('release'));
  send7('keydown', 65);
  k7.pause();
  check(log7.join(',') === 'press,release', 'pause settles active bindings exactly once');
  send7('keydown', 65);
  check(log7.length === 2, 'paused keyboards swallow input');
  k7.resume();
  k7.stop();

  const { keyboard: k8, window: win8, event: send8 } = await load();
  const log8 = [];
  k8.bind('a', () => log8.push(['press']), (e) => log8.push(['release', e]));
  send8('keydown', 65);
  const blurEvent = win8.document.createEvent('Event');
  blurEvent.initEvent('blur', true, true);
  win8.dispatchEvent(blurEvent);
  check(log8.length === 2 && log8[1][0] === 'release' && log8[1][1] === blurEvent,
    'blur releases active bindings with the blur event itself');
  send8('keyup', 65);
  check(log8.length === 2, 'keyups after focus loss do not double-release');
  k8.stop();

  // Auto-repeat while a new layer is focused must not let it inherit a combo
  // that was already fully held; only a fresh complete press re-arms it.
  const { keyboard: k9, event: send9 } = await load();
  const log9 = [];
  k9.withContext('panel', () => k9.bind(
    'ctrl+s',
    () => log9.push('panel-press'),
    () => log9.push('panel-release')
  ));
  k9.withContext('popover', () => k9.bind(
    'ctrl+s',
    () => log9.push('popover-press'),
    () => log9.push('popover-release')
  ));
  k9.setContext('panel');
  send9('keydown', 17);
  send9('keydown', 83);
  k9.pushContext('popover');
  send9('keydown', 83); // OS auto repeat while s stays physically held
  send9('keydown', 83);
  check(!log9.includes('popover-press'), 'a focused layer does not inherit a held combo via auto repeat');
  check(log9.filter((x) => x === 'panel-press').length === 1,
    'the shadowed lower layer stops receiving press repeats once hidden');
  send9('keyup', 83);
  send9('keyup', 17);
  check(log9[log9.length - 1] === 'panel-release', 'the owned panel activation still releases once');

  // Inside one still-visible layer, auto repeat keeps the original
  // preventRepeat semantics for the already active listener.
  const { keyboard: k10, event: send10 } = await load();
  const log10 = [];
  k10.bind('a', () => log10.push('a'));
  send10('keydown', 65);
  send10('keydown', 65);
  check(log10.join(',') === 'a,a', 'repeats on the visible active listener still fire');
  send10('keyup', 65);
  k10.stop();
  send9('keydown', 17);
  send9('keydown', 83);
  check(log9[log9.length - 1] === 'popover-press', 'a fresh complete press activates the new layer');
  send9('keyup', 83);
  send9('keyup', 17);
  k9.stop();

  k2.stop();
}

// Composition: IME input quarantines physical keys and never fires commands.
async function composition(check) {
  const { keyboard: k, event } = await load();
  const log = [];
  k.bind(
    'ctrl+s',
    () => log.push('ctrl-s-press'),
    () => log.push('ctrl-s-release')
  );
  k.bind('a', () => log.push('a-press'));

  // Hold a real command, then start composing.
  event('keydown', 17);
  event('keydown', 83);
  check(log.join(',') === 'ctrl-s-press', 'the drawing command is active before composition');

  event('compositionstart', 0);
  check(log.join(',') === 'ctrl-s-press', 'compositionstart revokes the command without the normal release handler');

  // Release the old key while composing: absorbed, and still no release.
  event('keyup', 83);
  check(log.join(',') === 'ctrl-s-press', 'keyups of pre-composition keys are absorbed while quarantined');

  // Press a new key during composition and keep holding it past compositionend.
  event('keydown', 65);
  event('compositionend', 0);
  check(log.join(',') === 'ctrl-s-press', 'keys pressed during composition cannot trigger commands');

  // The new key is still physically held: repeats and the trailing 229 are inert.
  event('keydown', 65);
  event('keydown', 229);
  check(log.join(',') === 'ctrl-s-press', 'held composition keys and 229 stay inert after compositionend');

  // Its real keyup lifts the quarantine; the next complete non-composing press works.
  event('keyup', 65);
  const freshADown = event('keydown', 65);
  check(log.join(',') === 'ctrl-s-press,a-press', 'the first fresh non-composing keypress re-arms commands');
  check(freshADown.keyCode === 65, 'the re-arming keypress is a normal event');
  event('keyup', 65);
  event('keyup', 17);
  k.stop();

  // Quarantined modifier keys must not feed Locale macros after composition.
  const { keyboard: k2, event: send2 } = await load();
  const macroLog = [];
  k2.bind('!', () => macroLog.push('macro-!'));
  send2('keydown', 16); // shift held
  send2('compositionstart', 0);
  send2('compositionend', 0);
  // shift is still held but isolated, and the Locale was reset: pressing 1
  // must not expand the shift+1 macro.
  send2('keydown', 49);
  check(macroLog.length === 0, 'isolated modifiers do not participate in Locale macro expansion');
  send2('keyup', 49);
  send2('keyup', 16); // lifts the shift quarantine
  send2('keydown', 16);
  send2('keydown', 49);
  check(macroLog.join(',') === 'macro-!', 'a fresh shift+1 sequence expands the macro normally');
  send2('keyup', 49);
  send2('keyup', 16);
  k2.stop();

  // A standalone isComposing keyboard event needs no compositionstart first.
  const { keyboard: k3, event: send3 } = await load();
  const log3 = [];
  k3.bind('a', (e) => log3.push(['a-press', e]));
  send3('keydown', 65, { isComposing: true });
  check(log3.length === 0, 'a lone isComposing keydown is quarantined without compositionstart');
  send3('keyup', 65);
  const normalDown = send3('keydown', 65);
  check(log3.length === 1 && log3[0][0] === 'a-press' && log3[0][1] === normalDown,
    'after the quarantined key is released, a normal keydown fires with its own event');
  send3('keyup', 65);
  k3.stop();

  // compositionend immediately followed by 229 then a normal key.
  const { keyboard: k4, event: send4 } = await load();
  const log4 = [];
  k4.bind('a', () => log4.push('a'));
  send4('compositionstart', 0);
  send4('compositionend', 0);
  send4('keydown', 229);
  check(log4.length === 0, 'the 229 right after compositionend is ignored');
  send4('keydown', 65);
  check(log4.join(',') === 'a', 'normal input works immediately after the post-composition 229');
  send4('keyup', 65);

  // watch() retargeting after a composition leaves no quarantine behind, and
  // blur while composing clears isolation as well.
  const { keyboard: k5, window: win5, event: send5 } = await load();
  const log5 = [];
  k5.bind('a', () => log5.push('a-press'));
  send5('compositionstart', 0);
  send5('keydown', 65);
  send5('compositionend', 0);
  check(k5._isolatedKeyCodes.has(65), 'the composition key is quarantined before retargeting');
  const newTarget = win5.document.createElement('section');
  k5.watch(win5, newTarget);
  check(k5._isolatedKeyCodes.size === 0 && k5._composing === false,
    'watch() clears leftover composition isolation');
  const ev5 = win5.document.createEvent('Event');
  ev5.initEvent('keydown', true, true);
  Object.assign(ev5, { keyCode: 65 });
  newTarget.dispatchEvent(ev5);
  check(log5.join(',') === 'a-press', 'the retargeted element accepts fresh input immediately');
  k5.stop();

  const { keyboard: k6, window: win6, event: send6 } = await load();
  send6('compositionstart', 0);
  send6('keydown', 65);
  const blur6 = win6.document.createEvent('Event');
  blur6.initEvent('blur', true, true);
  win6.dispatchEvent(blur6);
  check(k6._isolatedKeyCodes.size === 0 && k6._composing === false,
    'blur clears composition isolation so no stale state survives focus loss');
  send6('keydown', 65);
  check(k6._isolatedKeyCodes.size === 0, 'input after a blur-driven reset is not quarantined');
  k6.stop();

  k4.stop();
}

module.exports = { shadowing, ownership, composition };
