// A compact, spec-faithful-enough DOM + Selection implementation for the
// task_support/contracts.mjs regression. It exercises the REAL src/morphdom.js
// and src/selection.js (loaded through task_support/loader.mjs); it only models
// the small DOM surface those modules use. The same scenario suite is also run
// against jsdom and real Chrome via test/selection/contracts-page.html.

export const ELEMENT_NODE = 1;
export const TEXT_NODE = 3;
export const COMMENT_NODE = 8;
export const DOCUMENT_FRAGMENT_NODE = 11;

const DOCUMENT_POSITION_FOLLOWING = 4;
const DOCUMENT_POSITION_PRECEDING = 2;

class MiniNode {
  constructor(nodeType, nodeName) {
    this.nodeType = nodeType;
    this.nodeName = nodeName;
    this.parentNode = null;
    this.childNodes = [];
    this.ownerDocument = null;
  }

  get firstChild() {
    return this.childNodes[0] || null;
  }

  get lastChild() {
    return this.childNodes[this.childNodes.length - 1] || null;
  }

  get nextSibling() {
    const parent = this.parentNode;
    if (!parent) {
      return null;
    }
    const index = parent.childNodes.indexOf(this);
    return parent.childNodes[index + 1] || null;
  }

  get previousSibling() {
    const parent = this.parentNode;
    if (!parent) {
      return null;
    }
    const index = parent.childNodes.indexOf(this);
    return index > 0 ? parent.childNodes[index - 1] : null;
  }

  isSameNode(other) {
    return this === other;
  }

  contains(other) {
    let current = other;
    while (current) {
      if (current === this) {
        return true;
      }
      current = current.parentNode;
    }
    return false;
  }

  _detachFromParent() {
    if (this.parentNode) {
      const siblings = this.parentNode.childNodes;
      const index = siblings.indexOf(this);
      if (index !== -1) {
        siblings.splice(index, 1);
      }
      this.parentNode = null;
    }
  }

  appendChild(child) {
    if (child === this) {
      throw new Error('appendChild: node cannot be a child of itself');
    }
    child._detachFromParent();
    this.childNodes.push(child);
    child.parentNode = this;
    if (!child.ownerDocument && this.ownerDocument) {
      child.ownerDocument = this.ownerDocument;
    }
    return child;
  }

  insertBefore(newNode, referenceNode) {
    newNode._detachFromParent();
    const index = referenceNode ? this.childNodes.indexOf(referenceNode) : -1;
    if (index === -1) {
      this.childNodes.push(newNode);
    } else {
      this.childNodes.splice(index, 0, newNode);
    }
    newNode.parentNode = this;
    if (!newNode.ownerDocument && this.ownerDocument) {
      newNode.ownerDocument = this.ownerDocument;
    }
    return newNode;
  }

  removeChild(child) {
    const index = this.childNodes.indexOf(child);
    if (index === -1) {
      throw new Error('removeChild: node is not a child');
    }
    this.childNodes.splice(index, 1);
    child.parentNode = null;
    return child;
  }

  replaceChild(newNode, oldNode) {
    const index = this.childNodes.indexOf(oldNode);
    if (index === -1) {
      throw new Error('replaceChild: old node is not a child');
    }
    newNode._detachFromParent();
    this.childNodes.splice(index, 1, newNode);
    newNode.parentNode = this;
    oldNode.parentNode = null;
    return oldNode;
  }

  get textContent() {
    if (this.nodeType === TEXT_NODE) {
      return this.nodeValue;
    }
    return this.childNodes.map((child) => child.textContent).join('');
  }

  compareDocumentPosition(other) {
    if (this === other) {
      return 0;
    }
    if (this.contains(other)) {
      return DOCUMENT_POSITION_PRECEDING;
    }
    if (other.contains(this)) {
      return DOCUMENT_POSITION_FOLLOWING;
    }
    // Lightweight document order via tree walk.
    const rootOf = (node) => {
      let root = node;
      while (root.parentNode) {
        root = root.parentNode;
      }
      return root;
    };
    if (rootOf(this) !== rootOf(other)) {
      return DOCUMENT_POSITION_FOLLOWING;
    }
    const order = [];
    const walk = (node) => {
      order.push(node);
      node.childNodes.forEach(walk);
    };
    walk(rootOf(this));
    return order.indexOf(this) < order.indexOf(other)
      ? DOCUMENT_POSITION_FOLLOWING
      : DOCUMENT_POSITION_PRECEDING;
  }
}

