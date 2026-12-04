import { setChildren } from "./setchildren.js";
import { text } from "./text.js";

export function fragment(...children) {
  return new Fragment(...children);
}

// A multi-root component: its children live as a contiguous range of
// sibling nodes between two empty text markers, so no wrapper element
// is introduced into the document (and into your CSS).
//
// `this.el` is the leading marker, which keeps the component contract
// (`getEl`) intact, while mount / unmount / setChildren treat the whole
// range [el .. _end] as the component.
export class Fragment {
  constructor(...children) {
    const start = text("");

    start.__redom_fragment = this;
    start.__redom_view = this;

    this.el = start;
    this._end = text("");

    // keep the range well-formed from the start: both markers
    // share a parent (a detached container until mounted)
    getFragmentParent(this);

    if (children.length) {
      setChildren(this, ...children);
    }
  }
}

// all nodes of the fragment range, markers included
export function getFragmentRange(frag) {
  const nodes = [];
  const end = frag._end;
  let node = frag.el;

  while (node) {
    nodes.push(node);

    if (node === end) {
      break;
    }

    node = node.nextSibling;
  }

  return nodes;
}

// the node currently holding the fragment range: the real parent when
// mounted, a detached container while unmounted (so the range stays intact)
export function getFragmentParent(frag) {
  const start = frag.el;
  let parent = start.parentNode;

  if (!parent) {
    parent = getFragmentContainer(frag);

    if (start.parentNode !== parent) {
      parent.appendChild(start);
      parent.appendChild(frag._end);
    }
  }

  return parent;
}

// detached container keeping an unmounted fragment's range together
export function getFragmentContainer(frag) {
  let container = frag._container;

  if (!container) {
    container = frag._container = document.createDocumentFragment();
  }

  return container;
}

// next sibling of a node, skipping over a whole fragment range
export function getNextNode(node) {
  if (!node) {
    return null;
  }

  const frag = node.__redom_fragment;

  return frag ? frag._end.nextSibling : node.nextSibling;
}
