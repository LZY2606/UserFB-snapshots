/* global Node, ShadowRoot */

import { getEl } from "./util.js";
import { doUnmount } from "./unmount.js";
import {
  getFragmentContainer,
  getFragmentParent,
  getFragmentRange,
} from "./fragment.js";

const hookNames = ["onmount", "onremount", "onunmount"];
const shadowRootAvailable =
  typeof window !== "undefined" && "ShadowRoot" in window;

export function mount(parent, _child, before, replace) {
  let child = _child;
  let parentEl = getEl(parent);
  const childEl = getEl(child);

  const parentFragment = parentEl.__redom_fragment;

  if (parentFragment) {
    // mounting into a Fragment: operate on the node currently
    // holding the fragment range and stay inside its markers
    parentEl = getFragmentParent(parentFragment);
  }

  if (child === childEl && childEl.__redom_view) {
    // try to look up the view if not provided
    child = childEl.__redom_view;
  }

  if (child !== childEl) {
    childEl.__redom_view = child;
  }

  const wasMounted = childEl.__redom_mounted;
  const oldParent = childEl.parentNode;
  const childFragment = childEl.__redom_fragment;

  if (childFragment) {
    // a Fragment mounts as its whole contiguous range
    const nodes = getFragmentRange(childFragment);
    const beforeEl =
      before != null
        ? getEl(before)
        : parentFragment
          ? parentFragment._end
          : null;

    if (wasMounted && oldParent !== parentEl) {
      for (const node of nodes) {
        doUnmount(getView(node), node, oldParent);
      }
    }

    for (const node of nodes) {
      parentEl.insertBefore(node, beforeEl);
    }

    if (replace && beforeEl) {
      removeReplaced(parentEl, beforeEl);
    }

    for (const node of nodes) {
      doMount(getView(node), node, parentEl, oldParent);
    }

    return child;
  }

  if (wasMounted && oldParent !== parentEl) {
    doUnmount(child, childEl, oldParent);
  }

  if (before != null) {
    const beforeEl = getEl(before);

    if (replace) {
      if (beforeEl.__redom_fragment) {
        parentEl.insertBefore(childEl, beforeEl);
        removeReplaced(parentEl, beforeEl);
      } else {
        if (beforeEl.__redom_mounted) {
          trigger(beforeEl, "onunmount");
        }

        parentEl.replaceChild(childEl, beforeEl);
      }
    } else {
      parentEl.insertBefore(childEl, beforeEl);
    }
  } else if (parentFragment) {
    parentEl.insertBefore(childEl, parentFragment._end);
  } else {
    parentEl.appendChild(childEl);
  }

  doMount(child, childEl, parentEl, oldParent);

  return child;
}

function getView(node) {
  return node.__redom_view || node;
}

// remove the node a `replace` mount swapped out, unmounting a whole
// fragment range when the swapped out child is a Fragment
function removeReplaced(parentEl, beforeEl) {
  const beforeFragment = beforeEl.__redom_fragment;

  if (beforeFragment) {
    const nodes = getFragmentRange(beforeFragment);
    const container = getFragmentContainer(beforeFragment);

    for (const node of nodes) {
      doUnmount(getView(node), node, parentEl);
    }

    for (const node of nodes) {
      container.appendChild(node);
    }

    return;
  }

  if (beforeEl.__redom_mounted) {
    trigger(beforeEl, "onunmount");
  }

  parentEl.removeChild(beforeEl);
}

export function trigger(el, eventName) {
  if (eventName === "onmount" || eventName === "onremount") {
    el.__redom_mounted = true;
  } else if (eventName === "onunmount") {
    el.__redom_mounted = false;
  }

  const hooks = el.__redom_lifecycle;

  if (!hooks) {
    return;
  }

  const view = el.__redom_view;
  let hookCount = 0;

  view?.[eventName]?.();

  for (const hook in hooks) {
    if (hook) {
      hookCount++;
    }
  }

  if (hookCount) {
    let traverse = el.firstChild;

    while (traverse) {
      const next = traverse.nextSibling;

      trigger(traverse, eventName);

      traverse = next;
    }
  }
}

function doMount(child, childEl, parentEl, oldParent) {
  if (!childEl.__redom_lifecycle) {
    childEl.__redom_lifecycle = {};
  }

  const hooks = childEl.__redom_lifecycle;
  const remount = parentEl === oldParent;
  let hooksFound = false;

  for (const hookName of hookNames) {
    if (!remount) {
      // if already mounted, skip this phase
      if (child !== childEl) {
        // only Views can have lifecycle events
        if (hookName in child) {
          hooks[hookName] = (hooks[hookName] || 0) + 1;
        }
      }
    }
    if (hooks[hookName]) {
      hooksFound = true;
    }
  }

  if (!hooksFound) {
    childEl.__redom_lifecycle = {};
    return;
  }

  let traverse = parentEl;
  let triggered = false;

  if (remount || traverse?.__redom_mounted) {
    trigger(childEl, remount ? "onremount" : "onmount");
    triggered = true;
  }

  while (traverse) {
    const parent = traverse.parentNode;

    if (!traverse.__redom_lifecycle) {
      traverse.__redom_lifecycle = {};
    }

    const parentHooks = traverse.__redom_lifecycle;

    for (const hook in hooks) {
      parentHooks[hook] = (parentHooks[hook] || 0) + hooks[hook];
    }

    if (triggered) {
      break;
    }
    if (
      traverse.nodeType === Node.DOCUMENT_NODE ||
      (shadowRootAvailable && traverse instanceof ShadowRoot) ||
      parent?.__redom_mounted
    ) {
      trigger(traverse, remount ? "onremount" : "onmount");
      triggered = true;
    }
    traverse = parent;
  }
}
