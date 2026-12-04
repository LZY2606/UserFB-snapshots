'use strict';

var ELEMENT_NODE = 1;
var TEXT_NODE = 3;
var DOCUMENT_NODE = 9;
var DOCUMENT_FRAGMENT_NODE = 11;

function isElementNode(node) {
  return !!node && node.nodeType === ELEMENT_NODE;
}

function isTextNode(node) {
  return !!node && node.nodeType === TEXT_NODE;
}

function isContainerNode(node) {
  return !!node && (node.nodeType === DOCUMENT_NODE || node.nodeType === DOCUMENT_FRAGMENT_NODE);
}

function isHighSurrogate(code) {
  return code >= 0xD800 && code <= 0xDBFF;
}

function isLowSurrogate(code) {
  return code >= 0xDC00 && code <= 0xDFFF;
}

/**
 * A subtree explicitly marked as "contenteditable=false" is invisible to the
 * text model. Selection endpoints inside one of those subtrees are not
 * restored at all (the browser is left alone for that update).
 */
function hasContentEditableFalse(el) {
  if (!isElementNode(el) || typeof el.getAttribute !== 'function') {
    return false;
  }

  var value = el.getAttribute('contenteditable');
  return value != null && String(value).toLowerCase() === 'false';
}

function isBrNode(node) {
  return isElementNode(node) && String(node.nodeName).toUpperCase() === 'BR';
}

/**
 * Number of UTF-16 code units contributed by a node to the logical text of
 * its enclosing keyed block. BR contributes exactly one newline and
 * contenteditable=false subtrees contribute nothing.
 */
function textLengthOf(node) {
  if (isTextNode(node)) {
    return node.nodeValue ? node.nodeValue.length : 0;
  }

  if (!isElementNode(node)) {
    return 0;
  }

  if (hasContentEditableFalse(node)) {
    return 0;
  }

  if (isBrNode(node)) {
    return 1;
  }

  var length = 0;
  var child = node.firstChild;
  while (child) {
    length += textLengthOf(child);
    child = child.nextSibling;
  }

  return length;
}

/**
 * Builds the logical text of a block and the mapping from logical offsets
 * back to the Text nodes that produced them.
 */
function collectBlockInfo(block) {
  var text = '';
  var segments = [];

  function appendText(node) {
    var value = node.nodeValue || '';
    segments.push({
      node: node,
      start: text.length,
      end: text.length + value.length
    });
    text += value;
  }

  function walk(node) {
    var child = node.firstChild;
    while (child) {
      if (isTextNode(child)) {
        appendText(child);
      } else if (isElementNode(child)) {
        if (!hasContentEditableFalse(child)) {
          if (isBrNode(child)) {
            text += '\n';
          } else {
            walk(child);
          }
        }
      }
      child = child.nextSibling;
    }
  }

  if (isTextNode(block)) {
    appendText(block);
  } else if (block && (isElementNode(block) || isContainerNode(block))) {
    walk(block);
  }

  return {
    block: block,
    text: text,
    segments: segments
  };
}

/**
 * Converts a DOM point (node + child/text offset) inside a block into a
 * UTF-16 offset in that block's logical text.
 */
function offsetAtPoint(block, pointNode, pointOffset) {
  var found = null;
  var accumulated = 0;

  function walk(node) {
    if (found !== null) {
      return;
    }

    if (node === pointNode) {
      if (isTextNode(node)) {
        found = accumulated + Math.max(0, Math.min(pointOffset || 0, (node.nodeValue || '').length));
      } else {
        var before = 0;
        var index = 0;
        var child = node.firstChild;
        while (child && index < (pointOffset || 0)) {
          before += textLengthOf(child);
          child = child.nextSibling;
          index++;
        }
        found = accumulated + before;
      }
      return;
    }

    if (isTextNode(node)) {
      accumulated += node.nodeValue ? node.nodeValue.length : 0;
      return;
    }

    if (!isElementNode(node)) {
      return;
    }

    if (hasContentEditableFalse(node)) {
      return;
    }

    if (isBrNode(node)) {
      accumulated += 1;
      return;
    }

    var curChild = node.firstChild;
    while (curChild) {
      walk(curChild);
      if (found !== null) {
        return;
      }
      curChild = curChild.nextSibling;
    }
  }

  walk(block);
  return found;
}

function isNodeInside(root, node) {
  if (!root || !node) {
    return false;
  }

  if (root === node) {
    return true;
  }

  if (typeof root.contains === 'function') {
    return root.contains(node);
  }

  return false;
}

function isInExcludedSubtree(node) {
  var current = node;
  while (current) {
    if (hasContentEditableFalse(current)) {
      return true;
    }
    current = current.parentNode;
  }
  return false;
}

