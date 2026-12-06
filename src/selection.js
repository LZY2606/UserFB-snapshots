'use strict';

/**
 * Optional selection preservation for morphdom.
 *
 * The feature is opt-in via `options.preserveSelection` (truthy, or an object
 * with `anchorAffinity` / `focusAffinity` of `"forward"` (default) or
 * `"backward"`).
 *
 * Capture happens before any DOM mutation. Every Selection endpoint
 * (anchor and focus are tracked independently so reversed / cross-block
 * selections keep their roles) is described as a chain of keyed elements that
 * contain it, nearest first. For each chain entry we store the UTF-16 offset of
 * the endpoint inside that element's concatenated text:
 *
 *   - text nodes contribute their `nodeValue` (JS strings are UTF-16);
 *   - `<br>` contributes exactly one `"\n"`;
 *   - subtrees rooted at `contenteditable="false"` contribute nothing.
 *
 * Restore runs against the ACTUAL DOM produced by morphdom (the returned root),
 * so `childrenOnly`, `onBeforeElUpdated` skips/replacements, root swaps and
 * keyed cross-parent moves are all handled by relocating recorded keys with a
 * fresh tree walk. Offsets are mapped through a common-prefix/suffix diff;
 * endpoints inside a replaced span snap to the new span's edge according to the
 * endpoint affinity, and mapped offsets are never left in the middle of a
 * surrogate pair. If a recorded keyed block is gone we try the next surviving
 * keyed ancestor; if every recorded key is gone we collapse to the start of
 * the returned root.
 */

var ELEMENT_NODE = 1;
var TEXT_NODE = 3;

function isHighSurrogate(code) {
  return code >= 0xD800 && code <= 0xDBFF;
}

function isLowSurrogate(code) {
  return code >= 0xDC00 && code <= 0xDFFF;
}

/**
 * True for an element that explicitly opts out of editing via
 * `contenteditable="false"`. Only the attribute is consulted (the reflected
 * property mirrors it in browsers).
 */
export function isContentEditableFalse(el) {
  if (!el || el.nodeType !== ELEMENT_NODE || typeof el.getAttribute !== 'function') {
    return false;
  }
  var value = el.getAttribute('contenteditable');
  return value != null && String(value).trim().toLowerCase() === 'false';
}

function childIndexOf(parent, child) {
  var kids = parent && parent.childNodes;
  if (!kids) {
    return 0;
  }
  for (var i = 0; i < kids.length; i++) {
    if (kids[i] === child) {
      return i;
    }
  }
  return kids.length;
}

/**
 * Walk `block` in document order and build the concatenated block text plus
 * the atom table used to convert UTF-16 offsets back to DOM points.
 *
 * `units` is ordered and contains:
 *   { type: 'text', node: Text, start: number, end: number }
 *   { type: 'br',   node: BR,   pos: number }   // the '\n' sits at `pos`
 *
 * `boundaries` maps every traversed element to an array where
 * `boundaries.get(el)[i]` is the block offset immediately before
 * `el.childNodes[i]` and the final entry is the offset after the last child.
 */
export function collectBlock(block) {
  var chunks = [];
  var units = [];
  var boundaries = new Map();
  var pos = 0;

  function walkElement(el) {
    var kids = el.childNodes;
    var marks = boundaries.get(el);
    if (!marks) {
      marks = new Array(kids.length + 1);
      boundaries.set(el, marks);
    }

    for (var i = 0; i < kids.length; i++) {
      marks[i] = pos;
      var child = kids[i];
      var nodeType = child.nodeType;

      if (nodeType === TEXT_NODE) {
        var start = pos;
        var value = child.nodeValue == null ? '' : String(child.nodeValue);
        units.push({ type: 'text', node: child, start: start, end: start + value.length });
        chunks.push(value);
        pos += value.length;
      } else if (nodeType === ELEMENT_NODE) {
        var nodeName = String(child.nodeName || '').toUpperCase();
        if (nodeName === 'BR') {
          units.push({ type: 'br', node: child, pos: pos });
          chunks.push('\n');
          pos += 1;
        } else if (child !== block && isContentEditableFalse(child)) {
          // Excluded subtree: its text participates nowhere and we do not
          // descend into it.
        } else {
          walkElement(child);
        }
      }
    }

    marks[kids.length] = pos;
  }

  if (block && block.nodeType === ELEMENT_NODE) {
    walkElement(block);
  }

  return { text: chunks.join(''), units: units, boundaries: boundaries };
}

