var morphdom = (() => {
  var __defProp = Object.defineProperty;
  var __getOwnPropDesc = Object.getOwnPropertyDescriptor;
  var __getOwnPropNames = Object.getOwnPropertyNames;
  var __hasOwnProp = Object.prototype.hasOwnProperty;
  var __export = (target, all) => {
    for (var name in all)
      __defProp(target, name, { get: all[name], enumerable: true });
  };
  var __copyProps = (to, from, except, desc) => {
    if (from && typeof from === "object" || typeof from === "function") {
      for (let key of __getOwnPropNames(from))
        if (!__hasOwnProp.call(to, key) && key !== except)
          __defProp(to, key, { get: () => from[key], enumerable: !(desc = __getOwnPropDesc(from, key)) || desc.enumerable });
    }
    return to;
  };
  var __toCommonJS = (mod) => __copyProps(__defProp({}, "__esModule", { value: true }), mod);

  // src/index.js
  var index_exports = {};
  __export(index_exports, {
    captureSelection: () => captureSelection,
    collectBlock: () => collectBlock,
    default: () => index_default,
    indexKeyedElements: () => indexKeyedElements,
    mapOffsetThroughText: () => mapOffsetThroughText,
    pointToBlockOffset: () => pointToBlockOffset,
    resolveBlockPoint: () => resolveBlockPoint,
    restoreSelection: () => restoreSelection
  });

  // src/morphAttrs.js
  var DOCUMENT_FRAGMENT_NODE = 11;
  function morphAttrs(fromNode, toNode) {
    var toNodeAttrs = toNode.attributes;
    var attr;
    var attrName;
    var attrNamespaceURI;
    var attrValue;
    var fromValue;
    if (toNode.nodeType === DOCUMENT_FRAGMENT_NODE || fromNode.nodeType === DOCUMENT_FRAGMENT_NODE) {
      return;
    }
    for (var i = toNodeAttrs.length - 1; i >= 0; i--) {
      attr = toNodeAttrs[i];
      attrName = attr.name;
      attrNamespaceURI = attr.namespaceURI;
      attrValue = attr.value;
      if (attrNamespaceURI) {
        attrName = attr.localName || attrName;
        fromValue = fromNode.getAttributeNS(attrNamespaceURI, attrName);
        if (fromValue !== attrValue) {
          if (attr.prefix === "xmlns") {
            attrName = attr.name;
          }
          fromNode.setAttributeNS(attrNamespaceURI, attrName, attrValue);
        }
      } else {
        fromValue = fromNode.getAttribute(attrName);
        if (fromValue !== attrValue) {
          fromNode.setAttribute(attrName, attrValue);
        }
      }
    }
    var fromNodeAttrs = fromNode.attributes;
    for (var d = fromNodeAttrs.length - 1; d >= 0; d--) {
      attr = fromNodeAttrs[d];
      attrName = attr.name;
      attrNamespaceURI = attr.namespaceURI;
      if (attrNamespaceURI) {
        attrName = attr.localName || attrName;
        if (!toNode.hasAttributeNS(attrNamespaceURI, attrName)) {
          fromNode.removeAttributeNS(attrNamespaceURI, attrName);
        }
      } else {
        if (!toNode.hasAttribute(attrName)) {
          fromNode.removeAttribute(attrName);
        }
      }
    }
  }

  // src/util.js
  var range;
  var NS_XHTML = "http://www.w3.org/1999/xhtml";
  var doc = typeof document === "undefined" ? void 0 : document;
  var HAS_TEMPLATE_SUPPORT = !!doc && "content" in doc.createElement("template");
  var HAS_RANGE_SUPPORT = !!doc && doc.createRange && "createContextualFragment" in doc.createRange();
  function createFragmentFromTemplate(str) {
    var template = doc.createElement("template");
    template.innerHTML = str;
    return template.content.childNodes[0];
  }
  function createFragmentFromRange(str) {
    if (!range) {
      range = doc.createRange();
      range.selectNode(doc.body);
    }
    var fragment = range.createContextualFragment(str);
    return fragment.childNodes[0];
  }
  function createFragmentFromWrap(str) {
    var fragment = doc.createElement("body");
    fragment.innerHTML = str;
    return fragment.childNodes[0];
  }
  function toElement(str) {
    str = str.trim();
    if (HAS_TEMPLATE_SUPPORT) {
      return createFragmentFromTemplate(str);
    } else if (HAS_RANGE_SUPPORT) {
      return createFragmentFromRange(str);
    }
    return createFragmentFromWrap(str);
  }
  function compareNodeNames(fromEl, toEl) {
    var fromNodeName = fromEl.nodeName;
    var toNodeName = toEl.nodeName;
    var fromCodeStart, toCodeStart;
    if (fromNodeName === toNodeName) {
      return true;
    }
    fromCodeStart = fromNodeName.charCodeAt(0);
    toCodeStart = toNodeName.charCodeAt(0);
    if (fromCodeStart <= 90 && toCodeStart >= 97) {
      return fromNodeName === toNodeName.toUpperCase();
    } else if (toCodeStart <= 90 && fromCodeStart >= 97) {
      return toNodeName === fromNodeName.toUpperCase();
    } else {
      return false;
    }
  }
  function createElementNS(name, namespaceURI) {
    return !namespaceURI || namespaceURI === NS_XHTML ? doc.createElement(name) : doc.createElementNS(namespaceURI, name);
  }
  function moveChildren(fromEl, toEl) {
    var curChild = fromEl.firstChild;
    while (curChild) {
      var nextChild = curChild.nextSibling;
      toEl.appendChild(curChild);
      curChild = nextChild;
    }
    return toEl;
  }

  // src/specialElHandlers.js
  function syncBooleanAttrProp(fromEl, toEl, name) {
    if (fromEl[name] !== toEl[name]) {
      fromEl[name] = toEl[name];
      if (fromEl[name]) {
        fromEl.setAttribute(name, "");
      } else {
        fromEl.removeAttribute(name);
      }
    }
  }
  var specialElHandlers_default = {
    OPTION: function(fromEl, toEl) {
      var parentNode = fromEl.parentNode;
      if (parentNode) {
        var parentName = parentNode.nodeName.toUpperCase();
        if (parentName === "OPTGROUP") {
          parentNode = parentNode.parentNode;
          parentName = parentNode && parentNode.nodeName.toUpperCase();
        }
        if (parentName === "SELECT" && !parentNode.hasAttribute("multiple")) {
          if (fromEl.hasAttribute("selected") && !toEl.selected) {
            fromEl.setAttribute("selected", "selected");
            fromEl.removeAttribute("selected");
          }
          parentNode.selectedIndex = -1;
        }
      }
      syncBooleanAttrProp(fromEl, toEl, "selected");
    },
    /**
     * The "value" attribute is special for the <input> element since it sets
     * the initial value. Changing the "value" attribute without changing the
     * "value" property will have no effect since it is only used to the set the
     * initial value.  Similar for the "checked" attribute, and "disabled".
     */
    INPUT: function(fromEl, toEl) {
      syncBooleanAttrProp(fromEl, toEl, "checked");
      syncBooleanAttrProp(fromEl, toEl, "disabled");
      if (fromEl.value !== toEl.value) {
        fromEl.value = toEl.value;
      }
      if (!toEl.hasAttribute("value")) {
        fromEl.removeAttribute("value");
      }
    },
    TEXTAREA: function(fromEl, toEl) {
      var newValue = toEl.value;
      if (fromEl.value !== newValue) {
        fromEl.value = newValue;
      }
      var firstChild = fromEl.firstChild;
      if (firstChild) {
        var oldValue = firstChild.nodeValue;
        if (oldValue == newValue || !newValue && oldValue == fromEl.placeholder) {
          return;
        }
        firstChild.nodeValue = newValue;
      }
    },
    SELECT: function(fromEl, toEl) {
      if (!toEl.hasAttribute("multiple")) {
        var selectedIndex = -1;
        var i = 0;
        var curChild = fromEl.firstChild;
        var optgroup;
        var nodeName;
        while (curChild) {
          nodeName = curChild.nodeName && curChild.nodeName.toUpperCase();
          if (nodeName === "OPTGROUP") {
            optgroup = curChild;
            curChild = optgroup.firstChild;
            if (!curChild) {
              curChild = optgroup.nextSibling;
              optgroup = null;
            }
          } else {
            if (nodeName === "OPTION") {
              if (curChild.hasAttribute("selected")) {
                selectedIndex = i;
                break;
              }
              i++;
            }
            curChild = curChild.nextSibling;
            if (!curChild && optgroup) {
              curChild = optgroup.nextSibling;
              optgroup = null;
            }
          }
        }
        fromEl.selectedIndex = selectedIndex;
      }
    }
  };

  // src/selection.js
  var ELEMENT_NODE = 1;
  var TEXT_NODE = 3;
  function isHighSurrogate(code) {
    return code >= 55296 && code <= 56319;
  }
  function isLowSurrogate(code) {
    return code >= 56320 && code <= 57343;
  }
  function isContentEditableFalse(el) {
    if (!el || el.nodeType !== ELEMENT_NODE || typeof el.getAttribute !== "function") {
      return false;
    }
    var value = el.getAttribute("contenteditable");
    return value != null && String(value).trim().toLowerCase() === "false";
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
  function collectBlock(block) {
    var chunks = [];
    var units = [];
    var boundaries = /* @__PURE__ */ new Map();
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
          var value = child.nodeValue == null ? "" : String(child.nodeValue);
          units.push({ type: "text", node: child, start, end: start + value.length });
          chunks.push(value);
          pos += value.length;
        } else if (nodeType === ELEMENT_NODE) {
          var nodeName = String(child.nodeName || "").toUpperCase();
          if (nodeName === "BR") {
            units.push({ type: "br", node: child, pos });
            chunks.push("\n");
            pos += 1;
          } else if (child !== block && isContentEditableFalse(child)) {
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
    return { text: chunks.join(""), units, boundaries };
  }
  function pointToBlockOffset(collected, container, offset) {
    if (!container) {
      return null;
    }
    if (container.nodeType === TEXT_NODE) {
      var local = Number(offset) || 0;
      for (var i = 0; i < collected.units.length; i++) {
        var unit = collected.units[i];
        if (unit.type === "text" && unit.node === container) {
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
  function isMidSurrogatePosition(text, pos) {
    return pos > 0 && pos < text.length && isHighSurrogate(text.charCodeAt(pos - 1)) && isLowSurrogate(text.charCodeAt(pos));
  }
  function safeBoundaryOffset(text, pos, affinity) {
    if (!isMidSurrogatePosition(text, pos)) {
      return pos;
    }
    return affinity === "backward" ? pos - 1 : pos + 1;
  }
  function normalizeAffinity(value) {
    return value === "backward" ? "backward" : "forward";
  }
  function mapOffsetThroughText(oldText, newText, offset, affinity) {
    oldText = oldText == null ? "" : String(oldText);
    newText = newText == null ? "" : String(newText);
    affinity = normalizeAffinity(affinity);
    var oldLength = oldText.length;
    var newLength = newText.length;
    if (!isFinite(offset)) {
      offset = 0;
    }
    offset = Math.max(0, Math.min(offset, oldLength));
    var prefix = 0;
    var commonLimit = Math.min(oldLength, newLength);
    while (prefix < commonLimit && oldText.charCodeAt(prefix) === newText.charCodeAt(prefix)) {
      prefix++;
    }
    var suffix = 0;
    while (suffix < oldLength - prefix && suffix < newLength - prefix && oldText.charCodeAt(oldLength - 1 - suffix) === newText.charCodeAt(newLength - 1 - suffix)) {
      suffix++;
    }
    var oldReplaceStart = prefix;
    var oldReplaceEnd = oldLength - suffix;
    var newReplaceStart = prefix;
    var newReplaceEnd = newLength - suffix;
    var mapped;
    if (offset <= oldReplaceStart) {
      mapped = offset;
    } else if (offset >= oldReplaceEnd) {
      mapped = newReplaceEnd + (offset - oldReplaceEnd);
    } else {
      mapped = affinity === "backward" ? newReplaceEnd : newReplaceStart;
    }
    mapped = Math.max(0, Math.min(mapped, newLength));
    return safeBoundaryOffset(newText, mapped, affinity);
  }
  function resolveBlockPoint(block, collected, offset) {
    var textLength = collected.text.length;
    offset = Number(offset) || 0;
    if (offset < 0) {
      offset = 0;
    } else if (offset > textLength) {
      offset = textLength;
    }
    var units = collected.units;
    for (var i = 0; i < units.length; i++) {
      var unit = units[i];
      if (unit.type === "text" && offset >= unit.start && offset <= unit.end) {
        return { node: unit.node, offset: offset - unit.start };
      }
    }
    for (var j = 0; j < units.length; j++) {
      var brUnit = units[j];
      if (brUnit.type !== "br") {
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
  function indexKeyedElements(root, getNodeKey) {
    var index = /* @__PURE__ */ Object.create(null);
    if (!root || typeof getNodeKey !== "function") {
      return index;
    }
    function visit(node) {
      if (node.nodeType === ELEMENT_NODE) {
        var key = getNodeKey(node);
        if (key !== void 0 && key !== null && key !== "") {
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
    var doc2 = root && root.ownerDocument || (typeof document !== "undefined" ? document : null);
    if (!doc2 || typeof doc2.getSelection !== "function") {
      return null;
    }
    return doc2.getSelection();
  }
  function captureEndpoint(selection, role, root, getNodeKey, affinity) {
    var node = role === "anchor" ? selection.anchorNode : selection.focusNode;
    var offset = role === "anchor" ? selection.anchorOffset : selection.focusOffset;
    if (!node) {
      return null;
    }
    if (typeof root.contains === "function" && !root.contains(node)) {
      return null;
    }
    if (endpointInsideExcludedSubtree(node, root)) {
      return null;
    }
    var candidates = [];
    var element = node.nodeType === ELEMENT_NODE ? node : node.parentNode;
    while (element) {
      if (element.nodeType === ELEMENT_NODE) {
        var key = getNodeKey(element);
        if (key !== void 0 && key !== null && key !== "") {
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
      return null;
    }
    return { affinity, candidates };
  }
  function captureSelection(root, getNodeKey, preserveOption) {
    if (!root || typeof getNodeKey !== "function") {
      return null;
    }
    var options = preserveOption && typeof preserveOption === "object" ? preserveOption : {};
    var anchorAffinity = normalizeAffinity(options.anchorAffinity);
    var focusAffinity = normalizeAffinity(options.focusAffinity);
    var selection = getSelectionFor(root);
    if (!selection) {
      return null;
    }
    var anchor = captureEndpoint(selection, "anchor", root, getNodeKey, anchorAffinity);
    var focus = captureEndpoint(selection, "focus", root, getNodeKey, focusAffinity);
    if (!anchor || !focus) {
      return null;
    }
    return { anchor, focus };
  }
  function resolveEndpoint(record, keyIndex, root) {
    var candidates = record.candidates || [];
    for (var i = 0; i < candidates.length; i++) {
      var candidate = candidates[i];
      var block = keyIndex[candidate.key];
      if (!block) {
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
    return { node: root, offset: 0 };
  }
  function compareDomPoints(a, b) {
    if (a.node === b.node) {
      return a.offset - b.offset;
    }
    if (typeof a.node.compareDocumentPosition === "function" && typeof b.node.compareDocumentPosition === "function") {
      var position = a.node.compareDocumentPosition(b.node);
      if (position & Node.DOCUMENT_POSITION_FOLLOWING) {
        return -1;
      }
      if (position & Node.DOCUMENT_POSITION_PRECEDING) {
        return 1;
      }
    }
    return 0;
  }
  function applySelection(selection, anchorPoint, focusPoint, root) {
    if (typeof selection.setBaseAndExtent === "function") {
      try {
        selection.setBaseAndExtent(
          anchorPoint.node,
          anchorPoint.offset,
          focusPoint.node,
          focusPoint.offset
        );
        return;
      } catch (error) {
      }
    }
    try {
      var doc2 = root && root.ownerDocument || (typeof document !== "undefined" ? document : null);
      var range2 = doc2 && typeof doc2.createRange === "function" ? doc2.createRange() : null;
      if (range2) {
        var first = compareDomPoints(anchorPoint, focusPoint) <= 0 ? anchorPoint : focusPoint;
        var second = first === anchorPoint ? focusPoint : anchorPoint;
        range2.setStart(first.node, first.offset);
        range2.setEnd(second.node, second.offset);
        if (typeof selection.removeAllRanges === "function") {
          selection.removeAllRanges();
        }
        selection.addRange(range2);
        return;
      }
    } catch (error) {
    }
    try {
      if (typeof selection.collapse === "function") {
        selection.collapse(root, 0);
      }
    } catch (ignore) {
    }
  }
  function restoreSelection(snapshot, root, getNodeKey) {
    if (!snapshot || !root || typeof getNodeKey !== "function") {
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

  // src/morphdom.js
  var ELEMENT_NODE2 = 1;
  var DOCUMENT_FRAGMENT_NODE2 = 11;
  var TEXT_NODE2 = 3;
  var COMMENT_NODE = 8;
  function noop() {
  }
  function defaultGetNodeKey(node) {
    if (node) {
      return node.getAttribute && node.getAttribute("id") || node.id;
    }
  }
  function morphdomFactory(morphAttrs2) {
    return function morphdom2(fromNode, toNode, options) {
      if (!options) {
        options = {};
      }
      if (typeof toNode === "string") {
        if (fromNode.nodeName === "#document" || fromNode.nodeName === "HTML") {
          var toNodeHtml = toNode;
          toNode = doc.createElement("html");
          toNode.innerHTML = toNodeHtml;
        } else if (fromNode.nodeName === "BODY") {
          var toNodeBody = toNode;
          toNode = doc.createElement("html");
          toNode.innerHTML = toNodeBody;
          var bodyElement = toNode.querySelector("body");
          if (bodyElement) {
            toNode = bodyElement;
          }
        } else {
          toNode = toElement(toNode);
        }
      } else if (toNode.nodeType === DOCUMENT_FRAGMENT_NODE2) {
        toNode = toNode.firstElementChild;
      }
      var getNodeKey = options.getNodeKey || defaultGetNodeKey;
      var onBeforeNodeAdded = options.onBeforeNodeAdded || noop;
      var onNodeAdded = options.onNodeAdded || noop;
      var onBeforeElUpdated = options.onBeforeElUpdated || noop;
      var onElUpdated = options.onElUpdated || noop;
      var onBeforeNodeDiscarded = options.onBeforeNodeDiscarded || noop;
      var onNodeDiscarded = options.onNodeDiscarded || noop;
      var onBeforeElChildrenUpdated = options.onBeforeElChildrenUpdated || noop;
      var skipFromChildren = options.skipFromChildren || noop;
      var addChild = options.addChild || function(parent, child) {
        return parent.appendChild(child);
      };
      var childrenOnly = options.childrenOnly === true;
      var selectionSnapshot = options.preserveSelection ? captureSelection(fromNode, getNodeKey, options.preserveSelection) : null;
      function restorePreservedSelection(resultNode) {
        if (selectionSnapshot) {
          restoreSelection(selectionSnapshot, resultNode || morphedNode, getNodeKey);
        }
      }
      var fromNodesLookup = /* @__PURE__ */ Object.create(null);
      var keyedRemovalList = [];
      function addKeyedRemoval(key) {
        keyedRemovalList.push(key);
      }
      function walkDiscardedChildNodes(node, skipKeyedNodes) {
        if (node.nodeType === ELEMENT_NODE2) {
          var curChild = node.firstChild;
          while (curChild) {
            var key = void 0;
            if (skipKeyedNodes && (key = getNodeKey(curChild))) {
              addKeyedRemoval(key);
            } else {
              onNodeDiscarded(curChild);
              if (curChild.firstChild) {
                walkDiscardedChildNodes(curChild, skipKeyedNodes);
              }
            }
            curChild = curChild.nextSibling;
          }
        }
      }
      function removeNode(node, parentNode, skipKeyedNodes) {
        if (onBeforeNodeDiscarded(node) === false) {
          return;
        }
        if (parentNode) {
          parentNode.removeChild(node);
        }
        onNodeDiscarded(node);
        walkDiscardedChildNodes(node, skipKeyedNodes);
      }
      function indexTree(node) {
        if (node.nodeType === ELEMENT_NODE2 || node.nodeType === DOCUMENT_FRAGMENT_NODE2) {
          var curChild = node.firstChild;
          while (curChild) {
            var key = getNodeKey(curChild);
            if (key) {
              fromNodesLookup[key] = curChild;
            }
            indexTree(curChild);
            curChild = curChild.nextSibling;
          }
        }
      }
      indexTree(fromNode);
      function handleNodeAdded(el) {
        onNodeAdded(el);
        var curChild = el.firstChild;
        while (curChild) {
          var nextSibling = curChild.nextSibling;
          var key = getNodeKey(curChild);
          if (key) {
            var unmatchedFromEl = fromNodesLookup[key];
            if (unmatchedFromEl && compareNodeNames(curChild, unmatchedFromEl)) {
              curChild.parentNode.replaceChild(unmatchedFromEl, curChild);
              morphEl(unmatchedFromEl, curChild);
            } else {
              handleNodeAdded(curChild);
            }
          } else {
            handleNodeAdded(curChild);
          }
          curChild = nextSibling;
        }
      }
      function cleanupFromEl(fromEl, curFromNodeChild, curFromNodeKey) {
        while (curFromNodeChild) {
          var fromNextSibling = curFromNodeChild.nextSibling;
          if (curFromNodeKey = getNodeKey(curFromNodeChild)) {
            addKeyedRemoval(curFromNodeKey);
          } else {
            removeNode(
              curFromNodeChild,
              fromEl,
              true
              /* skip keyed nodes */
            );
          }
          curFromNodeChild = fromNextSibling;
        }
      }
      function morphEl(fromEl, toEl, childrenOnly2) {
        var toElKey = getNodeKey(toEl);
        if (toElKey) {
          delete fromNodesLookup[toElKey];
        }
        if (!childrenOnly2) {
          var beforeUpdateResult = onBeforeElUpdated(fromEl, toEl);
          if (beforeUpdateResult === false) {
            return;
          } else if (beforeUpdateResult instanceof HTMLElement) {
            fromEl = beforeUpdateResult;
            indexTree(fromEl);
          }
          morphAttrs2(fromEl, toEl);
          onElUpdated(fromEl);
          if (onBeforeElChildrenUpdated(fromEl, toEl) === false) {
            return;
          }
        }
        if (fromEl.nodeName !== "TEXTAREA") {
          morphChildren(fromEl, toEl);
        } else {
          specialElHandlers_default.TEXTAREA(fromEl, toEl);
        }
      }
      function morphChildren(fromEl, toEl) {
        var skipFrom = skipFromChildren(fromEl, toEl);
        var curToNodeChild = toEl.firstChild;
        var curFromNodeChild = fromEl.firstChild;
        var curToNodeKey;
        var curFromNodeKey;
        var fromNextSibling;
        var toNextSibling;
        var matchingFromEl;
        outer: while (curToNodeChild) {
          toNextSibling = curToNodeChild.nextSibling;
          curToNodeKey = getNodeKey(curToNodeChild);
          while (!skipFrom && curFromNodeChild) {
            fromNextSibling = curFromNodeChild.nextSibling;
            if (curToNodeChild.isSameNode && curToNodeChild.isSameNode(curFromNodeChild)) {
              curToNodeChild = toNextSibling;
              curFromNodeChild = fromNextSibling;
              continue outer;
            }
            curFromNodeKey = getNodeKey(curFromNodeChild);
            var curFromNodeType = curFromNodeChild.nodeType;
            var isCompatible = void 0;
            if (curFromNodeType === curToNodeChild.nodeType) {
              if (curFromNodeType === ELEMENT_NODE2) {
                if (curToNodeKey) {
                  if (curToNodeKey !== curFromNodeKey) {
                    if (matchingFromEl = fromNodesLookup[curToNodeKey]) {
                      if (fromNextSibling === matchingFromEl) {
                        isCompatible = false;
                      } else {
                        fromEl.insertBefore(matchingFromEl, curFromNodeChild);
                        if (curFromNodeKey) {
                          addKeyedRemoval(curFromNodeKey);
                        } else {
                          removeNode(
                            curFromNodeChild,
                            fromEl,
                            true
                            /* skip keyed nodes */
                          );
                        }
                        curFromNodeChild = matchingFromEl;
                        curFromNodeKey = getNodeKey(curFromNodeChild);
                      }
                    } else {
                      isCompatible = false;
                    }
                  }
                } else if (curFromNodeKey) {
                  isCompatible = false;
                }
                isCompatible = isCompatible !== false && compareNodeNames(curFromNodeChild, curToNodeChild);
                if (isCompatible) {
                  morphEl(curFromNodeChild, curToNodeChild);
                }
              } else if (curFromNodeType === TEXT_NODE2 || curFromNodeType == COMMENT_NODE) {
                isCompatible = true;
                if (curFromNodeChild.nodeValue !== curToNodeChild.nodeValue) {
                  curFromNodeChild.nodeValue = curToNodeChild.nodeValue;
                }
              }
            }
            if (isCompatible) {
              curToNodeChild = toNextSibling;
              curFromNodeChild = fromNextSibling;
              continue outer;
            }
            if (curFromNodeKey) {
              addKeyedRemoval(curFromNodeKey);
            } else {
              removeNode(
                curFromNodeChild,
                fromEl,
                true
                /* skip keyed nodes */
              );
            }
            curFromNodeChild = fromNextSibling;
          }
          if (curToNodeKey && (matchingFromEl = fromNodesLookup[curToNodeKey]) && compareNodeNames(matchingFromEl, curToNodeChild)) {
            if (!skipFrom) {
              addChild(fromEl, matchingFromEl);
            }
            morphEl(matchingFromEl, curToNodeChild);
          } else {
            var onBeforeNodeAddedResult = onBeforeNodeAdded(curToNodeChild);
            if (onBeforeNodeAddedResult !== false) {
              if (onBeforeNodeAddedResult) {
                curToNodeChild = onBeforeNodeAddedResult;
              }
              if (curToNodeChild.actualize) {
                curToNodeChild = curToNodeChild.actualize(fromEl.ownerDocument || doc);
              }
              addChild(fromEl, curToNodeChild);
              handleNodeAdded(curToNodeChild);
            }
          }
          curToNodeChild = toNextSibling;
          curFromNodeChild = fromNextSibling;
        }
        cleanupFromEl(fromEl, curFromNodeChild, curFromNodeKey);
        var specialElHandler = specialElHandlers_default[fromEl.nodeName];
        if (specialElHandler) {
          specialElHandler(fromEl, toEl);
        }
      }
      var morphedNode = fromNode;
      var morphedNodeType = morphedNode.nodeType;
      var toNodeType = toNode.nodeType;
      if (!childrenOnly) {
        if (morphedNodeType === ELEMENT_NODE2) {
          if (toNodeType === ELEMENT_NODE2) {
            if (!compareNodeNames(fromNode, toNode)) {
              onNodeDiscarded(fromNode);
              morphedNode = moveChildren(fromNode, createElementNS(toNode.nodeName, toNode.namespaceURI));
            }
          } else {
            morphedNode = toNode;
          }
        } else if (morphedNodeType === TEXT_NODE2 || morphedNodeType === COMMENT_NODE) {
          if (toNodeType === morphedNodeType) {
            if (morphedNode.nodeValue !== toNode.nodeValue) {
              morphedNode.nodeValue = toNode.nodeValue;
            }
            restorePreservedSelection(morphedNode);
            return morphedNode;
          } else {
            morphedNode = toNode;
          }
        }
      }
      if (morphedNode === toNode) {
        onNodeDiscarded(fromNode);
      } else {
        if (toNode.isSameNode && toNode.isSameNode(morphedNode)) {
          restorePreservedSelection(morphedNode);
          return;
        }
        morphEl(morphedNode, toNode, childrenOnly);
        if (keyedRemovalList) {
          for (var i = 0, len = keyedRemovalList.length; i < len; i++) {
            var elToRemove = fromNodesLookup[keyedRemovalList[i]];
            if (elToRemove) {
              removeNode(elToRemove, elToRemove.parentNode, false);
            }
          }
        }
      }
      if (!childrenOnly && morphedNode !== fromNode && fromNode.parentNode) {
        if (morphedNode.actualize) {
          morphedNode = morphedNode.actualize(fromNode.ownerDocument || doc);
        }
        fromNode.parentNode.replaceChild(morphedNode, fromNode);
      }
      restorePreservedSelection(morphedNode);
      return morphedNode;
    };
  }

  // src/index.js
  var morphdom = morphdomFactory(morphAttrs);
  var index_default = morphdom;
  return __toCommonJS(index_exports);
})();