function getSelectionFor(doc) {
  if (doc && typeof doc.getSelection === 'function') {
    try {
      return doc.getSelection();
    } catch (e) {
      // fall through to the window lookup
    }
  }

  var view = doc && doc.defaultView;
  if (view && typeof view.getSelection === 'function') {
    try {
      return view.getSelection();
    } catch (e2) {
      // fall through
    }
  }

  if (typeof window !== 'undefined' && window.getSelection) {
    return window.getSelection();
  }

  return null;
}

function keyedAncestors(endpointElement, root, getNodeKey) {
  var ancestors = [];
  var current = endpointElement;

  while (current) {
    if (isElementNode(current)) {
      var key = getNodeKey(current);
      if (key) {
        ancestors.push(current);
      }
    }

    if (current === root) {
      break;
    }

    current = current.parentNode;
  }

  return ancestors;
}

function captureEndpoint(root, node, pointOffset, affinity, getNodeKey) {
  if (!isNodeInside(root, node)) {
    return null;
  }

  // A text-node update root is its own keyless block.
  if (isTextNode(root)) {
    if (node !== root) {
      return null;
    }

    var rootInfo = collectBlockInfo(root);
    return {
      affinity: affinity,
      entries: [],
      keyless: {
        oldText: rootInfo.text,
        oldOffset: Math.max(0, Math.min(pointOffset || 0, rootInfo.text.length))
      },
      keyedCount: 0
    };
  }

  var endpointElement = isElementNode(node) ? node : node.parentNode;
  if (!endpointElement) {
    return null;
  }

  var ancestors = keyedAncestors(endpointElement, root, getNodeKey);
  var entries = [];
  var i;
  var oldOffset;
  var blocks = [];

  for (i = 0; i < ancestors.length; i++) {
    oldOffset = offsetAtPoint(ancestors[i], node, pointOffset);
    if (oldOffset !== null) {
      blocks.push({ block: ancestors[i], key: getNodeKey(ancestors[i]), oldOffset: oldOffset });
    }
  }

  var keyless = null;
  if (blocks.length === 0) {
    oldOffset = offsetAtPoint(root, node, pointOffset);
    if (oldOffset !== null) {
      keyless = { block: root, oldOffset: oldOffset };
    }
  }

  if (blocks.length === 0 && !keyless) {
    return null;
  }

  // The old logical text is collected only after the offsets are known so
  // the (potentially large) text model is built once per block.
  for (i = 0; i < blocks.length; i++) {
    entries.push({
      key: blocks[i].key,
      oldText: collectBlockInfo(blocks[i].block).text,
      oldOffset: blocks[i].oldOffset
    });
  }

  if (keyless) {
    keyless = {
      oldText: collectBlockInfo(keyless.block).text,
      oldOffset: keyless.oldOffset
    };
  }

  return {
    affinity: affinity,
    entries: entries,
    keyless: keyless,
    keyedCount: entries.length
  };
}

/**
 * Captures the current Selection before morphing. Returns null when no
 * selection exists, either endpoint is outside the update root, or either
 * endpoint sits inside a contenteditable=false subtree.
 */
export function captureSelection(fromNode, getNodeKey, options) {
  if (!options) {
    return null;
  }

  var doc = fromNode.ownerDocument || (fromNode.nodeType === DOCUMENT_NODE ? fromNode : null);
  var selection = getSelectionFor(doc);
  if (!selection || selection.rangeCount === 0) {
    return null;
  }

  var anchorNode = selection.anchorNode;
  var focusNode = selection.focusNode;
  if (!anchorNode || !focusNode) {
    return null;
  }

  // A selection that is (partly) outside the update root is left untouched.
  if (!isNodeInside(fromNode, anchorNode) || !isNodeInside(fromNode, focusNode)) {
    return null;
  }

  // If either endpoint is inside an excluded subtree, do not restore at all.
  if (isInExcludedSubtree(anchorNode) || isInExcludedSubtree(focusNode)) {
    return null;
  }

  var anchor = captureEndpoint(fromNode, anchorNode, selection.anchorOffset, options.anchorAffinity, getNodeKey);
  var focus = captureEndpoint(fromNode, focusNode, selection.focusOffset, options.focusAffinity, getNodeKey);

  if (!anchor || !focus) {
    return null;
  }

  return {
    doc: doc,
    fromNode: fromNode,
    anchor: anchor,
    focus: focus
  };
}

