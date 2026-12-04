// Shared behavioural cases for preserveSelection. `createHarness` supplies
// DOM helpers; the Node contract runner passes task_support/dom-fixture.mjs
// and the browser demo passes the real document helpers. Each case returns
// an array of [message, boolean] pairs, which the caller turns into real
// assertions (throws on false).
import morphdomFactory from '../src/morphdom.js';
import morphAttrs from '../src/morphAttrs.js';

export const morphdom = morphdomFactory(morphAttrs);

export function runCases(createHarness) {
  const results = [];
  const failed = [];

  function check(caseName, message, condition) {
    results.push({ caseName, message, condition: !!condition });
    if (!condition) {
      failed.push(caseName + ': ' + message);
    }
  }

  function assertPoint(caseName, label, point, expected) {
    const matches =
      point.node === expected.node && point.offset === expected.offset;
    const detail =
      label + ' expected ' +
      describePoint(expected) + ' but got ' + describePoint(point);
    check(caseName, detail, matches);
    return matches;
  }

  function describePoint(point) {
    if (!point || !point.node) {
      return '<none>';
    }
    const nodeName = point.node.nodeName;
    if (point.node.nodeType === 3) {
      return 'text(' + JSON.stringify(point.node.nodeValue) + ')#' + point.offset;
    }
    return nodeName + '#' + point.offset;
  }

  const cases = buildCases(createHarness, check, assertPoint, describePoint);
  cases.forEach(caseFn => caseFn());

  return { results, failed };
}

