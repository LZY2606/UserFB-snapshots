/* AUTO-GENERATED from scenarios.mjs by build-browser-assets.mjs — do not edit. */
// Framework-agnostic regression scenarios for morphdom's preserveSelection
// mode. Runs unchanged under:
//   - task_support/contracts.mjs with the built-in mini DOM + counting assert
//   - the jsdom-based local cross-check runner
//   - test/selection/contracts-page.html in real Chrome (via browser.mjs)
//
// Every scenario builds explicit node references so endpoint assertions can be
// exact (which Text object / offset / anchor-vs-focus role).

function h(doc, tagName, attrs, children) {
  const element = doc.createElement(tagName);
  if (attrs) {
    for (const [name, value] of Object.entries(attrs)) {
      if (value !== null && value !== undefined) {
        element.setAttribute(name, String(value));
      }
    }
  }
  const list = Array.isArray(children) ? children : children == null ? [] : [children];
  for (const child of list) {
    if (child === null || child === undefined || child === false) {
      continue;
    }
    element.appendChild(
      typeof child === 'string' || typeof child === 'number'
        ? doc.createTextNode(String(child))
        : child
    );
  }
  return element;
}

function t(doc, value) {
  return doc.createTextNode(value);
}

function findByAttr(root, name, value) {
  let found = null;
  const walk = (node) => {
    if (found) {
      return;
    }
    if (node.nodeType === 1 && typeof node.getAttribute === 'function' &&
        node.getAttribute(name) === value) {
      found = node;
      return;
    }
    const children = node.childNodes || [];
    for (const child of children) {
      walk(child);
    }
  };
  walk(root);
  return found;
}

