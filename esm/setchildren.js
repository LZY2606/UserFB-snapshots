import { mount } from "./mount.js";
import { unmount } from "./unmount.js";
import { getEl, isNode } from "./util.js";
import { getFragmentParent, getNextNode } from "./fragment.js";

export function setChildren(parent, ...children) {
  const parentEl = getEl(parent);
  const parentFragment = parentEl.__redom_fragment;

  let first;
  let boundary = null;

  if (parentFragment) {
    // a Fragment holds its children between two marker nodes
    getFragmentParent(parentFragment);
    first = parentFragment.el.nextSibling;
    boundary = parentFragment._end;
  } else {
    first = parentEl.firstChild;
  }

  let current = traverse(parent, children, first, boundary);

  while (current && current !== boundary) {
    const next = getNextNode(current);

    unmount(parent, current);

    current = next;
  }
}

function traverse(parent, children, _current, boundary) {
  let current = _current;

  const childEls = Array(children.length);

  for (let i = 0; i < children.length; i++) {
    childEls[i] = children[i] && getEl(children[i]);
  }

  for (let i = 0; i < children.length; i++) {
    const child = children[i];

    if (!child) {
      continue;
    }

    const childEl = childEls[i];

    if (childEl === current) {
      current = getNextNode(current);
      continue;
    }

    if (isNode(childEl)) {
      const atEnd = current == null || current === boundary;
      const next = atEnd ? current : getNextNode(current);
      const exists = child.__redom_index != null;
      const replace = exists && next === childEls[i + 1];

      mount(parent, child, current, replace);

      if (replace) {
        current = next;
      }

      continue;
    }

    if (child.length != null) {
      current = traverse(parent, child, current, boundary);
    }
  }

  return current;
}