/**
 * Convert a Selection/Rangy-style point (`container`, `offset`) to a UTF-16
 * offset inside a collected block. Returns null when the point is not part of
 * the collected text (e.g. it lives inside an excluded subtree).
 */
export function pointToBlockOffset(collected, container, offset) {
  if (!container) {
    return null;
  }

  if (container.nodeType === TEXT_NODE) {
    var local = Number(offset) || 0;
    for (var i = 0; i < collected.units.length; i++) {
      var unit = collected.units[i];
      if (unit.type === 'text' && unit.node === container) {
        var length = unit.end - unit.start;
        if (local < 0) {
          local = 0;
        } else if (local > length) {
          local = length;
        }
        return unit.start + local;
      }
    }
    return null;
  }

  if (container.nodeType === ELEMENT_NODE) {
    var marks = collected.boundaries.get(container);
    if (marks) {
      var index = Number(offset) || 0;
      if (index < 0) {
        index = 0;
      } else if (index > marks.length - 1) {
        index = marks.length - 1;
      }
      return marks[index];
    }
  }

  return null;
}

/**
 * True when `pos` is a caret position splitting a UTF-16 surrogate pair that
 * occupies `text[pos - 1]` (high) and `text[pos]` (low).
 */
export function isMidSurrogatePosition(text, pos) {
  return pos > 0 && pos < text.length &&
    isHighSurrogate(text.charCodeAt(pos - 1)) &&
    isLowSurrogate(text.charCodeAt(pos));
}

/**
 * Move a mapped offset off a surrogate-pair boundary. The nudge follows the
 * requested affinity direction so the snapped edge stays on its intended side.
 */
function safeBoundaryOffset(text, pos, affinity) {
  if (!isMidSurrogatePosition(text, pos)) {
    return pos;
  }
  return affinity === 'backward' ? pos - 1 : pos + 1;
}

export function normalizeAffinity(value) {
  return value === 'backward' ? 'backward' : 'forward';
}

/**
 * Map a UTF-16 offset from the old block text onto the new block text using
 * the common prefix / common suffix. Offsets in the unchanged prefix/suffix are
 * translated directly; offsets strictly inside the replaced span are attracted
 * to the new replacement span's start edge (`forward`, default) or end edge
 * (`backward`). The result is guaranteed not to split a surrogate pair.
 */
export function mapOffsetThroughText(oldText, newText, offset, affinity) {
  oldText = oldText == null ? '' : String(oldText);
  newText = newText == null ? '' : String(newText);
  affinity = normalizeAffinity(affinity);

  var oldLength = oldText.length;
  var newLength = newText.length;
  if (!isFinite(offset)) {
    offset = 0;
  }
  offset = Math.max(0, Math.min(offset, oldLength));

  var prefix = 0;
  var commonLimit = Math.min(oldLength, newLength);
  while (prefix < commonLimit &&
         oldText.charCodeAt(prefix) === newText.charCodeAt(prefix)) {
    prefix++;
  }

  var suffix = 0;
  while (suffix < oldLength - prefix &&
         suffix < newLength - prefix &&
         oldText.charCodeAt(oldLength - 1 - suffix) ===
           newText.charCodeAt(newLength - 1 - suffix)) {
    suffix++;
  }

  var oldReplaceStart = prefix;
  var oldReplaceEnd = oldLength - suffix;
  var newReplaceStart = prefix;
  var newReplaceEnd = newLength - suffix;

  var mapped;
  if (offset <= oldReplaceStart) {
    // Inside (or at the end of) the unchanged common prefix.
    mapped = offset;
  } else if (offset >= oldReplaceEnd) {
    // Inside (or at the start of) the unchanged common suffix.
    mapped = newReplaceEnd + (offset - oldReplaceEnd);
  } else {
    // Strictly inside the old replaced span: snap to the chosen new edge.
    mapped = affinity === 'backward' ? newReplaceEnd : newReplaceStart;
  }

  mapped = Math.max(0, Math.min(mapped, newLength));
  return safeBoundaryOffset(newText, mapped, affinity);
}

