// Minimal DOM + Selection fixture used by the regression contracts. It
// implements only the surface morphdom and the selection code touch, so the
// real diff path (not an innerHTML shortcut) is exercised in plain Node.

class FakeNode {  constructor(type, name, owner) {
    this.nodeType = type;
    this.nodeName = name;
    this.ownerDocument = owner;
    this.parentNode = null;
    this.childNodes = [];
  }

  get firstChild() {
    return this.childNodes[0] || null;
  }

  get nextSibling() {
    if (!this.parentNode) return null;
    const siblings = this.parentNode.childNodes;
    const index = siblings.indexOf(this);
    return siblings[index + 1] || null;
  }

  get lastChild() {
    return this.childNodes[this.childNodes.length - 1] || null;
  }

  contains(node) {
    let current = node;
    while (current) {
      if (current === this) return true;
      current = current.parentNode;
    }
    return false;
  }

  isSameNode(other) {
    return this === other;
  }

  appendChild(child) {
    if (child.parentNode) child.parentNode.removeChild(child);
    child.parentNode = this;
    this.childNodes.push(child);
    return child;
  }

  insertBefore(child, reference) {
    if (child.parentNode) child.parentNode.removeChild(child);
    const index = reference ? this.childNodes.indexOf(reference) : this.childNodes.length;
    child.parentNode = this;
    this.childNodes.splice(index < 0 ? this.childNodes.length : index, 0, child);
    return child;
  }

  removeChild(child) {
    const index = this.childNodes.indexOf(child);
    if (index >= 0) {
      this.childNodes.splice(index, 1);
      child.parentNode = null;
    }
    return child;
  }

  replaceChild(newChild, oldChild) {
    const index = this.childNodes.indexOf(oldChild);
    if (newChild.parentNode) newChild.parentNode.removeChild(newChild);
    if (index >= 0) {
      this.childNodes[index] = newChild;
      newChild.parentNode = this;
      oldChild.parentNode = null;
    }
    return oldChild;
  }
}

class FakeText extends FakeNode {
  constructor(value, owner) {
    super(3, '#text', owner);
    this.nodeValue = value;
  }
}

export class FakeElement extends FakeNode {
  constructor(name, owner) {
    super(1, name.toUpperCase(), owner);
    this.attributes = [];
  }

  getAttribute(name) {
    const attr = this.attributes.find(item => item.name === name);
    return attr ? attr.value : null;
  }

  hasAttribute(name) {
    return this.attributes.some(item => item.name === name);
  }

  setAttribute(name, value) {
    const attr = this.attributes.find(item => item.name === name);
    if (attr) {
      attr.value = String(value);
    } else {
      this.attributes.push({ name, value: String(value), namespaceURI: null, localName: name });
    }
  }

  setAttributeNS(namespaceURI, name, value) {
    const attr = this.attributes.find(item => item.name === name && item.namespaceURI === namespaceURI);
    if (attr) {
      attr.value = String(value);
    } else {
      this.attributes.push({ name, localName: name.split(':').pop(), value: String(value), namespaceURI });
    }
  }

  getAttributeNS(namespaceURI, name) {
    const attr = this.attributes.find(item => item.name === name && item.namespaceURI === namespaceURI);
    return attr ? attr.value : null;
  }

  removeAttribute(name) {
    this.attributes = this.attributes.filter(item => item.name !== name);
  }
}

function validatePoint(node, offset) {
  if (!node) throw new RangeError('Missing node for selection point');
  if (!Number.isInteger(offset) || offset < 0) throw new RangeError('Invalid selection offset');
  if (node.nodeType === 3) {
    if (offset > node.nodeValue.length) throw new RangeError('Text offset past end');
  } else {
    if (offset > node.childNodes.length) throw new RangeError('Element offset past end');
  }
  return { node, offset };
}

class FakeRange {
  constructor(owner) {
    this.ownerDocument = owner;
    this.startNode = null;
    this.startOffset = 0;
    this.endNode = null;
    this.endOffset = 0;
  }

  setStart(node, offset) {
    validatePoint(node, offset);
    this.startNode = node;
    this.startOffset = offset;
  }

  setEnd(node, offset) {
    validatePoint(node, offset);
    this.endNode = node;
    this.endOffset = offset;
  }
}

class FakeSelection {
  constructor() {
    this.anchorNode = null;
    this.anchorOffset = 0;
    this.focusNode = null;
    this.focusOffset = 0;
    this.rangeCount = 0;
    // Counts Selection API mutations so tests can prove the default mode
    // never touches the selection, and which API was used.
    this.mutations = 0;
    this.apiCalls = { setBaseAndExtent: 0, collapse: 0, extend: 0, addRange: 0, removeAllRanges: 0 };
  }

  get isCollapsed() {
    return this.anchorNode === this.focusNode && this.anchorOffset === this.focusOffset;
  }