function buildCases(createHarness, check, assertPoint, describePoint) {
  return [
    // 1. Format-only change around a caret: same logical offset.
    function formatOnly() {
      const name = 'format-only';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['hello world'] }
        ]
      });
      const block = h.byId('block');
      const originalText = block.firstChild;
      h.select(originalText, 3, originalText, 8);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          {
            tag: 'div',
            attrs: { id: 'block' },
            children: [{ tag: 'strong', children: ['h'] }, 'ello world']
          }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      const anchor = h.pointFromOffset('block', 3);
      const focus = h.pointFromOffset('block', 8);
      assertPoint(name, 'anchor', { node: selection.anchorNode, offset: selection.anchorOffset }, anchor);
      assertPoint(name, 'focus', { node: selection.focusNode, offset: selection.focusOffset }, focus);
      check(name, 'text is unchanged', h.logicalText('block') === 'hello world');
    },

    // 2. Backwards selection keeps anchor/focus roles.
    function backwardsSelection() {
      const name = 'backwards-selection';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 5, originalText, 2); // anchor after focus
      const beforeCalls = h.apiCallCount('setBaseAndExtent');
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'span', children: ['abcde'] }, 'f'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      const anchor = h.pointFromOffset('block', 5);
      const focus = h.pointFromOffset('block', 2);
      assertPoint(name, 'anchor stays the backwards anchor', { node: selection.anchorNode, offset: selection.anchorOffset }, anchor);
      assertPoint(name, 'focus stays the backwards focus', { node: selection.focusNode, offset: selection.focusOffset }, focus);
      check(name, 'selection is not collapsed', selection.collapsed === false);
      check(name, 'restore used setBaseAndExtent, not a sorted range', h.apiCallCount('setBaseAndExtent') === beforeCalls + 1);
    },

    // 3. Selection across two keyed blocks keeps block association.
    function crossBlock() {
      const name = 'cross-block';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'a' }, children: ['first'] },
          { tag: 'div', attrs: { id: 'b' }, children: ['second'] }
        ]
      });
      const aText = h.byId('a').firstChild;
      const bText = h.byId('b').firstChild;
      h.select(aText, 2, bText, 4);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'b' }, children: [{ tag: 'em', children: ['seco'] }, 'nd'] },
          { tag: 'div', attrs: { id: 'a' }, children: [{ tag: 'strong', children: ['fi'] }, 'rst'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      const anchor = h.pointFromOffset('a', 2);
      const focus = h.pointFromOffset('b', 4);
      assertPoint(name, 'anchor stays in block a at offset 2', { node: selection.anchorNode, offset: selection.anchorOffset }, anchor);
      assertPoint(name, 'focus stays in block b at offset 4', { node: selection.focusNode, offset: selection.focusOffset }, focus);
      check(name, 'blocks really moved', h.byId('root').firstChild.getAttribute('id') === 'b');
    },

    // 3b. Cross-block selection dragged backwards (anchor in the later
    //     block, focus in the earlier one). If restoration used only a sorted
    //     Range, the roles would flip; they must not.
    function crossBlockBackwards() {
      const name = 'cross-block-backwards';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'a' }, children: ['first'] },
          { tag: 'div', attrs: { id: 'b' }, children: ['second'] }
        ]
      });
      const aText = h.byId('a').firstChild;
      const bText = h.byId('b').firstChild;
      h.select(bText, 3, aText, 1); // anchor in b, focus in a
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'a' }, children: [{ tag: 'strong', children: ['fi'] }, 'rst'] },
          { tag: 'div', attrs: { id: 'b' }, children: [{ tag: 'em', children: ['sec'] }, 'ond'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      assertPoint(name, 'backwards anchor stays in block b', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('b', 3));
      assertPoint(name, 'backwards focus stays in block a', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('a', 1));
      check(name, 'selection is a real non-collapsed selection', selection.collapsed === false);
    },

    // 3c. An endpoint can be an element point (between inline children)
    //     rather than a text point. It must resolve to the same logical text
    //     offset in the new tree.
    function elementPoint() {
      const name = 'element-point';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'b', children: ['ab'] }, { tag: 'i', children: ['cd'] }] }
        ]
      });
      const block = h.byId('block');
      // Anchor at block child index 1 => logical offset 2 (after "ab").
      h.select(block, 1, block, 1);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['ab', { tag: 'em', children: ['cd'] }] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      assertPoint(name, 'element-point anchor maps to the text boundary', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 2));
    },

    // 4. Same-text inline split/merge: strong/span wrappers regroup without
    //    moving offsets.
    function splitMergeWrappers() {
      const name = 'split-merge';
      const h = createHarness({
        id: 'root',
        children: [
          {
            tag: 'div',
            attrs: { id: 'block' },
            children: [
              { tag: 'strong', children: ['Hello '] },
              { tag: 'span', children: ['w'] },
              'orld'
            ]
          }
        ]
      });
      const strongText = h.byId('block').firstChild.firstChild;
      const spanText = h.byId('block').childNodes[1].firstChild;
      h.select(strongText, 1, spanText, 1);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['Hello ', { tag: 'b', children: ['w'] }, 'orld'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      assertPoint(name, 'anchor', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 1));
      assertPoint(name, 'focus', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 7));
      check(name, 'logical text still "Hello world"', h.logicalText('block') === 'Hello world');
    },

    // 5. Insertion before the caret keeps the caret on the same characters.
    function insertionBeforeCaret() {
      const name = 'insert-before';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 4, originalText, 4);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcd', { tag: 'em', children: ['NEW'] }, 'ef'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      check(name, 'logical text grew', h.logicalText('block') === 'abcdNEWef');
      // The caret was at the boundary of the inserted region. Forward
      // affinity follows the inserted text.
      const selection = h.selection();
      assertPoint(name, 'collapsed caret follows insertion (forward)', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 7));
    },

    // 6. Deletion of the text after the caret keeps the caret put.
    function deletionAfterCaretForward() {
      const name = 'delete-after-caret-forward';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 3, originalText, 3);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abc'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      // offset 3 is the shared-prefix boundary, i.e. the end of the new text
      assertPoint(name, 'caret clamps to new text end', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 3));
      check(name, 'text truncated', h.logicalText('block') === 'abc');
    },

    // 7. Endpoint inside a replaced region snaps according to affinity.
    function affinityInsideReplacement() {
      const name = 'affinity';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 2, originalText, 3);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['a', { tag: 'strong', children: ['XY'] }, 'ef'] }
        ]
      });
      morphdom(h.root, to, {
        preserveSelection: { anchorAffinity: 'backward', focusAffinity: 'forward' }
      });
      const selection = h.selection();
      // Old "bcd" (1..4) became "XY" (1..3).
      assertPoint(name, 'backward anchor snaps before replacement', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 1));
      assertPoint(name, 'forward focus snaps after replacement', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 3));
    },

    // 8. Surrogate pairs are never cut.
    function surrogatePair() {
      const name = 'surrogate';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['ab\u{1F600}cd'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      // Offset 3 sits between the high and low surrogate halves of the emoji.
      h.select(originalText, 3, originalText, 3);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'span', children: ['ab\u{1F600}'] }, 'cd'] }
        ]
      });
      morphdom(h.root, to, {
        preserveSelection: { anchorAffinity: 'forward', focusAffinity: 'backward' }
      });
      const selection = h.selection();
      assertPoint(name, 'forward anchor leaves the pair forward', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 4));
      assertPoint(name, 'backward focus leaves the pair backward', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 2));
      check(name, 'anchor is not inside the pair', !isBetweenSurrogates(selection.anchorNode, selection.anchorOffset));
      check(name, 'focus is not inside the pair', !isBetweenSurrogates(selection.focusNode, selection.focusOffset));
    },

    // 9. contenteditable=false is excluded from the text model, and an
    //    endpoint inside it means the selection is left alone.
    function contenteditableFalse() {
      const name = 'contenteditable-false';
      const h = createHarness({
        id: 'root',
        children: [
          {
            tag: 'div',
            attrs: { id: 'block' },
            children: ['ab', { tag: 'span', attrs: { contenteditable: 'false' }, children: ['XX'] }, 'cd']
          }
        ]
      });
      const excludedText = h.byId('block').childNodes[1].firstChild;
      h.select(excludedText, 1, excludedText, 1);
      const before = h.selection();
      const beforeMutations = h.mutationCount();
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['ab', { tag: 'span', attrs: { contenteditable: 'false' }, children: ['YY'] }, 'cd'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      check(name, 'selection untouched when endpoint is excluded', h.mutationCount() === beforeMutations);
      check(name, 'excluded subtree is not part of logical text', h.logicalText('block') === 'abcd');
      const after = h.selection();
      check(name, 'excluded endpoint is still the (morphed) excluded text', after.anchorNode === excludedText);
      void before;
    },

    // 9b. Only one endpoint may be in an excluded subtree. The spec says this
    //     update then gets no extra restore at all, not even the other end.
    //     The block here is the keyless update root, and text before the
    //     excluded subtree changes, so without the capture-time exclusion the
    //     excluded endpoint would be mapped to a different point.
    function contenteditableFalseOneEndpoint() {
      const name = 'contenteditable-false-one-endpoint';
      const h = createHarness({
        tag: 'div',
        id: 'root',
        children: [
          'xx',
          { tag: 'span', attrs: { contenteditable: 'false' }, children: ['XX'] },
          'yy'
        ]
      });
      const plainText = h.root.firstChild;
      const excludedText = h.root.childNodes[1].firstChild;
      // Plain anchor in "xx", excluded focus.
      h.select(plainText, 1, excludedText, 1);
      const beforeMutations = h.mutationCount();
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          'xxADDEDTEXT',
          { tag: 'span', attrs: { contenteditable: 'false' }, children: ['YY'] },
          'yy'
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      // The plain side changed substantially; if any restore had happened the
      // Selection API would have been invoked. It must not be.
      check(name, 'no restore when either endpoint is excluded', h.mutationCount() === beforeMutations);
      const selection = h.selection();
      check(name, 'anchor role still points where the browser left it', selection.anchorNode === plainText && selection.anchorOffset === 1);
      check(name, 'focus still points at the excluded text', selection.focusNode === excludedText);
    },

    // 10. contenteditable=false siblings do not shift offsets on either side.
    function contenteditableFalseOffsets() {
      const name = 'contenteditable-offsets';
      const h = createHarness({
        id: 'root',
        children: [
          {
            tag: 'div',
            attrs: { id: 'block' },
            children: [{ tag: 'span', attrs: { contenteditable: 'false' }, children: ['HEAD'] }, 'abcdef']
          }
        ]
      });
      const textNode = h.byId('block').lastChild;
      h.select(textNode, 3, textNode, 3);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'span', attrs: { contenteditable: 'false' }, children: ['HEADER'] }, 'abc', { tag: 'i', children: ['d'] }, 'ef'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      assertPoint(name, 'offset ignores excluded prefix', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 3));
    },

    // 11. BR contributes one newline to the logical text, so offsets after a
    //     BR include it.
    function brNewline() {
      const name = 'br-newline';
      const h = createHarness({
        id: 'root',
        children: [
          {
            tag: 'div',
            attrs: { id: 'block' },
            children: ['ab', { tag: 'br' }, 'cdef']
          }
        ]
      });
      const textNode = h.byId('block').lastChild;
      h.select(textNode, 2, textNode, 2); // logical offset 3 + 2 = 5 ("ab\ncd|ef")
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['ab', { tag: 'br' }, 'cd', { tag: 'br' }, 'ef'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      check(name, 'logical text includes br newlines', h.logicalText('block') === 'ab\ncd\nef');
      // Old text "ab\ncdef" (len 7). New text "ab\ncd\nef" (len 8). A br
      // was inserted at the caret (logical 5), so forward affinity follows
      // the inserted newline and the caret stays before "ef".
      const selection = h.selection();
      assertPoint(name, 'forward caret follows the inserted br', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 6));
    },

    // 12. Dropping the anchor block falls back to a surviving keyed ancestor.
    function keyedAncestorFallback() {
      const name = 'keyed-ancestor-fallback';
      const h = createHarness({
        id: 'root',
        children: [
          {
            tag: 'div',
            attrs: { id: 'outer', 'data-key': 'outer' },
            children: [{ tag: 'span', attrs: { id: 'inner', 'data-key': 'inner' }, children: ['abcdef'] }]
          }
        ]
      });
      const innerText = h.byId('inner').firstChild;
      h.select(innerText, 2, innerText, 2);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'outer', 'data-key': 'outer' }, children: ['ab', { tag: 'i', children: ['c'] }, 'def'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true, getNodeKey: node => node.nodeType === 1 ? node.getAttribute('data-key') : null });
      const selection = h.selection();
      // The inner block vanished; the outer keyed block saw the same text.
      assertPoint(name, 'anchor falls back to outer keyed block', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('outer', 2));
    },

    // 13. All recorded keyed ancestors vanish => collapse to the returned
    //     root's beginning.
    function allBlocksVanished() {
      const name = 'all-blocks-vanished';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'gone', 'data-key': 'gone' }, children: ['abcdef'] }
        ]
      });
      const goneText = h.byId('gone').firstChild;
      h.select(goneText, 3, goneText, 3);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'fresh', 'data-key': 'fresh' }, children: ['zzz'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true, getNodeKey: node => node.nodeType === 1 ? node.getAttribute('data-key') : null });
      const selection = h.selection();
      // Result root is a DIV with no text of its own; the start point is the
      // DOM point at child index 0.
      const rootStart = { node: h.root, offset: 0 };
      assertPoint(name, 'collapsed at start of result root', { node: selection.anchorNode, offset: selection.anchorOffset }, rootStart);
      assertPoint(name, 'focus also at start of result root', { node: selection.focusNode, offset: selection.focusOffset }, rootStart);
      check(name, 'selection is collapsed', selection.collapsed === true);
    },

    // 14. onBeforeElUpdated returning a replacement element is what actually
    //     lands; restoration must use that replacement, not the target tree.
    function onBeforeElUpdatedReplacement() {
      const name = 'before-updated-replacement';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      const originalBlock = h.byId('block');
      h.select(originalText, 2, originalText, 6);
      let replacementUsed = null;
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abc', { tag: 'b', children: ['XYZ'] }, 'f'] }
        ]
      });
      // Replace the block with a fresh element, as Phoenix LiveView does:
      // the replacement is inserted into the live tree before morphdom
      // morphs it towards the target. The real text becomes "abcXYZf".
      morphdom(h.root, to, {
        preserveSelection: true,
        onBeforeElUpdated(fromEl, toEl) {
          if (toEl.getAttribute && toEl.getAttribute('id') === 'block') {
            replacementUsed = h.build({ tag: 'div', attrs: { id: 'block' } });
            fromEl.parentNode.replaceChild(replacementUsed, fromEl);
            return replacementUsed;
          }
        }
      });
      check(name, 'the returned replacement is the live block', h.byId('block') === replacementUsed);
      check(name, 'the original block is gone', h.byId('block') !== originalBlock);
      check(name, 'real DOM text is the target text', h.logicalText('block') === 'abcXYZf');
      const selection = h.selection();
      // Prefix "abc" is unchanged, so offset 2 stays at "abc" offset 2.
      assertPoint(name, 'anchor resolves against the replacement', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 2));
      // Offset 6 is past the replaced region, so it lands at the new end.
      assertPoint(name, 'focus resolves against the replacement', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 7));
    },

    // 15. onBeforeElUpdated returning false skips the subtree; the target
    //     text never lands and restoration matches the untouched DOM.
    function onBeforeElUpdatedSkip() {
      const name = 'before-updated-skip';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 4, originalText, 4);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['zzzzzz'] }
        ]
      });
      let skiWell = null;
      morphdom(h.root, to, {
        preserveSelection: true,
        onBeforeElUpdated(fromEl, toEl) {
          if (toEl.getAttribute && toEl.getAttribute('id') === 'block') {
            skiWell = true;
            return false;
          }
        }
      });
      check(name, 'subtree was skipped', skiWell === true && h.logicalText('block') === 'abcdef');
      const selection = h.selection();
      assertPoint(name, 'caret still at offset 4 of the untouched text', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 4));
    },

    // 16. childrenOnly updates the parent's children but restores the
    //     selection against the parent that was actually morphed.
    function childrenOnly() {
      const name = 'children-only';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 2, originalText, 2);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'ignored' },
        children: [{ tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'strong', children: ['ab'] }, 'cdef'] }]
      });
      const result = morphdom(h.root, to, { preserveSelection: true, childrenOnly: true });
      check(name, 'root identity is kept with childrenOnly', result === h.root);
      check(name, 'childrenOnly leaves the root element itself untouched', h.root.nodeName === 'DIV');
      const selection = h.selection();
      assertPoint(name, 'caret restored through childrenOnly', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 2));
    },

    // 17. Text-node roots use the text itself as the block.
    function textRoot() {
      const name = 'text-root';
      const h = createHarness({ text: 'abcdef' });
      const original = h.root;
      h.selectTextRoot(2, 5);
      const result = morphdom(h.root, h.createText('abcXYf'), { preserveSelection: true });
      check(name, 'text root morphed in place', result === original);
      check(name, 'text updated', h.root.nodeValue === 'abcXYf');
      const selection = h.selection();
      assertPoint(name, 'prefix anchor survives', { node: selection.anchorNode, offset: selection.anchorOffset }, { node: h.root, offset: 2 });
      assertPoint(name, 'focus clamps to the new text end (forward)', { node: selection.focusNode, offset: selection.focusOffset }, { node: h.root, offset: 5 });
    },

    // 18. Default mode is byte-for-byte the old behaviour: selection is not
    //     touched and the browser keeps its own (stale) endpoints.
    function defaultModeUnchanged() {
      const name = 'default-mode';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 3, originalText, 3);
      const beforeMutations = h.mutationCount();
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [{ tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'i', children: ['abc'] }, 'def'] }]
      });
      morphdom(h.root, to); // no preserveSelection
      check(name, 'selection untouched without the option', h.mutationCount() === beforeMutations);
      const selection = h.selection();
      check(name, 'selection still points at the original (stale) text node', selection.anchorNode === originalText);
      check(name, 'selection offset is untouched', selection.anchorOffset === 3);
    },

    // 19. Selection outside the update root is never touched.
    function outsideRoot() {
      const name = 'outside-root';
      const h = createHarness({
        doc: 'two-roots',
        id: 'root',
        children: [{ tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }],
        other: { tag: 'div', attrs: { id: 'outside' }, children: ['outside text'] }
      });
      const outsideText = h.byId('outside').firstChild;
      h.select(outsideText, 2, outsideText, 4);
      const beforeMutations = h.mutationCount();
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [{ tag: 'div', attrs: { id: 'block' }, children: ['zyxwvu'] }]
      });
      morphdom(h.root, to, { preserveSelection: true });
      check(name, 'outside selection untouched', h.mutationCount() === beforeMutations);
    },

    // 20. Selecting a whole keyed block survives a total text replacement
    //     with forward affinity to the new region's end.
    function replacementForward() {
      const name = 'replacement-forward';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 2, originalText, 3);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [{ tag: 'div', attrs: { id: 'block' }, children: ['XYZ'] }]
      });
      morphdom(h.root, to, { preserveSelection: true });
      const selection = h.selection();
      // Prefix 0, suffix 0; both endpoints are inside the replaced region.
      assertPoint(name, 'anchor snaps to end of new text (forward)', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 3));
      assertPoint(name, 'focus snaps to end of new text (forward)', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 3));
      check(name, 'collapsed because both snapped to the same edge', selection.collapsed === true);
    }

