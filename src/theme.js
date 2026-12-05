/*
 * Live CSS custom property themes.
 *
 * A theme keeps a map of local CSS variable overrides and an optional parent
 * theme. The effective value of a variable is the nearest local override
 * found on the theme chain. Themes are not bound to the DOM structure -
 * components attach to them explicitly through the template `.style()`
 * helper, and the theme pushes live updates without re-rendering.
 */

import { getTemplateEnd } from "./template/utils.js";

const VARIABLE_NAME_REGEXP = /^--[a-z][a-z0-9-]*$/;

const facades = new WeakSet();
const states = new WeakMap();

function isTheme(value) {
  return facades.has(value);
}

function stateOf(facade) {
  const state = states.get(facade);
  if (!state) throw TypeError("Theme was not created with createTheme()");
  return state;
}

/*
 * True when `ancestor` is the same theme as `theme` or one of its recursive
 * parents.
 */
function hasAncestor(theme, ancestor) {
  let current = theme;
  while (current) {
    if (current === ancestor) return true;
    current = current.parent;
  }
  return false;
}

/*
 * Validates a whole batch before anything is applied, so an invalid key or
 * value rejects the update atomically. `null` is a valid entry value - it
 * marks a local override for deletion.
 */
function assertPatch(patch) {
  if (patch === null || typeof patch !== "object" || Array.isArray(patch)) {
    throw TypeError("Theme patch must be an object of CSS custom properties");
  }

  for (const key of Object.keys(patch)) {
    if (!VARIABLE_NAME_REGEXP.test(key)) {
      throw TypeError(
        `Invalid CSS custom property name '${key}': expected '--' followed ` +
          "by a lowercase letter and only lowercase letters, digits or '-'",
      );
    }

    const value = patch[key];
    if (value !== null && (typeof value !== "string" || value.length === 0)) {
      throw TypeError(
        `Value of '${key}' must be a non-empty string or null (got ${
          value === undefined ? "undefined" : typeof value
        })`,
      );
    }
  }
}

function assertInitial(initial) {
  if (
    initial === null ||
    typeof initial !== "object" ||
    Array.isArray(initial)
  ) {
    throw TypeError("Theme initial value must be an object");
  }

  for (const key of Object.keys(initial)) {
    if (!VARIABLE_NAME_REGEXP.test(key)) {
      throw TypeError(
        `Invalid CSS custom property name '${key}': expected '--' followed ` +
          "by a lowercase letter and only lowercase letters, digits or '-'",
      );
    }

    const value = initial[key];
    if (typeof value !== "string" || value.length === 0) {
      throw TypeError(
        `Value of '${key}' must be a non-empty string (got ${typeof value})`,
      );
    }
  }
}

/* The subtree rooted at `state` (itself included), parents before children. */
function collectSubtree(state) {
  const result = [];
  const walk = (item) => {
    result.push(item);
    for (const child of item.children) walk(child);
  };
  walk(state);
  return result;
}

function recompute(state) {
  state.effective = new Map(state.parent ? state.parent.effective : null);

  for (const [key, value] of state.local) {
    state.effective.set(key, value);
  }

  for (const binding of state.bindings) {
    // Bindings keep a weak reference to their target - prune abandoned ones.
    if (!binding.target.deref()) {
      state.bindings.delete(binding);
      continue;
    }
    binding.flush();
  }
}