  collapse(node, offset) {
    validatePoint(node, offset);
    this.mutations++;
    this.apiCalls.collapse++;
    this.anchorNode = node;
    this.anchorOffset = offset;
    this.focusNode = node;
    this.focusOffset = offset;
    this.rangeCount = 1;
  }

  extend(node, offset) {
    validatePoint(node, offset);
    this.mutations++;
    this.apiCalls.extend++;
    this.focusNode = node;
    this.focusOffset = offset;
    this.rangeCount = 1;
  }

  // Mirrors the browser API that keeps anchor/focus roles intact.
  setBaseAndExtent(anchorNode, anchorOffset, focusNode, focusOffset) {
    validatePoint(anchorNode, anchorOffset);
    validatePoint(focusNode, focusOffset);
    this.mutations++;
    this.apiCalls.setBaseAndExtent++;
    this.anchorNode = anchorNode;
    this.anchorOffset = anchorOffset;
    this.focusNode = focusNode;
    this.focusOffset = focusOffset;
    this.rangeCount = 1;
  }

  removeAllRanges() {
    this.mutations++;
    this.apiCalls.removeAllRanges++;
    this.anchorNode = null;
    this.focusNode = null;
    this.rangeCount = 0;
  }

  addRange(range) {
    validatePoint(range.startNode, range.startOffset);
    validatePoint(range.endNode, range.endOffset);
    this.mutations++;
    this.apiCalls.addRange++;
    this.anchorNode = range.startNode;
    this.anchorOffset = range.startOffset;
    this.focusNode = range.endNode;
    this.focusOffset = range.endOffset;
    this.rangeCount = 1;
  }
}

class FakeDocument extends FakeNode {
  constructor() {
    super(9, '#document', null);
    this.ownerDocument = this;
    this.selection = new FakeSelection();
  }

  createElement(name) {
    return new FakeElement(name, this);
  }

  createElementNS(namespaceURI, name) {
    return new FakeElement(name, this);
  }

  createTextNode(value) {
    return new FakeText(value, this);
  }

  createRange() {
    return new FakeRange(this);
  }

  getSelection() {
    return this.selection;
  }
}

export function createDocument() {
  return new FakeDocument();
}

// h('div', {id: 'x'}, [text('hi'), h('br'), ...])
export function h(doc, name, attrs, children) {
  const el = doc.createElement(name);
  if (attrs) {
    for (const [key, value] of Object.entries(attrs)) {
      el.setAttribute(key, value);
    }
  }
  for (const child of children || []) {
    if (typeof child === 'string') {
      el.appendChild(doc.createTextNode(child));
    } else {
      el.appendChild(child);
    }
  }
  return el;
}

export function text(doc, value) {
  return doc.createTextNode(value);
}

// Returns the logical text a block produces under the documented model:
// text nodes concatenated in DOM order, BR => "\n", contenteditable=false
// subtrees skipped.
export function logicalText(block) {
  let result = '';

  function walk(node) {
    let child = node.firstChild;
    while (child) {
      if (child.nodeType === 3) {
        result += child.nodeValue;
      } else if (child.nodeType === 1) {
        const ce = child.getAttribute('contenteditable');
        if (ce == null || ce.toLowerCase() !== 'false') {
          if (child.nodeName === 'BR') {
            result += '\n';
          } else {
            walk(child);
          }
        }
      }
      child = child.nextSibling;
    }
  }

  walk(block);
  return result;
}

// Maps a block + UTF-16 offset back to the DOM point the selection code is
// expected to produce, so tests can assert exact nodes/offsets.
export function textPointAt(block, offset) {
  const segments = [];

  let logicalLength = 0;

  function walk(node) {
    let child = node.firstChild;
    while (child) {
      if (child.nodeType === 3) {
        segments.push({
          node: child,
          start: logicalLength,
          end: logicalLength + child.nodeValue.length
        });
        logicalLength += child.nodeValue.length;
      } else if (child.nodeType === 1 && !isExcluded(child)) {
        if (child.nodeName === 'BR') {
          logicalLength += 1;
        } else {
          walk(child);
        }
      }
      child = child.nextSibling;
    }
  }

  function isExcluded(el) {
    const ce = el.getAttribute && el.getAttribute('contenteditable');
    return ce != null && String(ce).toLowerCase() === 'false';
  }

  walk(block);

  for (const segment of segments) {
    if (offset >= segment.start && offset <= segment.end) {
      return { node: segment.node, offset: offset - segment.start };
    }
  }
  return { node: block, offset: 0 };
}

export function isValidPoint(node, offset) {
  if (!node) return false;
  if (node.nodeType === 3) {
    return offset >= 0 && offset <= node.nodeValue.length;
  }
  return offset >= 0 && offset <= node.childNodes.length;
}

export function selectionState(doc) {
  const selection = doc.getSelection();
  return {
    anchorNode: selection.anchorNode,
    anchorOffset: selection.anchorOffset,
    focusNode: selection.focusNode,
    focusOffset: selection.focusOffset,
    collapsed: selection.isCollapsed
  };
}
