// DOM harness shared by the Node contracts and the browser demo. It exposes
// a uniform tiny API over either the task_support fake DOM (Node) or a real
// document (browser), so selection-cases.mjs contains the actual expectations
// and the caller only supplies primitives.
//
// Harness API:
//   root, container              the update root and its parent
//   build(spec)                  spec -> detached node (tag 'text' => text node)
//   createText(value)            text node
//   byId(id)                     find a keyed-by-id element under root/container
//   textOf(block)                logical text under the documented model
//   pointFromOffset(blockId,n)   expected text point for a logical offset
//   select(a, ao, b, bo)         set proxy anchor/focus
//   selectTextRoot(a, b)         set proxy anchor/focus on the text root itself
//   selection()                  { anchorNode, anchorOffset, focusNode, focusOffset, isCollapsed }
//   mutationCount()              number of Selection API mutations observed
//   logicalText(blockId)         logical text of a keyed block

import {
  createDocument,
  h as fakeH,
  text as fakeText,
  logicalText as fakeLogicalText,
  textPointAt,
  selectionState
} from './dom-fixture.mjs';

function buildFake(spec, doc) {
  if (spec == null) {
    return null;
  }
  if (typeof spec === 'string') {
    return doc.createTextNode(spec);
  }
  if (spec.tag === 'text') {
    return doc.createTextNode(spec.value);
  }
  const children = (spec.children || []).map(child => {
    if (typeof child === 'string') {
      return doc.createTextNode(child);
    }
    return buildFake(child, doc);
  });
  return fakeH(doc, spec.tag || 'div', spec.attrs, children);
}

function findFakeById(node, id) {
  if (node.nodeType === 1 && node.getAttribute('id') === id) {
    return node;
  }
  for (const child of node.childNodes) {
    const match = findFakeById(child, id);
    if (match) {
      return match;
    }
  }
  return null;
}

function fakeMutationCount(doc) {
  return doc.getSelection().mutations;
}

function resetFakeDocument(doc) {
  // Detach everything left over from earlier cases and reuse the document
  // selection object so morphdom/restoreSelection keep reading the same one.
  for (const child of doc.childNodes) {
    child.parentNode = null;
  }
  doc.childNodes.length = 0;
  const selection = doc.getSelection();
  selection.anchorNode = null;
  selection.focusNode = null;
  selection.rangeCount = 0;
  selection.mutations = 0;
  selection.apiCalls = { setBaseAndExtent: 0, collapse: 0, extend: 0, addRange: 0, removeAllRanges: 0 };
  return doc;
}

export function createNodeHarness(spec) {
  // Use the single document that src/util.js captured at import time, so a
  // <section> -> <div> root replacement creates the new element in the same
  // tree the selection is attached to (one document, as in a browser).
  const doc = resetFakeDocument(globalThis.document || (globalThis.document = createDocument()));

  let container;
  let root;

  if (spec.text != null) {
    root = doc.createTextNode(spec.text);
    container = doc.createElement('div');
    container.setAttribute('id', 'container');
    container.appendChild(root);
    doc.appendChild(container);
    return makeFakeHarness(doc, root, container, spec);
  }

  container = doc.createElement('div');
  container.setAttribute('id', 'container');
  root = buildFake(spec, doc);
  container.appendChild(root);
  doc.appendChild(container);

  if (spec.other) {
    doc.appendChild(buildFake(spec.other, doc));
  }

  return makeFakeHarness(doc, root, container, spec);
}

function makeFakeHarness(doc, root, container, spec) {
  const harness = {
    doc,
    root,
    container,
    build(target) {
      return buildFake(target, doc);
    },
    createText(value) {
      return doc.createTextNode(value);
    },
    byId(id) {
      return findFakeById(container, id) || findFakeById(doc, id);
    },
    textOf(block) {
      return fakeLogicalText(block);
    },
    logicalText(id) {
      const block = findFakeById(container, id) || findFakeById(doc, id);
      return block ? fakeLogicalText(block) : null;
    },
    pointFromOffset(id, offset) {
      const block = findFakeById(root, id) || findFakeById(container, id) || findFakeById(doc, id);
      return textPointAt(block, offset);
    },
    select(anchorNode, anchorOffset, focusNode, focusOffset) {
      doc.getSelection().setBaseAndExtent(anchorNode, anchorOffset, focusNode, focusOffset);
    },
    selectTextRoot(anchorOffset, focusOffset) {
      doc.getSelection().setBaseAndExtent(root, anchorOffset, root, focusOffset);
    },
    selection() {
      return selectionState(doc);
    },
    mutationCount() {
      return fakeMutationCount(doc);
    },
    apiCallCount(api) {
      return doc.getSelection().apiCalls[api] || 0;
    }
  };

  if (spec.other) {
    harness.other = findFakeById(doc, spec.other.attrs && spec.other.attrs.id);
  }

  return harness;
}

function buildBrowser(spec) {
  if (spec == null) {
    return null;
  }
  if (typeof spec === 'string') {
    return document.createTextNode(spec);
  }
  if (spec.tag === 'text') {
    return document.createTextNode(spec.value);
  }
  const el = document.createElement(spec.tag || 'div');
  if (spec.attrs) {
    for (const [key, value] of Object.entries(spec.attrs)) {
      el.setAttribute(key, value);
    }
  }
  for (const child of spec.children || []) {
    el.appendChild(typeof child === 'string' ? document.createTextNode(child) : buildBrowser(child));
  }
  return el;
}