function serializeTheme(state) {
  const declarations = [];
  for (const [key, value] of state.effective) {
    declarations.push(`${key}: ${value};`);
  }
  return `:host{${declarations.join("")}}`;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

export default function createTheme(initial, parent = null) {
  assertInitial(initial);
  if (parent !== null && !isTheme(parent)) {
    throw TypeError("Theme parent must be created with createTheme() or null");
  }

  const local = new Map();
  for (const key of Object.keys(initial)) {
    local.set(key, initial[key]);
  }

  const state = {
    local,
    parent: null,
    children: new Set(),
    bindings: new Set(),
    effective: new Map(local),
  };

  const facade = Object.freeze({
    /*
     * Creates a live child theme. The child inherits every effective value
     * of this theme and may add its own local overrides on top.
     */
    fork(overrides = {}) {
      assertPatch(overrides);

      const child = createTheme({}, facade);
      /* `null` entries simply delete a not-yet-existing local override. */
      child.update(overrides);

      return child;
    },

    /*
     * Changes only the local overrides. A `null` value removes the local
     * override, so the parent value (if any) becomes effective again. Keys
     * absent from the patch are preserved. The whole batch is validated
     * before any change is made.
     */
    update(patch) {
      assertPatch(patch);

      for (const key of Object.keys(patch)) {
        const value = patch[key];
        if (value === null) state.local.delete(key);
        else state.local.set(key, value);
      }

      for (const item of collectSubtree(state)) recompute(item);

      return this;
    },

    /*
     * Swaps the inheritance source while keeping all local overrides.
     * Every descendant recomputes its effective values. Passing `null`
     * detaches the theme from its parent.
     */
    rebase(parentOrNull) {
      if (parentOrNull !== null && !isTheme(parentOrNull)) {
        throw TypeError(
          "Theme parent must be created with createTheme() or null",
        );
      }
      if (parentOrNull === facade) {
        throw Error("Cannot rebase a theme onto itself");
      }
      if (parentOrNull !== null) {
        const nextParentState = stateOf(parentOrNull);
        if (hasAncestor(nextParentState, state)) {
          throw Error(
            "Cannot rebase a theme onto one of its own descendants",
          );
        }
      }
      if (parentOrNull === state.parentFacade) return this;

      if (state.parent) state.parent.children.delete(state);

      state.parentFacade = parentOrNull;
      state.parent = parentOrNull ? stateOf(parentOrNull) : null;

      if (state.parent) state.parent.children.add(state);

      for (const item of collectSubtree(state)) recompute(item);

      return this;
    },
  });

  facades.add(facade);
  states.set(facade, state);

  state.parentFacade = parent;
  if (parent) {
    const parentState = stateOf(parent);
    parentState.children.add(state);
    state.parent = parentState;
    recompute(state);
  }

  return facade;
}

/* ------------------------------------------------------------------ */
/* Template engine integration                                         */
/* ------------------------------------------------------------------ */

export { isTheme };

function supportsConstructableSheets(target) {
  return (
    typeof globalThis.CSSStyleSheet === "function" &&
    target.adoptedStyleSheets !== undefined &&
    target.adoptedStyleSheets !== null
  );
}

/*
 * One live constructable stylesheet per theme per document. Every component
 * bound to the same theme inside the document shares it. Sheets are keyed by
 * theme objects - never by CSS text - so distinct themes never merge.
 */
const documentSheets = new WeakMap();

function getThemeSheet(state, doc) {
  let byDocument = documentSheets.get(state);
  if (!byDocument) {
    byDocument = new WeakMap();
    documentSheets.set(state, byDocument);
  }

  let entry = byDocument.get(doc);
  if (!entry) {
    entry = { sheet: new globalThis.CSSStyleSheet(), snapshot: null };
    byDocument.set(doc, entry);
  }

  return entry;
}

function sameEffectiveValues(snapshot, effective) {
  if (!snapshot || snapshot.size !== effective.size) return false;
  for (const [key, value] of effective) {
    if (snapshot.get(key) !== value) return false;
  }
  return true;
}

/*
 * Writes the current effective values into the theme's live sheet. Uses the
 * CSSOM (setProperty) so malformed values are handled exactly like browser
 * CSS variables. Returns false when no effective value changed, so a
 * shadowed parent update never rewrites the untouched resource.
 */
function syncThemeSheet(state, target) {
  const doc = target.ownerDocument || globalThis.document;
  const entry = getThemeSheet(state, doc);

  if (sameEffectiveValues(entry.snapshot, state.effective)) return false;
  entry.snapshot = new Map(state.effective);

  const sheet = entry.sheet;
  sheet.replaceSync("");

  if (state.effective.size > 0) {
    sheet.insertRule(":host {}", 0);
    const rule = sheet.cssRules[0];
    for (const [key, value] of state.effective) {
      rule.style.setProperty(key, value);
    }
  }

  return true;
}

function detachThemeResource(target, binding) {
  if (binding.sheet) {
    if (supportsConstructableSheets(target)) {
      target.adoptedStyleSheets = target.adoptedStyleSheets.filter(
        (sheet) => sheet !== binding.sheet,
      );
    }
    binding.sheet = null;
    return;
  }

  if (binding.styleEl && binding.styleEl.parentNode) {
    binding.styleEl.parentNode.removeChild(binding.styleEl);
  }
}

/*
 * Shadow roots and elements take the `<style>` element directly; nested
 * templates rendered at a text-node marker anchor it to the end of the
 * rendered fragment instead.
 */
function insertStyleElement(target, styleEl) {
  if (target.nodeType === globalThis.Node.TEXT_NODE) {
    const anchor = getTemplateEnd(target);
    anchor.parentNode.insertBefore(styleEl, anchor.nextSibling);
  } else {
    target.appendChild(styleEl);
  }
}

function attachThemeResource(binding, target) {
  if (supportsConstructableSheets(target)) {
    syncThemeSheet(binding.state, target);
    const { sheet } = getThemeSheet(
      binding.state,
      target.ownerDocument || globalThis.document,
    );
    binding.sheet = sheet;
    binding.styleEl = null;

    if (!target.adoptedStyleSheets.includes(sheet)) {
      target.adoptedStyleSheets = [...target.adoptedStyleSheets, sheet];
    }
    return;
  }

  binding.sheet = null;
  if (!binding.styleEl) {
    binding.styleEl = globalThis.document.createElement("style");
    binding.styleEl.setAttribute("data-hybrids-theme", "");
  }

  if (!sameEffectiveValues(binding.lastSnapshot, binding.state.effective)) {
    binding.styleEl.textContent = serializeTheme(binding.state);
    binding.lastSnapshot = new Map(binding.state.effective);
  }

  if (binding.styleEl.parentNode === null) {
    insertStyleElement(target, binding.styleEl);
  }
}

/*
 * Attaches a template target (shadow root or element) to a theme. The theme
 * pushes live updates through `binding.flush()`; connect/disconnect and
 * theme switches are driven by the template engine.
 */
export function bindTheme(themeFacade, target) {
  if (!isTheme(themeFacade)) {
    throw TypeError(
      "Theme argument of .style() must be created with createTheme()",
    );
  }

  const state = stateOf(themeFacade);

  const binding = {
    themeFacade,
    state,
    target: new WeakRef(target),
    sheet: null,
    styleEl: null,
    lastSnapshot: null,
    connected: target.isConnected,

    flush() {
      const node = binding.target.deref();
      if (!node || !binding.connected) return;

      if (binding.sheet) {
        syncThemeSheet(binding.state, node);
        return;
      }

      if (
        binding.styleEl &&
        !sameEffectiveValues(binding.lastSnapshot, binding.state.effective)
      ) {
        binding.styleEl.textContent = serializeTheme(binding.state);
        binding.lastSnapshot = new Map(binding.state.effective);
      }
    },

    connect() {
      const node = binding.target.deref();
      if (!node || binding.connected) return;
      binding.connected = true;
      attachThemeResource(binding, node);
    },

    disconnect() {
      const node = binding.target.deref();
      binding.connected = false;
      if (node) detachThemeResource(node, binding);
    },

    switchTheme(nextFacade) {
      const node = binding.target.deref();
      if (!node) return;

      detachThemeResource(node, binding);
      binding.state.bindings.delete(binding);

      binding.themeFacade = nextFacade;
      binding.state = stateOf(nextFacade);
      binding.state.bindings.add(binding);

      if (binding.connected) attachThemeResource(binding, node);
    },

    dispose() {
      const node = binding.target.deref();
      binding.state.bindings.delete(binding);
      if (node) detachThemeResource(node, binding);
    },
  };

  state.bindings.add(binding);
  if (binding.connected) attachThemeResource(binding, target);

  return binding;
}