function runSelectionScenarios(env) {
  const { doc, morphdom, assert, check } = env;
  const body = doc.body;
  const selection = () => doc.getSelection();
  const setSelection = (anchorNode, anchorOffset, focusNode, focusOffset) => {
    selection().setBaseAndExtent(anchorNode, anchorOffset, focusNode, focusOffset);
  };
  const expectSelection = (label, s, anchorNode, anchorOffset, focusNode, focusOffset) => {
    assert.equal(s.anchorNode, anchorNode, label + ': anchorNode');
    assert.equal(s.anchorOffset, anchorOffset, label + ': anchorOffset');
    assert.equal(s.focusNode, focusNode, label + ': focusNode');
    assert.equal(s.focusOffset, focusOffset, label + ': focusOffset');
  };

  let scenarioCount = 0;
  function scenario(name, fn) {
    scenarioCount++;
    try {
      fn();
    } catch (error) {
      throw new Error('Scenario [' + name + '] failed: ' + (error && error.stack ? error.stack : error));
    }
  }

  // -------------------------------------------------------------------------
  // 1. Collapsed caret survives a strong -> span inline wrapper change with
  //    identical text; the original Text object is gone, the new one is used.
  // -------------------------------------------------------------------------
  scenario('format-tag-change-collapsed', () => {
    const helloOld = t(doc, 'Hello ');
    const worldOld = t(doc, 'world');
    const bangOld = t(doc, '!');
    const p1 = h(doc, 'p', { id: 'p-s1' }, [helloOld, h(doc, 'strong', null, [worldOld]), bangOld]);
    const editor = h(doc, 'div', { id: 'editor-s1' }, [p1]);
    body.appendChild(editor);

    const worldNew = t(doc, 'world');
    const p1To = h(doc, 'p', { id: 'p-s1' }, [
      t(doc, 'Hello '), h(doc, 'span', { class: 'fmt' }, [worldNew]), t(doc, '!')
    ]);
    const editorTo = h(doc, 'div', { id: 'editor-s1' }, [p1To]);

    setSelection(worldOld, 2, worldOld, 2);
    const result = morphdom(editor, editorTo, { preserveSelection: true });

    assert.equal(result, editor, 's1: root returned in place');
    assert.equal(p1.childNodes.length, 3, 's1: paragraph keeps three logical children');
    expectSelection('s1', selection(), worldNew, 2, worldNew, 2);
  });

  // -------------------------------------------------------------------------
  // 2. Reversed selection across inline boundaries: anchor sits in the later
  //    (replaced) word, focus in the earlier reused text node. Roles survive.
  // -------------------------------------------------------------------------
  scenario('reversed-cross-inline', () => {
    const helloOld = t(doc, 'Hello ');
    const worldOld = t(doc, 'world');
    const p2 = h(doc, 'p', { id: 'p-s2' }, [helloOld, h(doc, 'strong', null, [worldOld]), t(doc, '!')]);
    const editor = h(doc, 'div', { id: 'editor-s2' }, [p2]);
    body.appendChild(editor);

    const worldNew = t(doc, 'world');
    const editorTo = h(doc, 'div', { id: 'editor-s2' }, [
      h(doc, 'p', { id: 'p-s2' }, [t(doc, 'Hello '), h(doc, 'span', null, [worldNew]), t(doc, '!')])
    ]);

    // anchor later (end of "world"), focus earlier (inside "Hello ") => reversed
    setSelection(worldOld, 4, helloOld, 3);
    morphdom(editor, editorTo, { preserveSelection: true });

    const s = selection();
    expectSelection('s2', s, worldNew, 4, helloOld, 3);
    assert.ok(s.anchorNode !== s.focusNode, 's2: endpoints are distinct nodes');
    const range = s.getRangeAt(0);
    assert.equal(range.startContainer, helloOld, 's2: ordered range starts at focus side');
    assert.equal(range.startOffset, 3, 's2: range start offset');
    assert.equal(range.endContainer, worldNew, 's2: ordered range ends at anchor side');
    assert.equal(range.endOffset, 4, 's2: range end offset');
  });

  // -------------------------------------------------------------------------
  // 3. Pure insertion with common prefix/suffix: the same Text node is updated
  //    in place and the offset keeps its logical position (default forward).
  // -------------------------------------------------------------------------
  scenario('text-insertion-mapping', () => {
    const oldText = t(doc, 'Hello world');
    const p3 = h(doc, 'p', { id: 'p-s3' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s3' }, [p3]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s3' }, [
      h(doc, 'p', { id: 'p-s3' }, [t(doc, 'Hello brave world')])
    ]);

    setSelection(oldText, 6, oldText, 6); // between the space and "world"
    morphdom(editor, editorTo, { preserveSelection: true });

    assert.equal(oldText.nodeValue, 'Hello brave world', 's3: text was morphed in place');
    expectSelection('s3', selection(), oldText, 6, oldText, 6);
  });

  // -------------------------------------------------------------------------
  // 4. Replacement mapping + per-endpoint affinity (forward/backward).
  // -------------------------------------------------------------------------
  scenario('replacement-affinity-collapsed-forward', () => {
    const oldText = t(doc, 'the quick brown fox');
    const p = h(doc, 'p', { id: 'p-s4a' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s4a' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s4a' }, [
      h(doc, 'p', { id: 'p-s4a' }, [t(doc, 'the quick red fox')])
    ]);
    setSelection(oldText, 12, oldText, 12); // inside "brown"
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s4a', selection(), oldText, 10, oldText, 10); // forward edge of "red"
  });

  scenario('replacement-affinity-collapsed-backward', () => {
    const oldText = t(doc, 'the quick brown fox');
    const p = h(doc, 'p', { id: 'p-s4b' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s4b' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s4b' }, [
      h(doc, 'p', { id: 'p-s4b' }, [t(doc, 'the quick red fox')])
    ]);
    setSelection(oldText, 12, oldText, 12);
    morphdom(editor, editorTo, {
      preserveSelection: { anchorAffinity: 'backward', focusAffinity: 'backward' }
    });
    expectSelection('s4b', selection(), oldText, 13, oldText, 13); // end edge of "red"
  });

  scenario('replacement-per-endpoint-affinity-reversed', () => {
    const oldText = t(doc, 'the quick brown fox');
    const p = h(doc, 'p', { id: 'p-s4c' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s4c' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s4c' }, [
      h(doc, 'p', { id: 'p-s4c' }, [t(doc, 'the quick red fox')])
    ]);
    // anchor at offset 12 (later), focus at offset 11 (earlier): reversed
    setSelection(oldText, 12, oldText, 11);
    morphdom(editor, editorTo, {
      preserveSelection: { anchorAffinity: 'backward', focusAffinity: 'forward' }
    });
    const s = selection();
    expectSelection('s4c', s, oldText, 13, oldText, 10);
    const range = s.getRangeAt(0);
    assert.equal(range.startOffset, 10, 's4c: ordered range starts at forward edge');
    assert.equal(range.endOffset, 13, 's4c: ordered range ends at backward edge');
  });

  // -------------------------------------------------------------------------
  // 5. Deletion maps interior / boundary offsets onto the surviving edge.
  // -------------------------------------------------------------------------
  scenario('deletion-mapping', () => {
    const oldText = t(doc, 'abcdefghij');
    const p = h(doc, 'p', { id: 'p-s5' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s5' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s5' }, [
      h(doc, 'p', { id: 'p-s5' }, [t(doc, 'abfghij')])
    ]);
    setSelection(oldText, 3, oldText, 3); // inside deleted "cde"
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s5', selection(), oldText, 2, oldText, 2);
  });

  scenario('deletion-boundary-mapping', () => {
    const oldText = t(doc, 'abcdefghij');
    const p = h(doc, 'p', { id: 'p-s5b' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s5b' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s5b' }, [
      h(doc, 'p', { id: 'p-s5b' }, [t(doc, 'abfghij')])
    ]);
    setSelection(oldText, 5, oldText, 5); // right after deleted span
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s5b', selection(), oldText, 2, oldText, 2);
  });

  // -------------------------------------------------------------------------
  // 6. Text node split (one text -> three wrapped texts) and merge (three ->
  //    one): identical block text keeps the logical offset.
  // -------------------------------------------------------------------------
  scenario('text-split', () => {
    const oldText = t(doc, 'abcdef');
    const p = h(doc, 'p', { id: 'p-s6a' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s6a' }, [p]);
    body.appendChild(editor);
    const bcNew = t(doc, 'bc');
    const defNew = t(doc, 'def');
    const editorTo = h(doc, 'div', { id: 'editor-s6a' }, [
      h(doc, 'p', { id: 'p-s6a' }, [
        h(doc, 'span', null, [t(doc, 'a')]),
        h(doc, 'span', null, [bcNew]),
        h(doc, 'span', null, [defNew])
      ])
    ]);
    setSelection(oldText, 3, oldText, 3); // the split boundary after "abc"
    morphdom(editor, editorTo, { preserveSelection: true });
    // Block offset 3 is the shared boundary between the "bc" unit ([1,3)) and
    // the "def" unit ([3,6)); the inclusive length-walk resolves the tie to the
    // preceding text node's end -- the same logical caret position.
    expectSelection('s6a', selection(), bcNew, 2, bcNew, 2);
  });

  scenario('text-merge', () => {
    const bcOld = t(doc, 'bc');
    const p = h(doc, 'p', { id: 'p-s6b' }, [
      h(doc, 'span', null, [t(doc, 'a')]),
      h(doc, 'span', null, [bcOld]),
      h(doc, 'span', null, [t(doc, 'def')])
    ]);
    const editor = h(doc, 'div', { id: 'editor-s6b' }, [p]);
    body.appendChild(editor);
    const mergedNew = t(doc, 'abcdef');
    const editorTo = h(doc, 'div', { id: 'editor-s6b' }, [
      h(doc, 'p', { id: 'p-s6b' }, [mergedNew])
    ]);
    setSelection(bcOld, 1, bcOld, 1); // between b and c => block offset 2
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s6b', selection(), mergedNew, 2, mergedNew, 2);
  });

  // -------------------------------------------------------------------------
  // 7. Whole keyed blocks reordered (same parent) with id keys; including a
  //    reversed selection spanning both blocks.
  // -------------------------------------------------------------------------
  scenario('keyed-block-reorder-forward', () => {
    const alpha = t(doc, 'Alpha block');
    const beta = t(doc, 'Beta block');
    const pA = h(doc, 'p', { id: 'a-s7' }, [alpha]);
    const pB = h(doc, 'p', { id: 'b-s7' }, [beta]);
    const editor = h(doc, 'div', { id: 'editor-s7' }, [pA, pB]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s7' }, [
      h(doc, 'p', { id: 'b-s7' }, [t(doc, 'Beta block')]),
      h(doc, 'p', { id: 'a-s7' }, [t(doc, 'Alpha block')])
    ]);
    setSelection(beta, 3, beta, 3);
    morphdom(editor, editorTo, { preserveSelection: true });
    assert.equal(editor.childNodes[0], pB, 's7a: b block moved first');
    assert.equal(editor.childNodes[1], pA, 's7a: a block moved second');
    expectSelection('s7a', selection(), beta, 3, beta, 3);
  });

  scenario('keyed-block-reorder-moved-anchor', () => {
    const alpha = t(doc, 'Alpha block');
    const beta = t(doc, 'Beta block');
    const pA = h(doc, 'p', { id: 'a-s7b' }, [alpha]);
    const pB = h(doc, 'p', { id: 'b-s7b' }, [beta]);
    const editor = h(doc, 'div', { id: 'editor-s7b' }, [pA, pB]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s7b' }, [
      h(doc, 'p', { id: 'b-s7b' }, [t(doc, 'Beta block')]),
      h(doc, 'p', { id: 'a-s7b' }, [t(doc, 'Alpha block')])
    ]);
    setSelection(alpha, 2, alpha, 2);
    morphdom(editor, editorTo, { preserveSelection: true });
    assert.equal(editor.childNodes[1], pA, 's7b: a block is now second');
    expectSelection('s7b', selection(), alpha, 2, alpha, 2);
  });

  scenario('keyed-block-reversed-cross-block', () => {
    const alpha = t(doc, 'Alpha block');
    const beta = t(doc, 'Beta block');
    const pA = h(doc, 'p', { id: 'a-s7c' }, [alpha]);
    const pB = h(doc, 'p', { id: 'b-s7c' }, [beta]);
    const editor = h(doc, 'div', { id: 'editor-s7c' }, [pA, pB]);
    body.appendChild(editor);
    // The update moves b before a, so document order flips relative to the
    // recorded roles: anchor starts in b (old later block), focus in a.
    const editorTo = h(doc, 'div', { id: 'editor-s7c' }, [
      h(doc, 'p', { id: 'b-s7c' }, [t(doc, 'Beta block')]),
      h(doc, 'p', { id: 'a-s7c' }, [t(doc, 'Alpha block')])
    ]);
    setSelection(beta, 5, alpha, 3);
    morphdom(editor, editorTo, { preserveSelection: true });
    const s = selection();
    // Roles are preserved exactly (setBaseAndExtent base=anchor, extent=focus),
    // independent of the sorted Range.
    expectSelection('s7c', s, beta, 5, alpha, 3);
    const range = s.getRangeAt(0);
    // The normalized Range follows the NEW document order (b moved first).
    assert.equal(range.startContainer, beta, 's7c: ordered range starts at moved block b');
    assert.equal(range.startOffset, 5, 's7c: range start offset');
    assert.equal(range.endContainer, alpha, 's7c: ordered range ends at block a');
    assert.equal(range.endOffset, 3, 's7c: range end offset');
  });

  scenario('reversed-cross-block-stable-order', () => {
    const alpha = t(doc, 'Alpha block');
    const beta = t(doc, 'Beta block');
    const pA = h(doc, 'p', { id: 'a-s7d' }, [alpha]);
    const pB = h(doc, 'p', { id: 'b-s7d' }, [beta]);
    const editor = h(doc, 'div', { id: 'editor-s7d' }, [pA, pB]);
    body.appendChild(editor);
    // Same block order and identical text; only a harmless attribute change.
    const editorTo = h(doc, 'div', { id: 'editor-s7d', 'data-rev': '1' }, [
      h(doc, 'p', { id: 'a-s7d' }, [t(doc, 'Alpha block')]),
      h(doc, 'p', { id: 'b-s7d' }, [t(doc, 'Beta block')])
    ]);
    // anchor in the later block (b), focus in the earlier block (a): reversed.
    setSelection(beta, 5, alpha, 3);
    morphdom(editor, editorTo, { preserveSelection: true });
    const s = selection();
    expectSelection('s7d', s, beta, 5, alpha, 3);
    const range = s.getRangeAt(0);
    assert.equal(range.startContainer, alpha, 's7d: ordered range starts in block a');
    assert.equal(range.startOffset, 3, 's7d: range start offset');
    assert.equal(range.endContainer, beta, 's7d: ordered range ends in block b');
    assert.equal(range.endOffset, 5, 's7d: range end offset');
  });

  // -------------------------------------------------------------------------
  // 8. onBeforeElUpdated: false skips a block entirely (exact endpoint kept
  //    on the untouched Text); returning the element exercises the replacement
  //    branch; returning a live replacement element restores into the actual
  //    product.
  // -------------------------------------------------------------------------
  scenario('callback-skip-block-exact-endpoint', () => {
    const oldText = t(doc, 'Keep me exact');
    const p = h(doc, 'p', { id: 'p-s8' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s8' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s8' }, [
      h(doc, 'p', { id: 'p-s8', 'data-changed': 'yes' }, [t(doc, 'Changed entirely')])
    ]);
    setSelection(oldText, 5, oldText, 5);
    morphdom(editor, editorTo, {
      preserveSelection: true,
      onBeforeElUpdated(fromEl) {
        if (fromEl && fromEl.getAttribute && fromEl.getAttribute('id') === 'p-s8') {
          return false;
        }
        return undefined;
      }
    });
    assert.equal(oldText.nodeValue, 'Keep me exact', 's8: skipped block text untouched');
    assert.equal(p.getAttribute('data-changed'), null, 's8: skipped block attrs untouched');
    expectSelection('s8', selection(), oldText, 5, oldText, 5);
  });

  scenario('callback-returns-same-element', () => {
    const worldOld = t(doc, 'world');
    const p = h(doc, 'p', { id: 'p-s8b' }, [
      t(doc, 'Hello '), h(doc, 'strong', null, [worldOld]), t(doc, '!')
    ]);
    const editor = h(doc, 'div', { id: 'editor-s8b' }, [p]);
    body.appendChild(editor);
    const worldNew = t(doc, 'world');
    const editorTo = h(doc, 'div', { id: 'editor-s8b' }, [
      h(doc, 'p', { id: 'p-s8b' }, [t(doc, 'Hello '), h(doc, 'span', null, [worldNew]), t(doc, '!')])
    ]);
    setSelection(worldOld, 2, worldOld, 2);
    morphdom(editor, editorTo, {
      preserveSelection: true,
      onBeforeElUpdated(fromEl) {
        return fromEl; // replacement-element branch with the same live element
      }
    });
    expectSelection('s8b', selection(), worldNew, 2, worldNew, 2);
  });

  scenario('callback-returns-live-replacement', () => {
    const sourceText = t(doc, 'Same callback text');
    const pOld = h(doc, 'p', { id: 'p-s8c' }, [sourceText]);
    const editor = h(doc, 'div', { id: 'editor-s8c' }, [pOld]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s8c' }, [
      h(doc, 'p', { id: 'p-s8c' }, [t(doc, 'Same callback text')])
    ]);
    const replacementText = t(doc, 'Same callback text');
    let replacement = null;
    setSelection(sourceText, 4, sourceText, 4);
    morphdom(editor, editorTo, {
      preserveSelection: true,
      onBeforeElUpdated(fromEl) {
        if (fromEl === pOld) {
          replacement = h(doc, 'p', { id: 'p-s8c', 'data-replaced': '1' }, [replacementText]);
          fromEl.parentNode.replaceChild(replacement, fromEl);
          return replacement;
        }
        return undefined;
      }
    });
    assert.equal(pOld.parentNode, null, 's8c: original block detached');
    assert.equal(replacement.parentNode, editor, 's8c: replacement is the live product');
    expectSelection('s8c', selection(), replacementText, 4, replacementText, 4);
  });

  // -------------------------------------------------------------------------
  // 9. childrenOnly: the root is not morphed itself but its children are; the
  //    selection inside a keyed child is still preserved.
  // -------------------------------------------------------------------------
  scenario('children-only', () => {
    const worldOld = t(doc, 'world');
    const p = h(doc, 'p', { id: 'p-s9' }, [
      t(doc, 'Hello '), h(doc, 'strong', null, [worldOld]), t(doc, '!')
    ]);
    const editor = h(doc, 'div', { id: 'editor-s9' }, [p]);
    body.appendChild(editor);
    const worldNew = t(doc, 'world');
    const editorTo = h(doc, 'div', { id: 'editor-s9' }, [
      h(doc, 'p', { id: 'p-s9' }, [t(doc, 'Hello '), h(doc, 'span', null, [worldNew]), t(doc, '!')])
    ]);
    setSelection(worldOld, 2, worldOld, 2);
    morphdom(editor, editorTo, { childrenOnly: true, preserveSelection: true });
    expectSelection('s9', selection(), worldNew, 2, worldNew, 2);
  });

  // -------------------------------------------------------------------------
  // 10. Root tag replacement (div -> section) with the same root key: morphdom
  //     builds the new root and swaps it in; restore must target the returned
  //     actual root and the moved keyed block.
  // -------------------------------------------------------------------------
  scenario('root-tag-replacement', () => {
    const innerText = t(doc, 'Root swap text');
    const p = h(doc, 'p', { id: 'p-s10' }, [innerText]);
    const root = h(doc, 'div', { id: 'root-s10' }, [p]);
    body.appendChild(root);
    const targetRoot = h(doc, 'section', { id: 'root-s10' }, [
      h(doc, 'p', { id: 'p-s10' }, [t(doc, 'Root swap text')])
    ]);
    setSelection(innerText, 4, innerText, 4);
    const result = morphdom(root, targetRoot, { preserveSelection: true });
    assert.equal(result.nodeName, 'SECTION', 's10: returned root is the new section');
    assert.equal(result.getAttribute('id'), 'root-s10', 's10: key/attrs copied to new root');
    assert.equal(root.parentNode, null, 's10: old root detached');
    assert.equal(result.parentNode, body, 's10: new root mounted');
    assert.equal(findByAttr(result, 'id', 'p-s10').firstChild, innerText, 's10: keyed block moved');
    expectSelection('s10', selection(), innerText, 4, innerText, 4);
  });

  // -------------------------------------------------------------------------
  // 11. contenteditable=false subtrees: an endpoint inside one disables restore
  //     for the whole update; offsets outside one exclude its text.
  // -------------------------------------------------------------------------
  scenario('cef-false-endpoint-skips-restore', () => {
    const widgetText = t(doc, 'widget');
    const widget = h(doc, 'span', { contenteditable: 'false' }, [h(doc, 'b', null, [widgetText])]);
    const p = h(doc, 'p', { id: 'p-s11a' }, [t(doc, 'Hello '), widget, t(doc, ' world')]);
    const editor = h(doc, 'div', { id: 'editor-s11a' }, [p]);
    body.appendChild(editor);
    const widgetTo = h(doc, 'span', { contenteditable: 'false' }, [h(doc, 'b', null, [t(doc, 'widget')])]);
    const editorTo = h(doc, 'div', { id: 'editor-s11a' }, [
      h(doc, 'p', { id: 'p-s11a' }, [
        t(doc, 'Hello '), widgetTo, h(doc, 'strong', null, [t(doc, ' world')])
      ])
    ]);
    setSelection(widgetText, 2, widgetText, 2);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s11a', selection(), widgetText, 2, widgetText, 2);
  });

  scenario('cef-false-text-excluded-from-offset', () => {
    const tailOld = t(doc, ' there');
    const widget = h(doc, 'span', { contenteditable: 'false' }, [t(doc, 'widget')]);
    const p = h(doc, 'p', { id: 'p-s11b' }, [t(doc, 'Hi '), widget, tailOld]);
    const editor = h(doc, 'div', { id: 'editor-s11b' }, [p]);
    body.appendChild(editor);
    const tailNew = t(doc, ' there');
    const widgetTo = h(doc, 'span', { contenteditable: 'false' }, [t(doc, 'widget')]);
    const editorTo = h(doc, 'div', { id: 'editor-s11b' }, [
      h(doc, 'p', { id: 'p-s11b' }, [
        t(doc, 'Hi '), widgetTo, h(doc, 'strong', null, [tailNew])
      ])
    ]);
    // tailOld local offset 3 => block offset 3 ("Hi ") + 3 = 6 because the
    // excluded "widget" contributes zero characters.
    setSelection(tailOld, 3, tailOld, 3);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s11b', selection(), tailNew, 3, tailNew, 3);
  });

  // -------------------------------------------------------------------------
  // 12. Selection outside the update root is never touched.
  // -------------------------------------------------------------------------
  scenario('selection-outside-root-untouched', () => {
    const otherText = t(doc, 'Other editor text');
    const other = h(doc, 'div', { id: 'other-s12' }, [
      h(doc, 'p', { id: 'other-p-s12' }, [otherText])
    ]);
    body.appendChild(other);
    const insideText = t(doc, 'Inside');
    const editor = h(doc, 'div', { id: 'editor-s12' }, [
      h(doc, 'p', { id: 'p-s12' }, [insideText])
    ]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s12' }, [
      h(doc, 'p', { id: 'p-s12' }, [t(doc, 'Inside changed')])
    ]);
    setSelection(otherText, 2, otherText, 2);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s12', selection(), otherText, 2, otherText, 2);
  });

  // -------------------------------------------------------------------------
  // 13. Recorded block vanishes: retreat to the surviving keyed ancestor and
  //     map through its text; when every key is gone collapse at root start.
  // -------------------------------------------------------------------------
  scenario('missing-block-fallback-to-keyed-ancestor', () => {
    const oldText = t(doc, 'Fallback content here');
    const pOld = h(doc, 'p', { id: 'p-s13' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s13' }, [pOld]);
    body.appendChild(editor);
    const newText = t(doc, 'New completely different text');
    const editorTo = h(doc, 'div', { id: 'editor-s13' }, [
      h(doc, 'p', { id: 'p-s13-new' }, [newText])
    ]);
    setSelection(oldText, 5, oldText, 5);
    morphdom(editor, editorTo, { preserveSelection: true });
    assert.equal(pOld.parentNode, null, 's13a: vanished block removed');
    expectSelection('s13a', selection(), newText, 0, newText, 0);
  });

  scenario('all-keys-gone-collapse-root-start', () => {
    const oldText = t(doc, 'Only keyed block');
    const pOld = h(doc, 'p', { id: 'p-s13b' }, [oldText]);
    const root = h(doc, 'div', {}, [pOld]);
    body.appendChild(root);
    const rootTo = h(doc, 'div', {}, [h(doc, 'p', {}, [t(doc, 'Brand new unkeyed paragraph')])]);
    setSelection(oldText, 4, oldText, 4);
    morphdom(root, rootTo, { preserveSelection: true });
    expectSelection('s13b', selection(), root, 0, root, 0);
  });

  // -------------------------------------------------------------------------
  // 14. Default mode (preserveSelection absent/false) never calls restore; on
  //     an isolated selection model the pre-morph node reference is untouched.
  // -------------------------------------------------------------------------
  if (env.isolatedSelection) {
    scenario('default-mode-does-not-restore', () => {
      const worldOld = t(doc, 'world');
      const p = h(doc, 'p', { id: 'p-s14' }, [
        t(doc, 'Hello '), h(doc, 'strong', null, [worldOld]), t(doc, '!')
      ]);
      const editor = h(doc, 'div', { id: 'editor-s14' }, [p]);
      body.appendChild(editor);
      const editorTo = h(doc, 'div', { id: 'editor-s14' }, [
        h(doc, 'p', { id: 'p-s14' }, [
          t(doc, 'Hello '), h(doc, 'span', null, [t(doc, 'world')]), t(doc, '!')
        ])
      ]);
      setSelection(worldOld, 2, worldOld, 2);
      morphdom(editor, editorTo, {});
      expectSelection('s14-default', selection(), worldOld, 2, worldOld, 2);

      const worldOld2 = t(doc, 'world');
      const p2 = h(doc, 'p', { id: 'p-s14b' }, [
        t(doc, 'Hello '), h(doc, 'strong', null, [worldOld2]), t(doc, '!')
      ]);
      const editor2 = h(doc, 'div', { id: 'editor-s14b' }, [p2]);
      body.appendChild(editor2);
      const editorTo2 = h(doc, 'div', { id: 'editor-s14b' }, [
        h(doc, 'p', { id: 'p-s14b' }, [
          t(doc, 'Hello '), h(doc, 'span', null, [t(doc, 'world')]), t(doc, '!')
        ])
      ]);
      setSelection(worldOld2, 2, worldOld2, 2);
      morphdom(editor2, editorTo2, { preserveSelection: false });
      expectSelection('s14-false', selection(), worldOld2, 2, worldOld2, 2);
    });
  }

  // -------------------------------------------------------------------------
  // 15. Surrogate-pair safety: restored offsets never split an emoji pair,
  //     including affinity snaps whose diff edge lands inside a pair.
  // -------------------------------------------------------------------------
  scenario('surrogate-pair-ordinary', () => {
    const oldText = t(doc, 'a😀b');
    const p = h(doc, 'p', { id: 'p-s15a' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s15a' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s15a' }, [
      h(doc, 'p', { id: 'p-s15a' }, [t(doc, 'a😀c')])
    ]);
    setSelection(oldText, 3, oldText, 3);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s15a', selection(), oldText, 3, oldText, 3);
  });

  scenario('surrogate-pair-affinity-edge-nudge', () => {
    // Old text has an unpaired high at index 1 and a two-char replaced span;
    // the forward snap edge in the new emoji text splits the pair, so the
    // restore must nudge forward to offset 3.
    const oldText = t(doc, 'A\uD83DXYb');
    const p = h(doc, 'p', { id: 'p-s15b' }, [oldText]);
    const editor = h(doc, 'div', { id: 'editor-s15b' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s15b' }, [
      h(doc, 'p', { id: 'p-s15b' }, [t(doc, 'A😀ZZb')])
    ]);
    setSelection(oldText, 3, oldText, 3);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s15b', selection(), oldText, 3, oldText, 3);
    assert.equal(oldText.nodeValue, 'A😀ZZb', 's15b: text updated');
  });

  // -------------------------------------------------------------------------
  // 16. <br> counts as one newline in block text and participates in offset
  //     mapping / point resolution.
  // -------------------------------------------------------------------------
  scenario('br-newline-offset', () => {
    const line2Old = t(doc, 'Line2');
    const br = doc.createElement('br');
    const p = h(doc, 'p', { id: 'p-s16' }, [t(doc, 'Line1'), br, line2Old]);
    const editor = h(doc, 'div', { id: 'editor-s16' }, [p]);
    body.appendChild(editor);
    const line2New = t(doc, 'Line2');
    const brTo = doc.createElement('br');
    const editorTo = h(doc, 'div', { id: 'editor-s16' }, [
      h(doc, 'p', { id: 'p-s16' }, [t(doc, 'Line1'), brTo, h(doc, 'span', null, [line2New])])
    ]);
    // "Line1" (5) + "\n" (1) => Line2 starts at block offset 6; local 2 => 8
    setSelection(line2Old, 2, line2Old, 2);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s16', selection(), line2New, 2, line2New, 2);
  });

  scenario('br-only-block-boundary', () => {
    const br = doc.createElement('br');
    const p = h(doc, 'p', { id: 'p-s16b' }, [br]);
    const editor = h(doc, 'div', { id: 'editor-s16b' }, [p]);
    body.appendChild(editor);
    const editorTo = h(doc, 'div', { id: 'editor-s16b' }, [
      h(doc, 'p', { id: 'p-s16b' }, [doc.createElement('br')])
    ]);
    setSelection(p, 0, p, 0);
    morphdom(editor, editorTo, { preserveSelection: true });
    expectSelection('s16b', selection(), p, 0, p, 0);
  });

  // -------------------------------------------------------------------------
  // 17. Custom getNodeKey (data-key) and a keyed block moving ACROSS parents.
  // -------------------------------------------------------------------------
  scenario('custom-key-cross-parent-move', () => {
    const xText = t(doc, 'Traveling block');
    const blockX = h(doc, 'p', { 'data-key': 'block-x' }, [xText]);
    const groupA = h(doc, 'div', { 'data-key': 'group-a' }, [blockX]);
    const blockY = h(doc, 'p', { 'data-key': 'block-y' }, [t(doc, 'Stays put')]);
    const groupB = h(doc, 'div', { 'data-key': 'group-b' }, [blockY]);
    const root = h(doc, 'div', { 'data-key': 'root' }, [groupA, groupB]);
    body.appendChild(root);

    const blockXTo = h(doc, 'p', { 'data-key': 'block-x' }, [t(doc, 'Traveling block')]);
    const groupATo = h(doc, 'div', { 'data-key': 'group-a' }, []);
    const blockYTo = h(doc, 'p', { 'data-key': 'block-y' }, [t(doc, 'Stays put')]);
    const groupBTo = h(doc, 'div', { 'data-key': 'group-b' }, [blockXTo, blockYTo]);
    const rootTo = h(doc, 'div', { 'data-key': 'root' }, [groupATo, groupBTo]);

    const getNodeKey = (node) => {
      if (!node || node.nodeType !== 1) {
        return undefined;
      }
      return node.getAttribute('data-key') || undefined;
    };

    setSelection(xText, 5, xText, 5); // inside "Traveling"
    morphdom(root, rootTo, { preserveSelection: true, getNodeKey });

    assert.equal(blockX.parentNode, groupB, 's17: block x moved into group-b');
    assert.equal(groupA.childNodes.length, 0, 's17: group-a emptied');
    assert.equal(groupB.childNodes[0], blockX, 's17: x is first in group-b');
    assert.equal(groupB.childNodes[1], blockY, 's17: y remains second');
    expectSelection('s17', selection(), xText, 5, xText, 5);
  });

  // -------------------------------------------------------------------------
  // 18. A keyed block is relocated into a NEW keyed wrapper that did not exist
  //     in the source tree (the handleNodeAdded keyed-reuse path). The
  //     selection must follow the live moved block in the actual product.
  // -------------------------------------------------------------------------
  scenario('keyed-block-into-new-keyed-wrapper', () => {
    const line1 = t(doc, 'Line1');
    const line2 = t(doc, 'Line2');
    const br = doc.createElement('br');
    const linesBlock = h(doc, 'p', { 'data-block': 'lines' }, [line1, br, line2]);
    const intro = h(doc, 'p', { 'data-block': 'intro' }, [t(doc, 'Intro text')]);
    const editor = h(doc, 'div', { 'data-block': 'editor' }, [intro, linesBlock]);
    body.appendChild(editor);

    const linesBlockTo = h(doc, 'p', { 'data-block': 'lines' }, [
      t(doc, 'Line1'), doc.createElement('br'), t(doc, 'Line2')
    ]);
    const wrapperTo = h(doc, 'div', { 'data-block': 'lines-box' }, [linesBlockTo]);
    const editorTo = h(doc, 'div', { 'data-block': 'editor' }, [
      h(doc, 'p', { 'data-block': 'intro' }, [t(doc, 'Intro text')]),
      wrapperTo
    ]);

    const getNodeKey = (node) => {
      if (!node || node.nodeType !== 1) {
        return undefined;
      }
      return node.getAttribute('data-block') || undefined;
    };

    setSelection(line2, 1, line2, 1); // block offset 5 + 1 = 6
    morphdom(editor, editorTo, { preserveSelection: true, getNodeKey });

    assert.equal(linesBlock.parentNode, wrapperTo, 's18: live lines block adopted by new wrapper');
    assert.equal(wrapperTo.parentNode, editor, 's18: wrapper mounted under editor');
    assert.equal(linesBlockTo.parentNode, null, 's18: detached target block discarded');
    expectSelection('s18', selection(), line2, 1, line2, 1);
    // The <br> and both text nodes of the live block survive.
    assert.equal(linesBlock.childNodes[0], line1, 's18: line1 text retained');
    assert.equal(linesBlock.childNodes[2], line2, 's18: line2 text retained');
  });

  return { scenarioCount };
}

if (typeof window !== 'undefined') {
  window.runSelectionScenarios = runSelectionScenarios;
}