function commonPrefixLength(a, b) {
  var limit = Math.min(a.length, b.length);
  var i = 0;

  while (i < limit && a.charCodeAt(i) === b.charCodeAt(i)) {
    i++;
  }

  // Never leave the shared boundary in the middle of a surrogate pair.
  while (i > 0) {
    var cutsA = isLowSurrogate(a.charCodeAt(i)) && isHighSurrogate(a.charCodeAt(i - 1));
    var cutsB = isLowSurrogate(b.charCodeAt(i)) && isHighSurrogate(b.charCodeAt(i - 1));
    if (!cutsA && !cutsB) {
      break;
    }
    i--;
  }

  return i;
}

function commonSuffixLength(a, b, maxLength) {
  var limit = Math.min(maxLength, a.length, b.length);
  var suffix = 0;

  while (suffix < limit && a.charCodeAt(a.length - 1 - suffix) === b.charCodeAt(b.length - 1 - suffix)) {
    suffix++;
  }

  // The start of the shared suffix must not split a surrogate pair either.
  while (suffix > 0) {
    var cutsA = isLowSurrogate(a.charCodeAt(a.length - suffix)) && isHighSurrogate(a.charCodeAt(a.length - suffix - 1));
    var cutsB = isLowSurrogate(b.charCodeAt(b.length - suffix)) && isHighSurrogate(b.charCodeAt(b.length - suffix - 1));
    if (!cutsA && !cutsB) {
      break;
    }
    suffix--;
  }

  return suffix;
}

function avoidSurrogateSplit(text, offset, affinity) {
  if (offset <= 0) {
    return 0;
  }
  if (offset >= text.length) {
    return text.length;
  }

  if (isHighSurrogate(text.charCodeAt(offset - 1)) && isLowSurrogate(text.charCodeAt(offset))) {
    return affinity === 'backward' ? offset - 1 : offset + 1;
  }

  return offset;
}

/**
 * Maps an offset in the old logical block text to the corresponding offset
 * in the new logical text. Unchanged prefix/suffix text keeps its position;
 * an endpoint inside the changed region snaps to the new region's edge
 * according to the endpoint's affinity (forward => after the replacement,
 * backward => before it).
 */
function mapTextOffset(oldText, newText, offset, affinity) {
  var oldLength = oldText.length;
  var newLength = newText.length;

  offset = typeof offset === 'number' ? offset : 0;
  if (offset < 0) {
    offset = 0;
  } else if (offset > oldLength) {
    offset = oldLength;
  }

  var prefix = commonPrefixLength(oldText, newText);
  var suffix = commonSuffixLength(oldText, newText, Math.min(oldLength, newLength) - prefix);

  var oldChangedStart = prefix;
  var oldChangedEnd = oldLength - suffix;
  var newChangedStart = prefix;
  var newChangedEnd = newLength - suffix;

  var mapped;

  if (offset < oldChangedStart) {
    // Strictly inside the unchanged prefix.
    mapped = offset;
  } else if (offset > oldChangedEnd) {
    // Strictly inside the unchanged suffix: keep the distance to the end.
    mapped = newLength - (oldLength - offset);
  } else if (oldChangedStart === oldChangedEnd) {
    // Pure insertion: a caret at the insertion point follows the inserted
    // text for `forward` and stays before it for `backward`.
    mapped = affinity === 'backward' ? newChangedStart : newChangedEnd;
  } else {
    // Inside (or exactly at the edge of) the replaced region.
    mapped = affinity === 'backward' ? newChangedStart : newChangedEnd;
  }

  if (mapped < 0) {
    mapped = 0;
  } else if (mapped > newLength) {
    mapped = newLength;
  }

  return avoidSurrogateSplit(newText, mapped, affinity);
}

function resolvePoint(info, offset, affinity) {
  var text = info.text;
  var segments = info.segments;

  if (offset < 0) {
    offset = 0;
  } else if (offset > text.length) {
    offset = text.length;
  }

  offset = avoidSurrogateSplit(text, offset, affinity);

  for (var i = 0; i < segments.length; i++) {
    var segment = segments[i];
    if (offset >= segment.start && offset <= segment.end) {
      return {
        node: segment.node,
        offset: offset - segment.start
      };
    }
  }

  // Positions in the structural gaps (e.g. before a leading BR or after a
  // trailing BR) have no Text node to attach to. Keep the point in the
  // block instead of guessing at a parent outside it.
  if (segments.length === 0) {
    return {
      node: info.block,
      offset: 0
    };
  }

  if (offset < segments[0].start) {
    return {
      node: info.block,
      offset: 0
    };
  }

  var last = segments[segments.length - 1];
  return {
    node: last.node,
    offset: (last.node.nodeValue || '').length
  };
}

function findKeyedElement(root, key, getNodeKey) {
  if (!root) {
    return null;
  }

  if (isElementNode(root) && getNodeKey(root) === key) {
    return root;
  }

  var child = root.firstChild;
  while (child) {
    if (isElementNode(child)) {
      var match = findKeyedElement(child, key, getNodeKey);
      if (match) {
        return match;
      }
    }
    child = child.nextSibling;
  }

  return null;
}

