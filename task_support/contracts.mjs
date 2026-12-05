/**
 * Contract tests for the inert polyfill's attribute/focus preservation.
 *
 * Each scenario runs against the real-DOM realm in dom-harness.mjs (real
 * attribute storage, tabindex IDL reflection, an asynchronously delivered
 * MutationObserver queue that is drained manually, open shadow roots with
 * slot assignment and a focus model) and asserts the actual values observed
 * after every restriction is lifted.
 */
import { createRealm } from './dom-harness.mjs';

export default async function contracts({ assert, check }) {
  // -------------------------------------------------------------------------
  // 1. Author tabindex edits while inert are preserved on release; the
  //    polyfill's own tabindex=-1 write is never treated as an author value.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    root.appendChild(button);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'intrinsic focusable element is forced to tabindex=-1 while inert');
    assert.equal(button.tabIndex, -1,
        'tabIndex IDL reflects the enforced -1 while inert');

    button.setAttribute('tabindex', '5');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'author tabindex write cannot make the control focusable while inert');
    assert.equal(button.tabIndex, -1,
        'author write stays overridden by the polyfill while inert');

    button.focus();
    assert.notEqual(document.activeElement, button,
        'overridden focus() must not focus a managed node');

    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '5',
        'release restores the latest author tabindex value, not the stale 2');
    assert.equal(button.tabIndex, 5, 'tabIndex IDL reflects restored 5');
    button.focus();
    assert.equal(document.activeElement, button,
        'control is focusable again after release');
  }

  // -------------------------------------------------------------------------
  // 2. Author removal of tabindex while inert restores to the absent state.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    root.appendChild(button);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    button.removeAttribute('tabindex');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'removing tabindex while inert keeps the intrinsic control unfocusable');

    root.inert = false;
    await flush();
    check(!button.hasAttribute('tabindex'),
        'author deletion is honoured: tabindex must be absent after release');
  }

  // -------------------------------------------------------------------------
  // 3. Repeated author edits win; a non-focusable element given tabindex by
  //    the author stays unfocusable while inert and regains it on release.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const span = document.createElement('span');
    root.appendChild(span);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    check(!span.hasAttribute('tabindex'), 'plain span starts without tabindex');

    span.setAttribute('tabindex', '0');
    await flush();
    check(!span.hasAttribute('tabindex'),
        'author-added tabindex is removed from a non-intrinsic element while inert');
    assert.equal(span.tabIndex, -1, 'span is not focusable while inert');
    span.focus();
    assert.notEqual(document.activeElement, span,
        'span cannot take focus while inert despite the author tabindex');

    span.setAttribute('tabindex', '3');
    span.setAttribute('tabindex', '7');
    await flush();
    check(!span.hasAttribute('tabindex'),
        'further author tabindex edits remain suppressed while inert');

    root.inert = false;
    await flush();
    assert.equal(span.getAttribute('tabindex'), '7',
        'the last of several author tabindex edits is restored on release');
    span.focus();
    assert.equal(document.activeElement, span,
        'span is focusable again once the restriction is lifted');
  }

  // -------------------------------------------------------------------------
  // 4. aria-hidden: pre-existing value, author edits and author deletion all
  //    follow the same intent-preservation rules as tabindex.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    root.setAttribute('aria-hidden', 'false');
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'inert forces aria-hidden=true over the pre-existing value');

    root.setAttribute('aria-hidden', 'false');
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'author aria-hidden write is overridden while the subtree is inert');

    root.setAttribute('aria-hidden', 'maybe');
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'a second author aria-hidden write is still overridden while inert');

    root.inert = false;
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'maybe',
        'release restores the latest author aria-hidden value');
  }

  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'aria-hidden=true is added when the author had none');
    root.removeAttribute('aria-hidden');
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'author deletion of aria-hidden is overridden while inert');

    root.inert = false;
    await flush();
    check(!root.hasAttribute('aria-hidden'),
        'author deletion is honoured: aria-hidden absent after release');
  }

  // -------------------------------------------------------------------------
  // 5. Nested inert roots sharing a node: releasing one layer must not
  //    restore early; interleaved release order keeps author intent.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const outer = document.createElement('div');
    const inner = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    inner.appendChild(button);
    outer.appendChild(inner);
    document.body.appendChild(outer);
    await flush();

    outer.inert = true;
    inner.inert = true;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'shared node is unfocusable under both nested inert roots');

    button.setAttribute('tabindex', '5');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'author edit stays suppressed under nested inert roots');

    inner.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'releasing the inner root must not restore while the outer root is inert');
    assert.equal(button.tabIndex, -1, 'node remains unfocusable under outer root');
    button.focus();
    assert.notEqual(document.activeElement, button,
        'focus stays blocked after only the inner inert layer is released');

    outer.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '5',
        'releasing the last layer restores the author value');
  }

  // Reverse interleaving: outer released first, inner still constrains.
  {
    const { document, flush } = createRealm();
    const outer = document.createElement('div');
    const inner = document.createElement('div');
    const button = document.createElement('button');
    inner.appendChild(button);
    outer.appendChild(inner);
    document.body.appendChild(outer);
    await flush();

    outer.inert = true;
    inner.inert = true;
    await flush();
    outer.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'releasing the outer root must not restore while the inner root is inert');

    inner.inert = false;
    await flush();
    check(!button.hasAttribute('tabindex'),
        'a node with no author tabindex returns to the absent state once fully released');
  }

  // Nested aria-hidden roots keep independent author intents.
  {
    const { document, flush } = createRealm();
    const outer = document.createElement('div');
    const inner = document.createElement('div');
    outer.appendChild(inner);
    document.body.appendChild(outer);
    await flush();

    outer.inert = true;
    inner.inert = true;
    await flush();
    assert.equal(outer.getAttribute('aria-hidden'), 'true');
    assert.equal(inner.getAttribute('aria-hidden'), 'true');

    inner.setAttribute('aria-hidden', 'false');
    await flush();
    inner.inert = false;
    await flush();
    assert.equal(inner.getAttribute('aria-hidden'), 'false',
        'inner root restores its own author aria-hidden on release');
    assert.equal(outer.getAttribute('aria-hidden'), 'true',
        'outer root remains hidden while still inert');

    outer.inert = false;
    await flush();
    check(!outer.hasAttribute('aria-hidden'),
        'outer root returns to its original absent aria-hidden');
  }

  // -------------------------------------------------------------------------
  // 6. One batched mutation: author attribute write + subtree move to another
  //    inert root + outer release. The final owner decides the restored value.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const rootA = document.createElement('div');
    const rootB = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    rootA.appendChild(button);
    document.body.appendChild(rootA);
    document.body.appendChild(rootB);
    await flush();

    rootA.inert = true;
    rootB.inert = true;
    await flush();

    // All three happen synchronously; the queue is drained only afterwards.
    button.setAttribute('tabindex', '5');
    rootB.appendChild(button);
    rootA.inert = false;
    await flush();

    assert.equal(button.getAttribute('tabindex'), '-1',
        'moved node stays constrained by its new owner after the old root released');
    button.focus();
    assert.notEqual(document.activeElement, button,
        'new owner keeps the moved node unfocusable');

    rootB.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '5',
        'final owner restores the author value written in the same batch');
  }

  // Same batch but the node leaves every inert subtree: the pending author
  // write is still the value that must survive.
  {
    const { document, flush } = createRealm();
    const rootA = document.createElement('div');
    const free = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    rootA.appendChild(button);
    document.body.appendChild(rootA);
    document.body.appendChild(free);
    await flush();

    rootA.inert = true;
    await flush();
    button.setAttribute('tabindex', '9');
    free.appendChild(button);
    rootA.inert = false;
    await flush();

    assert.equal(button.getAttribute('tabindex'), '9',
        'node moved out of every inert subtree keeps the pending author value');
  }

  // -------------------------------------------------------------------------
  // 7. Open shadow root: a shadow tree attached after inert starts is adopted,
  //    and slot reassignment transfers ownership without stale restoration.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const holder = document.createElement('div');
    const host = document.createElement('div');
    const shadow = host.attachShadow({ mode: 'open' });
    const slot = document.createElement('slot');
    shadow.appendChild(slot);
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    host.appendChild(button);
    holder.appendChild(host);
    document.body.appendChild(holder);
    await flush();

    holder.inert = true;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'slotted node is managed through the open shadow root');
    button.focus();
    assert.notEqual(document.activeElement, button,
        'slotted node cannot focus while the composed subtree is inert');

    const outside = document.createElement('div');
    document.body.appendChild(outside);
    outside.appendChild(button);
    await flush();
    assert.equal(button.getAttribute('tabindex'), '2',
        'unslotting the node releases it and restores the author value');
  }

  // Shadow root attached after the subtree became inert is adopted live.
  {
    const { document, flush } = createRealm();
    const holder = document.createElement('div');
    const host = document.createElement('div');
    holder.appendChild(host);
    document.body.appendChild(holder);
    await flush();

    holder.inert = true;
    await flush();
    const shadow = host.attachShadow({ mode: 'open' });
    const button = document.createElement('button');
    shadow.appendChild(button);
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'focusable node added to a late-attached open shadow root is adopted');
    holder.inert = false;
    await flush();
    check(!button.hasAttribute('tabindex'),
        'adopted shadow node is released together with the inert root');
  }

  // Slot reassignment between two inert roots: the old root must not restore
  // attributes the new root is still enforcing.
  {
    const { document, flush } = createRealm();
    const rootA = document.createElement('div');
    const rootB = document.createElement('div');
    const hostA = document.createElement('div');
    const hostB = document.createElement('div');
    const shadowA = hostA.attachShadow({ mode: 'open' });
    const shadowB = hostB.attachShadow({ mode: 'open' });
    shadowA.appendChild(document.createElement('slot'));
    shadowB.appendChild(document.createElement('slot'));
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    hostA.appendChild(button);
    rootA.appendChild(hostA);
    rootB.appendChild(hostB);
    document.body.appendChild(rootA);
    document.body.appendChild(rootB);
    await flush();

    rootA.inert = true;
    rootB.inert = true;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1');

    button.setAttribute('tabindex', '6');
    hostB.appendChild(button);
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        're-slotted node stays constrained under the new owning inert root');
    button.focus();
    assert.notEqual(document.activeElement, button,
        're-slotted node remains unfocusable under the new owner');

    rootA.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'the old root does not restore a node it no longer owns');

    rootB.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '6',
        'the final owner restores the author value on release');
  }

  // -------------------------------------------------------------------------
  // 8. Repeated start/stop cycles always converge on the current author
  //    intent, and the public inert property interface is preserved.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    root.appendChild(button);
    document.body.appendChild(root);
    await flush();

    for (let cycle = 0; cycle < 3; cycle++) {
      root.inert = true;
      assert.equal(root.inert, true, 'inert getter reports true while set');
      await flush();
      assert.equal(button.getAttribute('tabindex'), '-1',
          `cycle ${cycle}: node is unfocusable while inert`);
      root.inert = false;
      assert.equal(root.inert, false, 'inert getter reports false after release');
      await flush();
      check(!button.hasAttribute('tabindex'),
          `cycle ${cycle}: node returns to its author state`);
    }

    button.setAttribute('tabindex', '4');
    root.inert = true;
    await flush();
    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '4',
        'author value set between cycles survives another inert round');
    assert.equal(root.inert, false, 'public inert property still works after cycles');
  }

  // -------------------------------------------------------------------------
  // 9. Self-generated mutation records never overwrite recorded author intent
  //    even when several enforcement writes queue up before a flush.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    root.appendChild(button);
    document.body.appendChild(root);

    root.inert = true;
    button.setAttribute('tabindex', '5');
    button.setAttribute('tabindex', '8');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'queued enforcement and author writes settle on the inert state');
    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '8',
        'only author writes survive; polyfill writes are not mistaken for intent');
  }

  // -------------------------------------------------------------------------
  // 10. A move inside the same inert subtree must not destroy and recreate
  //     the InertNode; author intent survives the transient removal record.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const wrapperA = document.createElement('section');
    const wrapperB = document.createElement('section');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    wrapperA.appendChild(button);
    root.appendChild(wrapperA);
    root.appendChild(wrapperB);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    button.setAttribute('tabindex', '5');
    await flush();
    wrapperB.appendChild(button); // removed and re-added within one batch
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'node moved inside the same subtree stays constrained');
    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '5',
        'intent survives an intra-subtree move without premature restoration');
  }

  // -------------------------------------------------------------------------
  // 11. An author who explicitly writes tabindex=-1 keeps that value on
  //     release; it is author intent, not a mediated value.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    root.appendChild(button);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    button.setAttribute('tabindex', '-1');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1');
    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'explicit author -1 is preserved rather than dropped');
    assert.equal(button.tabIndex, -1, 'IDL reflects the preserved -1');
  }

  // -------------------------------------------------------------------------
  // 12. A root that already had aria-hidden=true keeps it on release rather
  //     than having the attribute removed.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    root.setAttribute('aria-hidden', 'true');
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true');
    root.inert = false;
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'pre-existing aria-hidden=true is restored, not removed');
  }

  // -------------------------------------------------------------------------
  // 13. Several managed elements of different kinds restore independently.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    const link = document.createElement('a');
    link.setAttribute('href', '#');
    const span = document.createElement('span');
    root.appendChild(button);
    root.appendChild(link);
    root.appendChild(span);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    span.setAttribute('tabindex', '0');
    link.setAttribute('tabindex', '4');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1');
    assert.equal(link.getAttribute('tabindex'), '-1');
    check(!span.hasAttribute('tabindex'));

    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '2', 'button keeps its value');
    assert.equal(link.getAttribute('tabindex'), '4', 'link keeps the author value');
    assert.equal(span.getAttribute('tabindex'), '0', 'span regains the author-added tabindex');
    assert.equal(span.tabIndex, 0, 'span IDL reflection matches after release');
    span.focus();
    assert.equal(document.activeElement, span, 'span is focusable again after release');
  }

  // -------------------------------------------------------------------------
  // 14. A node moved out while inert and then re-inerted in its new location
  //     tracks the author intent across ownership changes and re-entry.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const rootA = document.createElement('div');
    const rootB = document.createElement('div');
    const button = document.createElement('button');
    rootA.appendChild(button);
    document.body.appendChild(rootA);
    document.body.appendChild(rootB);
    await flush();

    rootA.inert = true;
    await flush();
    button.setAttribute('tabindex', '7');
    rootB.appendChild(button);
    rootA.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '7',
        'moved-out node keeps author intent once no inert root contains it');
    rootB.inert = true;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        're-entering an inert subtree enforces the inert state again');
    button.focus();
    assert.notEqual(document.activeElement, button,
        're-inerted node cannot focus while constrained');
    rootB.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '7',
        'the same author intent is restored after the second release');
  }

  // -------------------------------------------------------------------------
  // 15. Writes that bypass the instance wrapper (the way a browser internal
  //     IDL setter reaches the content attribute) are caught by the observer
  //     fallback: re-enforced when the queue is drained, intent preserved.
  // -------------------------------------------------------------------------
  {
    const { document, flush, realm } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    root.appendChild(button);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    realm.Element.prototype.setAttribute.call(button, 'tabindex', '5');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'a wrapper-bypassing write is re-enforced on the next queue drain');
    root.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '5',
        'the bypass write is still recorded as author intent and restored');
  }

  // -------------------------------------------------------------------------
  // 16. The reflected tabIndex IDL setter routes through the interception
  //     wrapper, so the control is never transiently focusable and focus()
  //     stays a no-op while inert.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const root = document.createElement('div');
    const button = document.createElement('button');
    root.appendChild(button);
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    button.tabIndex = 9;
    assert.equal(button.getAttribute('tabindex'), '-1',
        'IDL tabIndex setter is intercepted synchronously, no focusable window');
    assert.equal(button.tabIndex, -1, 'IDL getter reports the enforced -1');
    button.focus();
    assert.notEqual(document.activeElement, button,
        'focus() remains blocked after an IDL setter write');
    root.inert = false;
    await flush();
    assert.equal(button.tabIndex, 9, 'author IDL value restored after release');
    button.focus();
    assert.equal(document.activeElement, button, 'control focusable after release');
  }

  // -------------------------------------------------------------------------
  // 17. A wrapper-bypassing aria-hidden write follows the same fallback rules
  //     as tabindex.
  // -------------------------------------------------------------------------
  {
    const { document, flush, realm } = createRealm();
    const root = document.createElement('div');
    root.setAttribute('aria-hidden', 'false');
    document.body.appendChild(root);
    await flush();

    root.inert = true;
    await flush();
    realm.Element.prototype.removeAttribute.call(root, 'aria-hidden');
    await flush();
    assert.equal(root.getAttribute('aria-hidden'), 'true',
        'bypassed aria-hidden removal is re-enforced on queue drain');
    root.inert = false;
    await flush();
    check(!root.hasAttribute('aria-hidden'),
        'the bypassed removal is honoured as author intent on release');
  }

  // -------------------------------------------------------------------------
  // 18. A focusable element that is itself an inert root is managed both as
  //     an InertNode (tabindex) and an InertRoot (aria-hidden); both kinds of
  //     author intent are captured and independently restored.
  // -------------------------------------------------------------------------
  {
    const { document, flush } = createRealm();
    const button = document.createElement('button');
    button.setAttribute('tabindex', '2');
    document.body.appendChild(button);
    await flush();

    button.inert = true;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1');
    assert.equal(button.getAttribute('aria-hidden'), 'true');

    button.setAttribute('tabindex', '5');
    button.setAttribute('aria-hidden', 'false');
    await flush();
    assert.equal(button.getAttribute('tabindex'), '-1',
        'self-rooted control stays unfocusable while inert');
    assert.equal(button.getAttribute('aria-hidden'), 'true',
        'self-rooted control stays hidden while inert');
    button.focus();
    assert.notEqual(document.activeElement, button,
        'a focusable inert root cannot focus itself');

    button.inert = false;
    await flush();
    assert.equal(button.getAttribute('tabindex'), '5', 'tabindex intent restored');
    assert.equal(button.getAttribute('aria-hidden'), 'false',
        'aria-hidden intent restored independently of tabindex');

    // Author deletion of aria-hidden on a self-rooted control.
    const other = document.createElement('button');
    document.body.appendChild(other);
    other.inert = true;
    await flush();
    other.removeAttribute('aria-hidden');
    await flush();
    other.inert = false;
    await flush();
    check(!other.hasAttribute('aria-hidden'),
        'deleted aria-hidden stays deleted after release');
  }
}