,
    // 21. Replacing the update root itself (incompatible node names) still
    //     restores against the returned node, not the discarded original.
    function rootReplacement() {
      const name = 'root-replacement';
      const h = createHarness({
        tag: 'section',
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 2, originalText, 5);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root-morphed' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'em', children: ['abc'] }, 'def'] }
        ]
      });
      const result = morphdom(h.root, to, { preserveSelection: true });
      check(name, 'the returned root is a new element', result !== h.root);
      check(name, 'the new root is the returned DIV', result.nodeName === 'DIV');
      check(name, 'the original root was replaced in the parent', h.container.firstChild === result);
      check(name, 'the keyed block was carried into the new root', !!h.byId('block'));

      // moveChildren reuses the original block element, so the focus text is
      // still there. Only the root node changed identity. Restoration must
      // resolve against the returned root, and the anchor must therefore
      // still exist (rather than collapsing at the returned root's start).
      const selection = h.selection();
      check(name, 'anchor is a text point, not the root', selection.anchorNode && selection.anchorNode.nodeType === 3);
      check(name, 'focus is a text point, not the root', selection.focusNode && selection.focusNode.nodeType === 3);
      check(name, 'anchor and focus are in the returned root', result.contains(selection.anchorNode) && result.contains(selection.focusNode));
      check(name, 'text content is unchanged', h.logicalText('block') === 'abcdef');
      assertPoint(name, 'anchor keeps its logical offset', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 2));
      assertPoint(name, 'focus keeps its logical offset', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 5));
    },

    // 22. A keyed block that moves to a different parent (and keeps its
    //     text) still resolves by key, even though its ancestor chain changed.
    function keyedMoveAcrossParents() {
      const name = 'keyed-cross-parent';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'left' }, children: [{ tag: 'span', attrs: { id: 'item', 'data-key': 'item' }, children: ['hello'] }] },
          { tag: 'div', attrs: { id: 'right' }, children: ['other'] }
        ]
      });
      const itemText = h.byId('item').firstChild;
      h.select(itemText, 2, itemText, 4);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'left' }, children: ['other'] },
          { tag: 'div', attrs: { id: 'right' }, children: [{ tag: 'span', attrs: { id: 'item', 'data-key': 'item' }, children: ['hello'] }] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true, getNodeKey: node => node.nodeType === 1 ? node.getAttribute('data-key') : null });
      check(name, 'the keyed block really moved under right', h.byId('item').parentNode === h.byId('right'));
      const selection = h.selection();
      assertPoint(name, 'anchor follows the keyed block to its new parent', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('item', 2));
      assertPoint(name, 'focus follows the keyed block to its new parent', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('item', 4));
    },

    // 23. Deleting text right before the caret keeps the caret on the shared
    //     suffix characters.
    function deletionBeforeCaret() {
      const name = 'delete-before-caret';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['xxSAMEyy', { tag: 'em', children: ['gone'] }, 'tail'] }
        ]
      });
      const tailText = h.byId('block').lastChild;
      h.select(tailText, 2, tailText, 2); // logical offset at "ta|il"
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['xxSAMEyy', 'tail'] }
        ]
      });
      morphdom(h.root, to, { preserveSelection: true });
      check(name, 'deletion landed', h.logicalText('block') === 'xxSAMEyytail');
      const selection = h.selection();
      assertPoint(name, 'caret keeps the suffix characters', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 10));
    },

    // 24. A keyed block whose own text is entirely replaced: a caret inside
    //     the replaced text takes the configured affinity edge.
    function keyedBlockTextReplacement() {
      const name = 'keyed-replaced-text';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block', 'data-key': 'block' }, children: ['OLD'] }
        ]
      });
      const text = h.byId('block').firstChild;
      // "OLD" -> "REPLACED" shares the suffix "D", so old offsets 0..2 are
      // inside the changed region, and 2..3 is the shared suffix.
      h.select(text, 0, text, 1);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [{ tag: 'div', attrs: { id: 'block', 'data-key': 'block' }, children: ['REPLACEY'] }]
      });
      morphdom(h.root, to, {
        preserveSelection: { anchorAffinity: 'backward', focusAffinity: 'forward' },
        getNodeKey: node => node.nodeType === 1 ? node.getAttribute('data-key') : null
      });
      const selection = h.selection();
      // No shared prefix or suffix: both endpoints sit inside the replaced
      // region, so backward goes before it and forward after it.
      assertPoint(name, 'backward anchor snaps before the replacement', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 0));
      assertPoint(name, 'forward focus snaps after the replacement', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 8));
    },

    // 25. Enabling preserveSelection must not fall back to an innerHTML
    //     rebuild: untouched keyed elements keep their identity and state.
    function noInnerHtmlRebuild() {
      const name = 'no-innerhtml-rebuild';
      const h = createHarness({
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'keep' }, children: ['stable'] },
          { tag: 'div', attrs: { id: 'form' }, children: [{ tag: 'input', attrs: { id: 'field', value: 'typed' } }, 'label'] }
        ]
      });
      const keepEl = h.byId('keep');
      const fieldEl = h.byId('field');
      // Simulate live state that an innerHTML rebuild would wipe: an expando
      // plus a value property that differs from the attribute.
      fieldEl.liveState = 'user typed';
      fieldEl.value = 'user typed';
      const keepText = keepEl.firstChild;
      h.select(keepText, 2, keepText, 2);
      const to = h.build({
        tag: 'div',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'keep' }, children: [{ tag: 'b', children: ['st'] }, 'able'] },
          { tag: 'div', attrs: { id: 'form' }, children: [{ tag: 'input', attrs: { id: 'field', value: 'typed' } }, 'label'] }
        ]
      });
      // The target input carries the same value, so the special handler keeps
      // the live value only because the same element was reused.
      morphdom(h.root, to, { preserveSelection: true });
      check(name, 'the untouched keyed element kept its identity', h.byId('keep') === keepEl);
      check(name, 'the untouched input kept its identity', h.byId('field') === fieldEl);
      check(name, 'live expando state survived (no html rebuild)', fieldEl.liveState === 'user typed');
      const selection = h.selection();
      assertPoint(name, 'caret restored after a wrapping change', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('keep', 2));
    },

    // 26. An incompatible root element name (DIV -> SPAN) is replaced by a
    //     fresh element carrying the old children. The keyed block survives,
    //     and the selection must resolve against the actually-returned root.
    function incompatibleRootName() {
      const name = 'incompatible-root-name';
      const h = createHarness({
        tag: 'div',
        id: 'root',
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: ['abcdef'] }
        ]
      });
      const originalText = h.byId('block').firstChild;
      h.select(originalText, 2, originalText, 4);
      const to = h.build({
        tag: 'span',
        attrs: { id: 'root' },
        children: [
          { tag: 'div', attrs: { id: 'block' }, children: [{ tag: 'i', children: ['ab'] }, 'cdef'] }
        ]
      });
      const result = morphdom(h.root, to, { preserveSelection: true });
      check(name, 'returned root is a SPAN', result.nodeName === 'SPAN');
      check(name, 'returned root is live in the container', h.container.firstChild === result);
      check(name, 'keyed block was carried into the SPAN', !!h.byId('block'));
      const selection = h.selection();
      check(name, 'anchor is inside the returned SPAN', result.contains(selection.anchorNode));
      check(name, 'focus is inside the returned SPAN', result.contains(selection.focusNode));
      assertPoint(name, 'anchor keeps its logical offset', { node: selection.anchorNode, offset: selection.anchorOffset }, h.pointFromOffset('block', 2));
      assertPoint(name, 'focus keeps its logical offset', { node: selection.focusNode, offset: selection.focusOffset }, h.pointFromOffset('block', 4));
    }
  ];
}

// ---- tiny local helpers used by a few cases ----

function isValidTextPoint(node, offset) {
  if (!node) return false;
  if (node.nodeType === 3) return Number.isInteger(offset) && offset >= 0 && offset <= node.nodeValue.length;
  return Number.isInteger(offset) && offset >= 0 && offset <= node.childNodes.length;
}

function isBetweenSurrogates(node, offset) {
  if (!node || node.nodeType !== 3 || offset <= 0 || offset >= node.nodeValue.length) {
    return false;
  }
  const high = node.nodeValue.charCodeAt(offset - 1);
  const low = node.nodeValue.charCodeAt(offset);
  return high >= 0xd800 && high <= 0xdbff && low >= 0xdc00 && low <= 0xdfff;
}