/**
 * Convert a block-relative UTF-16 offset in `collected` (built from the live
 * block) back to a concrete DOM point `{ node, offset }`. Text nodes are
 * preferred so the restored Selection lands on a real text position; `<br>`
 * newlines resolve to element-child boundaries.
 */
export function resolveBlockPoint(block, collected, offset) {
  var textLength = collected.text.length;
  offset = Number(offset) || 0;
  if (offset < 0) {
    offset = 0;
  } else if (offset > textLength) {
    offset = textLength;
  }

  var units = collected.units;

  // Prefer a text unit covering the offset (endpoints are inclusive so the
  // boundary next to a <br> is reported as the adjacent text position).
  for (var i = 0; i < units.length; i++) {
    var unit = units[i];
    if (unit.type === 'text' && offset >= unit.start && offset <= unit.end) {
      return { node: unit.node, offset: offset - unit.start };
    }
  }

  // Offset refers to a '\n' atom from a <br> (or an adjacent boundary).
  for (var j = 0; j < units.length; j++) {
    var brUnit = units[j];
    if (brUnit.type !== 'br') {
      continue;
    }
    var brParent = brUnit.node.parentNode || block;
    var brIndex = childIndexOf(brParent, brUnit.node);
    if (offset === brUnit.pos) {
      return { node: brParent, offset: brIndex };
    }
    if (offset === brUnit.pos + 1) {
      return { node: brParent, offset: brIndex + 1 };
    }
  }

  return { node: block, offset: 0 };
}

/**
 * Fresh key -> element index over the ACTUAL resulting tree (root included).
 * The first element carrying a key wins for duplicate keys.
 */
export function indexKeyedElements(root, getNodeKey) {
  var index = Object.create(null);
  if (!root || typeof getNodeKey !== 'function') {
    return index;
  }

  function visit(node) {
    if (node.nodeType === ELEMENT_NODE) {
      var key = getNodeKey(node);
      if (key !== undefined && key !== null && key !== '') {
        var stringKey = String(key);
        if (!Object.prototype.hasOwnProperty.call(index, stringKey)) {
          index[stringKey] = node;
        }
      }
    }
    var child = node.firstChild;
    while (child) {
      visit(child);
      child = child.nextSibling;
    }
  }

  visit(root);
  return index;
}

function endpointInsideExcludedSubtree(node, root) {
  var current = node.nodeType === ELEMENT_NODE ? node : node.parentNode;
  while (current) {
    if (current.nodeType === ELEMENT_NODE && isContentEditableFalse(current)) {
      return true;
    }
    if (current === root) {
      break;
    }
    current = current.parentNode;
  }
  return false;
}

function getSelectionFor(root) {
  var doc = (root && root.ownerDocument) ||
    (typeof document !== 'undefined' ? document : null);
  if (!doc || typeof doc.getSelection !== 'function') {
    return null;
  }
  return doc.getSelection();
}

function captureEndpoint(selection, role, root, getNodeKey, affinity) {
  var node = role === 'anchor' ? selection.anchorNode : selection.focusNode;
  var offset = role === 'anchor' ? selection.anchorOffset : selection.focusOffset;

  if (!node) {
    return null;
  }
  if (typeof root.contains === 'function' && !root.contains(node)) {
    // Selection belongs to another part of the document: leave it completely alone.
    return null;
  }
  if (endpointInsideExcludedSubtree(node, root)) {
    // Either endpoint inside a contenteditable=false subtree: do not restore.
    return null;
  }

  var candidates = [];
  var element = node.nodeType === ELEMENT_NODE ? node : node.parentNode;

  while (element) {
    if (element.nodeType === ELEMENT_NODE) {
      var key = getNodeKey(element);
      if (key !== undefined && key !== null && key !== '') {
        var collected = collectBlock(element);
        var blockOffset = pointToBlockOffset(collected, node, offset);
        if (blockOffset === null) {
          return null;
        }
        candidates.push({ key: String(key), oldText: collected.text, offset: blockOffset });
      }
    }
    if (element === root) {
      break;
    }
    element = element.parentNode;
  }

  if (candidates.length === 0) {
    // No keyed block to anchor the record to; the mode is key-driven.
    return null;
  }

  return { affinity: affinity, candidates: candidates };
}