class MiniElement extends MiniNode {
  constructor(ownerDocument, tagName) {
    super(ELEMENT_NODE, String(tagName).toUpperCase());
    this.ownerDocument = ownerDocument;
    this.attributes = [];
    this._id = null;
  }

  get tagName() {
    return this.nodeName;
  }

  get id() {
    const value = this.getAttribute('id');
    return value == null ? '' : value;
  }

  set id(value) {
    this.setAttribute('id', value);
  }

  _findAttribute(name, namespaceURI) {
    return this.attributes.find((attr) =>
      namespaceURI === undefined || namespaceURI === null
        ? attr.name === name
        : attr.namespaceURI === namespaceURI && (attr.localName || attr.name) === name
    );
  }

  getAttribute(name) {
    const attr = this._findAttribute(name);
    return attr ? attr.value : null;
  }

  getAttributeNS(namespaceURI, name) {
    const attr = this._findAttribute(name, namespaceURI);
    return attr ? attr.value : null;
  }

  hasAttribute(name) {
    return !!this._findAttribute(name);
  }

  hasAttributeNS(namespaceURI, name) {
    return !!this._findAttribute(name, namespaceURI);
  }

  setAttribute(name, value) {
    const existing = this._findAttribute(name);
    if (existing) {
      existing.value = String(value);
    } else {
      this.attributes.push({
        name: String(name),
        value: String(value),
        namespaceURI: null,
        prefix: null,
        localName: String(name)
      });
    }
    if (name === 'id') {
      this._id = String(value);
    }
  }

  setAttributeNS(namespaceURI, name, value) {
    const localName = name.includes(':') ? name.slice(name.indexOf(':') + 1) : name;
    const existing = this.attributes.find((attr) =>
      attr.namespaceURI === namespaceURI && (attr.localName || attr.name) === localName
    );
    if (existing) {
      existing.value = String(value);
      existing.name = name;
    } else {
      this.attributes.push({
        name: String(name),
        value: String(value),
        namespaceURI: namespaceURI || null,
        prefix: name.includes(':') ? name.slice(0, name.indexOf(':')) : null,
        localName
      });
    }
  }

  removeAttribute(name) {
    const index = this.attributes.findIndex((attr) => attr.name === name);
    if (index !== -1) {
      this.attributes.splice(index, 1);
    }
  }

  removeAttributeNS(namespaceURI, name) {
    const index = this.attributes.findIndex((attr) =>
      attr.namespaceURI === namespaceURI && (attr.localName || attr.name) === name
    );
    if (index !== -1) {
      this.attributes.splice(index, 1);
    }
  }
}

class MiniText extends MiniNode {
  constructor(ownerDocument, data) {
    super(TEXT_NODE, '#text');
    this.ownerDocument = ownerDocument;
    this.nodeValue = String(data);
    this.data = this.nodeValue;
  }
}

class MiniComment extends MiniNode {
  constructor(ownerDocument, data) {
    super(COMMENT_NODE, '#comment');
    this.ownerDocument = ownerDocument;
    this.nodeValue = String(data);
  }
}

class MiniRange {
  constructor(document) {
    this._document = document;
    this.startContainer = null;
    this.startOffset = 0;
    this.endContainer = null;
    this.endOffset = 0;
  }

  setStart(node, offset) {
    this.startContainer = node;
    this.startOffset = offset;
    if (!this.endContainer) {
      this.endContainer = node;
      this.endOffset = offset;
    }
  }

  setEnd(node, offset) {
    this.endContainer = node;
    this.endOffset = offset;
    if (!this.startContainer) {
      this.startContainer = node;
      this.startOffset = offset;
    }
  }

  selectNodeContents(node) {
    this.startContainer = node;
    this.startOffset = 0;
    this.endContainer = node;
    this.endOffset = node.childNodes.length;
  }

  collapse(toStart) {
    const node = toStart ? this.startContainer : this.endContainer;
    const offset = toStart ? this.startOffset : this.endOffset;
    this.startContainer = this.endContainer = node;
    this.startOffset = this.endOffset = offset;
  }
}

// Models the Selection anchor/focus roles and setBaseAndExtent direction
// semantics (anchor === base, focus === extent; reversed calls are preserved).
class MiniSelection {
  constructor(document) {
    this._document = document;
    this.anchorNode = null;
    this.anchorOffset = 0;
    this.focusNode = null;
    this.focusOffset = 0;
    this.rangeCount = 0;
    this._range = null;
  }

