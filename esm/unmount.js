import { getEl } from "./util.js";
import { trigger } from "./mount.js";
import {
  getFragmentContainer,
  getFragmentParent,
  getFragmentRange,
} from "./fragment.js";

export function unmount(parent, _child) {
  let child = _child;
  let parentEl = getEl(parent);
  const childEl = getEl(child);

  const parentFragment = parentEl.__redom_fragment;

  if (parentFragment) {
    // unmounting from a Fragment: operate on the node currently
    // holding the fragment range
    parentEl = getFragmentParent(parentFragment);
  }

  if (child === childEl && childEl.__redom_view) {
    // try to look up the view if not provided
    child = childEl.__redom_view;
  }

  const childFragment = childEl.__redom_fragment;

  if (childFragment) {
    // a Fragment unmounts as its whole contiguous range, kept
    // together in a detached container while unmounted
    if (childEl.parentNode) {
      const nodes = getFragmentRange(childFragment);
      const actualParent = childEl.parentNode;
      const container = getFragmentContainer(childFragment);

      for (const node of nodes) {
        doUnmount(node.__redom_view || node, node, actualParent);
      }

      for (const node of nodes) {
        container.appendChild(node);
      }
    }

    return child;
  }

  if (childEl.parentNode) {
    doUnmount(child, childEl, parentEl);

    parentEl.removeChild(childEl);
  }

  return child;
}

export function doUnmount(child, childEl, parentEl) {
  const hooks = childEl.__redom_lifecycle;

  if (hooksAreEmpty(hooks)) {
    childEl.__redom_lifecycle = {};
    return;
  }

  let traverse = parentEl;

  if (childEl.__redom_mounted) {
    trigger(childEl, "onunmount");
  }

  while (traverse) {
    const parentHooks = traverse.__redom_lifecycle || {};

    for (const hook in hooks) {
      if (parentHooks[hook]) {
        parentHooks[hook] -= hooks[hook];
      }
    }

    if (hooksAreEmpty(parentHooks)) {
      traverse.__redom_lifecycle = null;
    }

    traverse = traverse.parentNode;
  }
}

function hooksAreEmpty(hooks) {
  if (hooks == null) {
    return true;
  }
  for (const key in hooks) {
    if (hooks[key]) {
      return false;
    }
  }
  return true;
}
