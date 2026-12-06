// Regression contract for morphdom's optional preserveSelection mode.
//
// Run with:
//   node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
//
// The suite drives the REAL src/morphdom.js + src/selection.js through a
// compact but spec-faithful DOM/Selection harness (test/selection/mini-dom.mjs),
// asserting exact anchor/focus nodes and offsets for forward and reversed
// selections, format split/merge with identical text, insert/delete, keyed
// block reorder/cross-parent moves, callback skips/replacements, childrenOnly,
// root swaps, contenteditable=false exclusion, outside-root selections, key
// fallback and surrogate-safe mapping.
//
// The identical scenario matrix also runs in real Chrome via
// test/selection/contracts-page.html through task_support/browser.mjs (and is
// cross-checked under jsdom during development).

import { createMiniDocument, h, getNodeKeyByDataKey } from '../test/selection/mini-dom.mjs';
import { runSelectionScenarios } from '../test/selection/scenarios.mjs';
import {
  mapOffsetThroughText,
  collectBlock,
  pointToBlockOffset,
  resolveBlockPoint,
  isMidSurrogatePosition,
  normalizeAffinity,
  captureSelection,
  restoreSelection
} from '../src/selection.js';

export default async function runContracts({ assert, check }) {
  // -------------------------------------------------------------------------
  // Pure text-mapping contract (UTF-16 code units, prefix/suffix, affinity,
  // surrogate safety).
  // -------------------------------------------------------------------------
  assert.equal(normalizeAffinity('forward'), 'forward', 'affinity forward normalized');
  assert.equal(normalizeAffinity('backward'), 'backward', 'affinity backward normalized');
  assert.equal(normalizeAffinity('anything-else'), 'forward', 'unknown affinity defaults forward');
  assert.equal(normalizeAffinity(undefined), 'forward', 'missing affinity defaults forward');

  assert.equal(mapOffsetThroughText('Hello world!', 'Hello world!', 8, 'forward'), 8,
    'identical text keeps offset');
  assert.equal(mapOffsetThroughText('abc', 'aXbc', 1, 'forward'), 1,
    'pure insertion: boundary maps to forward edge');
  assert.equal(mapOffsetThroughText('abc', 'aXbc', 2, 'forward'), 3,
    'pure insertion: suffix offset shifts by inserted length');
  assert.equal(mapOffsetThroughText('aXbc', 'abc', 1, 'forward'), 1,
    'deletion: offset before removed span maps to prefix edge');
  assert.equal(mapOffsetThroughText('aXbc', 'abc', 2, 'forward'), 1,
    'deletion: offset after removed span collapses to same point');
  assert.equal(mapOffsetThroughText('the quick brown fox', 'the quick red fox', 12, 'forward'), 10,
    'replacement interior offset snaps to new start (forward)');
  assert.equal(mapOffsetThroughText('the quick brown fox', 'the quick red fox', 12, 'backward'), 13,
    'replacement interior offset snaps to new end (backward)');
  assert.equal(mapOffsetThroughText('abcdefghij', 'abfghij', 3, 'forward'), 2,
    'deleted interior maps to surviving edge');
  assert.equal(mapOffsetThroughText('abcdefghij', 'abfghij', 7, 'forward'), 4,
    'unchanged suffix maps directly');

  // Surrogate pairs must never be split by a mapped offset.
  const forwardNudge = mapOffsetThroughText('A\uD83DXYb', 'A😀ZZb', 3, 'forward');
  assert.equal(forwardNudge, 3, 'forward snap crossing a pair nudges after the pair');
  check(!isMidSurrogatePosition('A😀ZZb', forwardNudge), 'forward result is not mid-surrogate');
  const backwardNudge = mapOffsetThroughText('aZZ\uDE00b', 'aX😀b', 2, 'backward');
  assert.equal(backwardNudge, 2, 'backward snap crossing a pair nudges before the pair');
  check(!isMidSurrogatePosition('aX😀b', backwardNudge), 'backward result is not mid-surrogate');
  for (const aff of ['forward', 'backward']) {
    for (const off of [0, 1, 2, 3, 4]) {
      const mapped = mapOffsetThroughText('a😀b', 'a😀c', off, aff);
      check(!isMidSurrogatePosition('a😀c', mapped),
        'emoji mapping offset ' + off + '/' + aff + ' stays pair-safe');
      check(mapped >= 0 && mapped <= 4, 'mapped offset stays in range');
    }
  }

  // -------------------------------------------------------------------------
  // Block text collection contract: DOM order, br => one newline,
  // contenteditable=false subtrees excluded; point <-> offset round trip.
  // -------------------------------------------------------------------------
  {
    const doc = createMiniDocument();
    const br = doc.createElement('br');
    const excludedText = doc.createTextNode('secret');
    const excluded = h(doc, 'span', { contenteditable: 'false' }, [excludedText]);
    const text1 = doc.createTextNode('Line1');
    const text2 = doc.createTextNode('Line2');
    const block = h(doc, 'p', { id: 'block-collect' }, [text1, br, excluded, text2]);

    const collected = collectBlock(block);
    assert.equal(collected.text, 'Line1\nLine2', 'block text concatenates in DOM order with br newline and excludes cef=false');

    assert.equal(pointToBlockOffset(collected, text2, 2), 8, 'text point maps to block UTF-16 offset (5+1+2)');
    assert.equal(pointToBlockOffset(collected, text1, 5), 5, 'end of first text maps at br position');
    assert.equal(pointToBlockOffset(collected, excludedText, 0), null, 'excluded text point is not representable');
    assert.equal(pointToBlockOffset(collected, block, 0), 0, 'element boundary maps via boundary marks');

    const point = resolveBlockPoint(block, collected, 8);
    assert.equal(point.node, text2, 'offset 8 resolves to Line2 text node');
    assert.equal(point.offset, 2, 'offset 8 resolves to local offset 2');
    const brPoint = resolveBlockPoint(block, collected, 5);
    check(brPoint.node === text1 || brPoint.node === block, 'br position resolves to an equivalent boundary');
  }

  // -------------------------------------------------------------------------
  // End-to-end scenario matrix against the real morphdom implementation with
  // the mini DOM/Selection. Global document/HTMLElement are installed first so
  // src/util.js captures this document and morphdom's HTMLElement instanceof
  // branch resolves to the mini element class.
  // -------------------------------------------------------------------------
  const doc = createMiniDocument();
  globalThis.document = doc;
  globalThis.HTMLElement = doc.HTMLElement;

  const morphdom = (await import('../src/index.js')).default;
  check(typeof morphdom === 'function', 'morphdom factory default export is a function');

  const { scenarioCount } = runSelectionScenarios({
    doc,
    morphdom,
    assert,
    check,
    isolatedSelection: true
  });
  check(scenarioCount >= 18, 'at least 18 scenario groups executed, got ' + scenarioCount);

  // -------------------------------------------------------------------------
  // Capture/restore direct contract: roles stay separate and a snapshot with a
  // missing key falls back to the returned root start.
  // -------------------------------------------------------------------------
  {
    const localDoc = createMiniDocument();
    globalThis.document = localDoc;
    globalThis.HTMLElement = localDoc.HTMLElement;
    const textNode = localDoc.createTextNode('Role retention text');
    const block = h(localDoc, 'p', { id: 'role-block' }, [textNode]);
    const root = h(localDoc, 'div', { id: 'role-root' }, [block]);
    localDoc.body.appendChild(root);
    const selection = localDoc.getSelection();

    // Reversed cross-role arrangement: anchor at the end, focus at the start.
    selection.setBaseAndExtent(textNode, 18, textNode, 4);
    const snapshot = captureSelection(root, (node) => getNodeKeyByDataKey(node) || (node.getAttribute && node.getAttribute('id')), true);
    check(snapshot && snapshot.anchor && snapshot.focus, 'capture returns anchor+focus records');
    assert.equal(snapshot.anchor.candidates[0].key, 'role-block', 'anchor recorded nearest keyed block');
    assert.equal(snapshot.anchor.candidates[0].offset, 18, 'anchor recorded block UTF-16 offset');
    assert.equal(snapshot.focus.candidates[0].offset, 4, 'focus recorded independently');
    assert.equal(snapshot.anchor.affinity, 'forward', 'anchor default affinity forward');
    assert.equal(snapshot.focus.affinity, 'forward', 'focus default affinity forward');

    // Simulate the block disappearing from the actual product: restore must
    // collapse to the returned root start and preserve both roles there.
    root.removeChild(block);
    const restored = restoreSelection(snapshot, root, (node) => (node.getAttribute && node.getAttribute('id')) || node.id);
    check(restored === true, 'restore reports success');
    assert.equal(selection.anchorNode, root, 'all keys gone: anchor collapses to root start');
    assert.equal(selection.anchorOffset, 0, 'root start offset 0');
    assert.equal(selection.focusNode, root, 'all keys gone: focus also collapses to root start');
    assert.equal(selection.focusOffset, 0, 'root start offset 0');

    // Selection outside the root yields no snapshot.
    const other = h(localDoc, 'div', { id: 'other-root' }, [localDoc.createTextNode('outside')]);
    localDoc.body.appendChild(other);
    const otherText = other.firstChild;
    selection.setBaseAndExtent(otherText, 1, otherText, 1);
    assert.equal(captureSelection(root, (node) => (node.getAttribute && node.getAttribute('id')), true), null,
      'selection outside update root is not snapshotted');
  }

  console.log('CONTRACTS_DETAIL scenarios=' + scenarioCount);
}