  setBaseAndExtent(baseNode, baseOffset, extentNode, extentOffset) {
    this.anchorNode = baseNode;
    this.anchorOffset = baseOffset;
    this.focusNode = extentNode;
    this.focusOffset = extentOffset;
    this.rangeCount = 1;
    const ordered = this._orderedRange();
    this._range = ordered;
  }

  _orderedRange() {
    const range = new MiniRange(this._document);
    const anchorBeforeFocus = this._pointLessOrEqual(
      this.anchorNode, this.anchorOffset, this.focusNode, this.focusOffset
    );
    if (anchorBeforeFocus) {
      range.setStart(this.anchorNode, this.anchorOffset);
      range.setEnd(this.focusNode, this.focusOffset);
    } else {
      range.setStart(this.focusNode, this.focusOffset);
      range.setEnd(this.anchorNode, this.anchorOffset);
    }
    return range;
  }

  _pointLessOrEqual(aNode, aOffset, bNode, bOffset) {
    if (aNode === bNode) {
      return aOffset <= bOffset;
    }
    if (typeof aNode.compareDocumentPosition === 'function') {
      return (aNode.compareDocumentPosition(bNode) & DOCUMENT_POSITION_FOLLOWING) !== 0;
    }
    return true;
  }

  getRangeAt(index) {
    if (index !== 0 || !this._range) {
      throw new Error('MiniSelection: no range at index ' + index);
    }
    return this._range;
  }

  addRange(range) {
    this._range = range;
    this.rangeCount = 1;
    this.anchorNode = range.startContainer;
    this.anchorOffset = range.startOffset;
    this.focusNode = range.endContainer;
    this.focusOffset = range.endOffset;
  }

  removeAllRanges() {
    this.anchorNode = null;
    this.anchorOffset = 0;
    this.focusNode = null;
    this.focusOffset = 0;
    this.rangeCount = 0;
    this._range = null;
  }

  collapse(node, offset) {
    this.anchorNode = node;
    this.anchorOffset = offset;
    this.focusNode = node;
    this.focusOffset = offset;
    this.rangeCount = 1;
    const range = new MiniRange(this._document);
    range.setStart(node, offset);
    range.setEnd(node, offset);
    this._range = range;
  }
}

class MiniDocument extends MiniNode {
  constructor() {
    super(9, '#document');
    this.ownerDocument = this;
    this.HTMLElement = MiniElement;
    this.body = this.createElement('body');
    this.documentElement = this.createElement('html');
    this.documentElement.appendChild(this.body);
    this.appendChild(this.documentElement);
    this._selection = new MiniSelection(this);
  }

  createElement(tagName) {
    return new MiniElement(this, tagName);
  }

  createElementNS(namespaceURI, tagName) {
    const element = new MiniElement(this, tagName);
    if (namespaceURI) {
      element.setAttributeNS(namespaceURI, tagName, '');
      element.attributes[element.attributes.length - 1].value = '';
      element.attributes[element.attributes.length - 1].namespaceURI = namespaceURI;
    }
    return element;
  }

  createTextNode(data) {
    return new MiniText(this, data);
  }

  createComment(data) {
    return new MiniComment(this, data);
  }

  createRange() {
    return new MiniRange(this);
  }

  getSelection() {
    return this._selection;
  }
}

export function createMiniDocument() {
  return new MiniDocument();
}

/**
 * Build an element tree with a tiny hyperscript helper. `attrs` maps attribute
 * names to values; string children become text nodes.
 */
export function h(document, tagName, attrs, children) {
  const element = document.createElement(tagName);
  if (attrs) {
    for (const [name, value] of Object.entries(attrs)) {
      if (value !== null && value !== undefined) {
        element.setAttribute(name, value);
      }
    }
  }
  const list = Array.isArray(children) ? children : children == null ? [] : [children];
  for (const child of list) {
    if (child === null || child === undefined || child === false) {
      continue;
    }
    element.appendChild(typeof child === 'string' || typeof child === 'number'
      ? document.createTextNode(String(child))
      : child);
  }
  return element;
}

export function getNodeKeyById(node) {
  if (!node) {
    return undefined;
  }
  return (node.getAttribute && node.getAttribute('id')) || node.id;
}

export function getNodeKeyByDataKey(node) {
  if (!node) {
    return undefined;
  }
  const key = node.getAttribute && node.getAttribute('data-key');
  return key || (node.getAttribute && node.getAttribute('id')) || node.id;
}