/**
 * Snapshot the current Selection before morphing. Returns null when preservation
 * should not run (no selection, selection outside the root, an endpoint in an
 * excluded subtree, or no keyed block in the endpoint's ancestor chain).
 */
export function captureSelection(root, getNodeKey, preserveOption) {
  if (!root || typeof getNodeKey !== 'function') {
    return null;
  }
  var options = preserveOption && typeof preserveOption === 'object' ? preserveOption : {};
  var anchorAffinity = normalizeAffinity(options.anchorAffinity);
  var focusAffinity = normalizeAffinity(options.focusAffinity);

  var selection = getSelectionFor(root);
  if (!selection) {
    return null;
  }

  var anchor = captureEndpoint(selection, 'anchor', root, getNodeKey, anchorAffinity);
  var focus = captureEndpoint(selection, 'focus', root, getNodeKey, focusAffinity);
  if (!anchor || !focus) {
    return null;
  }

  return { anchor: anchor, focus: focus };
}

function resolveEndpoint(record, keyIndex, root) {
  var candidates = record.candidates || [];
  for (var i = 0; i < candidates.length; i++) {
    var candidate = candidates[i];
    var block = keyIndex[candidate.key];
    if (!block) {
      // This recorded keyed block (or keyed ancestor) no longer exists in the
      // actual product: retreat to the next recorded keyed ancestor.
      continue;
    }

    var collected = collectBlock(block);
    var mapped = mapOffsetThroughText(
      candidate.oldText,
      collected.text,
      candidate.offset,
      record.affinity
    );
    var point = resolveBlockPoint(block, collected, mapped);
    if (point && point.node) {
      return point;
    }
  }

  // Every recorded keyed ancestor vanished: collapse at the root's start.
  return { node: root, offset: 0 };
}

function compareDomPoints(a, b) {
  if (a.node === b.node) {
    return a.offset - b.offset;
  }
  if (typeof a.node.compareDocumentPosition === 'function' &&
      typeof b.node.compareDocumentPosition === 'function') {
    var position = a.node.compareDocumentPosition(b.node);
    if (position & Node.DOCUMENT_POSITION_FOLLOWING) {
      return -1; // a precedes b
    }
    if (position & Node.DOCUMENT_POSITION_PRECEDING) {
      return 1;
    }
  }
  return 0;
}

function applySelection(selection, anchorPoint, focusPoint, root) {
  // setBaseAndExtent keeps the anchor (base) and focus (extent) roles exactly,
  // including reversed selections.
  if (typeof selection.setBaseAndExtent === 'function') {
    try {
      selection.setBaseAndExtent(
        anchorPoint.node, anchorPoint.offset,
        focusPoint.node, focusPoint.offset
      );
      return;
    } catch (error) {
      // Fall through to a Range-based restore below.
    }
  }

  try {
    var doc = (root && root.ownerDocument) ||
      (typeof document !== 'undefined' ? document : null);
    var range = doc && typeof doc.createRange === 'function' ? doc.createRange() : null;
    if (range) {
      var first = compareDomPoints(anchorPoint, focusPoint) <= 0 ? anchorPoint : focusPoint;
      var second = first === anchorPoint ? focusPoint : anchorPoint;
      range.setStart(first.node, first.offset);
      range.setEnd(second.node, second.offset);
      if (typeof selection.removeAllRanges === 'function') {
        selection.removeAllRanges();
      }
      selection.addRange(range);
      return;
    }
  } catch (error) {
    // Last resort: collapse at the root.
  }

  try {
    if (typeof selection.collapse === 'function') {
      selection.collapse(root, 0);
    }
  } catch (ignore) {
    // Nothing more we can do.
  }
}

/**
 * Restore a captured selection against the actual morphed root. Returns true
 * when a restore was attempted.
 */
export function restoreSelection(snapshot, root, getNodeKey) {
  if (!snapshot || !root || typeof getNodeKey !== 'function') {
    return false;
  }
  var selection = getSelectionFor(root);
  if (!selection) {
    return false;
  }

  var keyIndex = indexKeyedElements(root, getNodeKey);
  var anchorPoint = resolveEndpoint(snapshot.anchor, keyIndex, root);
  var focusPoint = resolveEndpoint(snapshot.focus, keyIndex, root);
  applySelection(selection, anchorPoint, focusPoint, root);
  return true;
}