function rootStartPoint(root) {
  if (!root) {
    return null;
  }

  if (isTextNode(root)) {
    return {
      node: root,
      offset: 0
    };
  }

  // Document / fragment roots cannot host a range offset in every browser,
  // so descend to the first text node inside the returned root when there is
  // one; otherwise use the root's child position 0.
  if (isContainerNode(root)) {
    var firstText = findFirstTextNode(root);
    if (firstText) {
      return {
        node: firstText,
        offset: 0
      };
    }
  }

  return {
    node: root,
    offset: 0
  };
}

function findFirstTextNode(node) {
  var child = node.firstChild;
  while (child) {
    if (isTextNode(child)) {
      return child;
    }
    if (isElementNode(child) || isContainerNode(child)) {
      var nested = findFirstTextNode(child);
      if (nested) {
        return nested;
      }
    }
    child = child.nextSibling;
  }
  return null;
}

function resolveEndpoint(endpoint, resultRoot, getNodeKey) {
  var blockEl = null;
  var entry = null;
  var i;

  // Walk the recorded keyed ancestors from nearest to furthest, using the
  // first one that still exists in the actually-updated DOM.
  for (i = 0; i < endpoint.entries.length; i++) {
    blockEl = findKeyedElement(resultRoot, endpoint.entries[i].key, getNodeKey);
    if (blockEl) {
      entry = endpoint.entries[i];
      break;
    }
  }

  if (!blockEl) {
    // With no keyed block to fall back to, the nearest keyless root block is
    // still usable. If the endpoint originally had keyed ancestors and all
    // of them disappeared, collapse to the beginning of the returned root.
    if (endpoint.keyedCount === 0 && endpoint.keyless) {
      blockEl = resultRoot;
      entry = endpoint.keyless;
    } else {
      return rootStartPoint(resultRoot);
    }
  }

  if (!blockEl || !entry) {
    return rootStartPoint(resultRoot);
  }

  var info = collectBlockInfo(blockEl);
  var mapped = mapTextOffset(entry.oldText, info.text, entry.oldOffset, endpoint.affinity);
  return resolvePoint(info, mapped, endpoint.affinity);
}

/**
 * Restores anchor and focus independently against the DOM that morphdom
 * actually produced. `resultRoot` is the returned morphed node, not the
 * target tree that was requested.
 */
export function restoreSelection(snapshot, resultRoot, getNodeKey) {
  if (!snapshot || !resultRoot) {
    return;
  }

  var doc = resultRoot.ownerDocument ||
    (resultRoot.nodeType === DOCUMENT_NODE ? resultRoot : null) ||
    (resultRoot.nodeType === DOCUMENT_FRAGMENT_NODE && resultRoot.ownerDocument) ||
    snapshot.doc;
  var selection = getSelectionFor(doc);
  if (!selection) {
    return;
  }

  var anchorPoint = resolveEndpoint(snapshot.anchor, resultRoot, getNodeKey);
  var focusPoint = resolveEndpoint(snapshot.focus, resultRoot, getNodeKey);

  if (!anchorPoint || !focusPoint) {
    return;
  }

  try {
    if (typeof selection.setBaseAndExtent === 'function') {
      // setBaseAndExtent keeps anchor/focus roles (and therefore backwards
      // selections) instead of collapsing to a sorted Range.
      selection.setBaseAndExtent(
        anchorPoint.node,
        anchorPoint.offset,
        focusPoint.node,
        focusPoint.offset
      );
    } else {
      selection.collapse(anchorPoint.node, anchorPoint.offset);
      if (typeof selection.extend === 'function') {
        selection.extend(focusPoint.node, focusPoint.offset);
      }
    }
  } catch (e) {
    // Very old browsers may reject a cross-root extend. A sorted Range is
    // only used as a last resort there.
    try {
      var range = doc.createRange();
      range.setStart(anchorPoint.node, anchorPoint.offset);
      range.setEnd(focusPoint.node, focusPoint.offset);
      selection.removeAllRanges();
      selection.addRange(range);
    } catch (e2) {
      // Leave the browser's own selection alone.
    }
  }
}

/**
 * Normalizes the `preserveSelection` option. `true` and an empty object use
 * forward affinity for both endpoints.
 */
export function normalizePreserveSelection(value) {
  if (!value) {
    return null;
  }

  var config = value === true ? {} : value;

  return {
    anchorAffinity: config.anchorAffinity === 'backward' ? 'backward' : 'forward',
    focusAffinity: config.focusAffinity === 'backward' ? 'backward' : 'forward'
  };
}