function findBrowserById(node, id) {
  if (node.nodeType === 1 && node.getAttribute('id') === id) {
    return node;
  }
  for (const child of node.childNodes) {
    const match = findBrowserById(child, id);
    if (match) {
      return match;
    }
  }
  return null;
}

// Same logical-text model as the selection code: text in DOM order, BR is
// one newline, contenteditable=false subtrees are skipped.
function browserLogicalText(block) {
  let result = '';
  function walk(node) {
    for (const child of node.childNodes) {
      if (child.nodeType === 3) {
        result += child.nodeValue;
      } else if (child.nodeType === 1) {
        const ce = child.getAttribute('contenteditable');
        if (ce == null || String(ce).toLowerCase() !== 'false') {
          if (child.nodeName === 'BR') {
            result += '\n';
          } else {
            walk(child);
          }
        }
      }
    }
  }
  walk(block);
  return result;
}

// Mirrors resolvePoint: the expected DOM point for a logical offset.
function browserPointAt(block, offset) {
  const segments = [];
  let length = 0;
  function isExcluded(el) {
    const ce = el.getAttribute && el.getAttribute('contenteditable');
    return ce != null && String(ce).toLowerCase() === 'false';
  }
  function walk(node) {
    for (const child of node.childNodes) {
      if (child.nodeType === 3) {
        segments.push({ node: child, start: length, end: length + child.nodeValue.length });
        length += child.nodeValue.length;
      } else if (child.nodeType === 1 && !isExcluded(child)) {
        if (child.nodeName === 'BR') {
          length += 1;
        } else {
          walk(child);
        }
      }
    }
  }
  walk(block);
  for (const segment of segments) {
    if (offset >= segment.start && offset <= segment.end) {
      return { node: segment.node, offset: offset - segment.start };
    }
  }
  if (segments.length === 0 || offset < segments[0].start) {
    return { node: block, offset: 0 };
  }
  const last = segments[segments.length - 1];
  return { node: last.node, offset: last.node.nodeValue.length };
}

// Install the Selection spy once per real Selection object. Re-wrapping per
// case would double count; a WeakSet keyed on the Selection object keeps the
// counters in one place instead.
const spiedSelections = new WeakSet();
const spyState = new WeakMap();

function ensureSelectionSpy(selection) {
  if (!selection || spiedSelections.has(selection)) {
    return spyState.get(selection);
  }
  const state = { mutations: 0, apiCalls: { setBaseAndExtent: 0, collapse: 0, extend: 0, addRange: 0, removeAllRanges: 0 } };
  const mutateNames = ['collapse', 'extend', 'setBaseAndExtent', 'removeAllRanges', 'addRange'];
  for (const name of mutateNames) {
    const original = selection[name].bind(selection);
    selection[name] = function () {
      state.mutations++;
      state.apiCalls[name]++;
      return original.apply(null, arguments);
    };
  }
  spiedSelections.add(selection);
  spyState.set(selection, state);
  return state;
}

let lastBrowserContainer = null;

export function createBrowserHarness(spec) {
  // Keep the page tidy: each case replaces the previous case's fixture.
  if (lastBrowserContainer && lastBrowserContainer.parentNode) {
    lastBrowserContainer.parentNode.removeChild(lastBrowserContainer);
  }
  const previousOther = document.querySelector('[data-harness-other]');
  if (previousOther && previousOther.parentNode) {
    previousOther.parentNode.removeChild(previousOther);
  }

  const container = document.createElement('div');
  container.setAttribute('id', 'container');
  container.setAttribute('data-harness-container', '');
  document.body.appendChild(container);
  lastBrowserContainer = container;

  let root;
  if (spec.text != null) {
    root = document.createTextNode(spec.text);
  } else {
    root = buildBrowser(spec);
  }
  container.appendChild(root);

  const selection = window.getSelection();
  ensureSelectionSpy(selection);
  const state = spyState.get(selection);

  // Reset counters so each case observes only its own mutations.
  state.mutations = 0;
  state.apiCalls = { setBaseAndExtent: 0, collapse: 0, extend: 0, addRange: 0, removeAllRanges: 0 };

  const harness = {
    doc: document,
    root,
    container,
    build(target) {
      return buildBrowser(target);
    },
    createText(value) {
      return document.createTextNode(value);
    },
    byId(id) {
      return findBrowserById(container, id) || findBrowserById(document, id);
    },
    textOf(block) {
      return browserLogicalText(block);
    },
    logicalText(id) {
      const block = findBrowserById(container, id);
      return block ? browserLogicalText(block) : null;
    },
    pointFromOffset(id, offset) {
      const block = findBrowserById(container, id) || root;
      return browserPointAt(block, offset);
    },
    select(anchorNode, anchorOffset, focusNode, focusOffset) {
      selection.setBaseAndExtent(anchorNode, anchorOffset, focusNode, focusOffset);
    },
    selectTextRoot(anchorOffset, focusOffset) {
      selection.setBaseAndExtent(root, anchorOffset, root, focusOffset);
    },
    selection() {
      return {
        anchorNode: selection.anchorNode,
        anchorOffset: selection.anchorOffset,
        focusNode: selection.focusNode,
        focusOffset: selection.focusOffset,
        isCollapsed: selection.isCollapsed,
        collapsed: selection.isCollapsed
      };
    },
    mutationCount() {
      return state.mutations;
    },
    apiCallCount(api) {
      return state.apiCalls[api] || 0;
    }
  };

  if (spec.other) {
    const other = buildBrowser(spec.other);
    other.setAttribute('data-harness-other', '');
    document.body.appendChild(other);
    harness.other = other;
  }

  return harness;
}
