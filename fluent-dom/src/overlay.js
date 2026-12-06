/* eslint no-console: ["error", {allow: ["warn"]}] */
/* global console */

// Match the opening angle bracket (<) in HTML tags, and HTML entities like
// &amp;, &#0038;, &#x0026;.
const reOverlay = /<|&#?\w+;/;

/**
 * Elements allowed in translations even if they are not present in the source
 * HTML. They are text-level elements as defined by the HTML5 spec:
 * https://www.w3.org/TR/html5/text-level-semantics.html with the exception of:
 *
 *   - a - because we don't allow href on it anyways,
 *   - ruby, rt, rp - because we don't allow nested elements to be inserted.
 */
const TEXT_LEVEL_ELEMENTS = {
  "http://www.w3.org/1999/xhtml": [
    "em",
    "strong",
    "small",
    "s",
    "cite",
    "q",
    "dfn",
    "abbr",
    "data",
    "time",
    "code",
    "var",
    "samp",
    "kbd",
    "sub",
    "sup",
    "i",
    "b",
    "u",
    "mark",
    "bdi",
    "bdo",
    "span",
    "br",
    "wbr",
  ],
};

const LOCALIZABLE_ATTRIBUTES = {
  "http://www.w3.org/1999/xhtml": {
    global: ["title", "aria-description", "aria-label", "aria-valuetext"],
    a: ["download"],
    area: ["download", "alt"],
    // value is special-cased in isAttrNameLocalizable
    input: ["alt", "placeholder"],
    menuitem: ["label"],
    menu: ["label"],
    optgroup: ["label"],
    option: ["label"],
    track: ["label"],
    img: ["alt"],
    textarea: ["placeholder"],
    th: ["abbr"],
  },
  "http://www.mozilla.org/keymaster/gatekeeper/there.is.only.xul": {
    global: [
      "accesskey",
      "aria-label",
      "aria-valuetext",
      "label",
      "title",
      "tooltiptext",
    ],
    description: ["value"],
    key: ["key", "keycode"],
    label: ["value"],
    textbox: ["placeholder", "value"],
  },
};

/**
 * Translate an element.
 *
 * Translate the element's text content and attributes. Some HTML markup is
 * allowed in the translation. The element's children with the data-l10n-name
 * attribute will be treated as arguments to the translation. If the
 * translation defines the same children, their attributes and text contents
 * will be used for translating the matching source child.
 *
 * When `options.preserveNamed` is true, named source controls matched by the
 * translation are reused in place (never cloned), their listeners and own
 * state are preserved, name scopes are established from the DOM at the start
 * of the call and attribute contributions are tracked per call root and
 * original node identity. Omitting the option (or passing a falsy value)
 * keeps the original clone-and-overlay behavior.
 *
 * @param   {Element} element
 * @param   {Object}  translation
 * @param   {Object}  [options]
 * @param   {boolean} [options.preserveNamed]
 * @private
 */
export default function translateElement(element, translation, options) {
  if (options && options.preserveNamed === true) {
    return translateElementPreserved(element, translation);
  }

  return translateElementLegacy(element, translation);
}

/**
 * Original clone-and-shallow-overlay translation behavior.
 *
 * @param   {Element} element
 * @param   {Object} translation
 * @private
 */
function translateElementLegacy(element, translation) {
  const { value } = translation;

  if (typeof value === "string") {
    if (
      element.localName === "title" &&
      element.namespaceURI === "http://www.w3.org/1999/xhtml"
    ) {
      // A special case for the HTML title element whose content must be text.
      element.textContent = value;
    } else if (!reOverlay.test(value)) {
      // If the translation doesn't contain any markup skip the overlay logic.
      element.textContent = value;
    } else {
      // Else parse the translation's HTML using an inert template element,
      // sanitize it and replace the element's content.
      const templateElement = element.ownerDocument.createElementNS(
        "http://www.w3.org/1999/xhtml",
        "template"
      );
      templateElement.innerHTML = value;
      overlayChildNodes(templateElement.content, element);
    }
  }

  // Even if the translation doesn't define any localizable attributes, run
  // overlayAttributes to remove any localizable attributes set by previous
  // translations.
  overlayAttributes(translation, element);
}

/**
 * Replace child nodes of an element with child nodes of another element.
 *
 * The contents of the target element will be cleared and fully replaced with
 * sanitized contents of the source element.
 *
 * @param {DocumentFragment} fromFragment - The source of children to overlay.
 * @param {Element} toElement - The target of the overlay.
 * @private
 */
function overlayChildNodes(fromFragment, toElement) {
  for (const childNode of fromFragment.childNodes) {
    if (childNode.nodeType === childNode.TEXT_NODE) {
      // Keep the translated text node.
      continue;
    }

    if (childNode.hasAttribute("data-l10n-name")) {
      const sanitized = getNodeForNamedElement(toElement, childNode);
      fromFragment.replaceChild(sanitized, childNode);
      continue;
    }

    if (isElementAllowed(childNode)) {
      const sanitized = createSanitizedElement(childNode);
      fromFragment.replaceChild(sanitized, childNode);
      continue;
    }

    console.warn(
      `An element of forbidden type "${childNode.localName}" was found in ` +
        "the translation. Only safe text-level elements and elements with " +
        "data-l10n-name are allowed."
    );

    // If all else fails, replace the element with its text content.
    fromFragment.replaceChild(
      createTextNodeFromTextContent(childNode),
      childNode
    );
  }

  toElement.textContent = "";
  toElement.appendChild(fromFragment);
}

function hasAttribute(attributes, name) {
  if (!attributes) {
    return false;
  }
  for (let attr of attributes) {
    if (attr.name === name) {
      return true;
    }
  }
  return false;
}

/**
 * Transplant localizable attributes of an element to another element.
 *
 * Any localizable attributes already set on the target element will be
 * cleared.
 *
 * @param   {Element|Object} fromElement - The source of child nodes to overlay.
 * @param   {Element} toElement - The target of the overlay.
 * @private
 */
function overlayAttributes(fromElement, toElement) {
  const explicitlyAllowed = toElement.hasAttribute("data-l10n-attrs")
    ? toElement
        .getAttribute("data-l10n-attrs")
        .split(",")
        .map(i => i.trim())
    : null;

  // Remove existing localizable attributes if they
  // will not be used in the new translation.
  for (const attr of Array.from(toElement.attributes)) {
    if (
      isAttrNameLocalizable(attr.name, toElement, explicitlyAllowed) &&
      !hasAttribute(fromElement.attributes, attr.name)
    ) {
      toElement.removeAttribute(attr.name);
    }
  }

  // fromElement might be a {value, attributes} object as returned by
  // Localization.messageFromBundle. In which case attributes may be null to
  // save GC cycles.
  if (!fromElement.attributes) {
    return;
  }

  // Set localizable attributes.
  for (const attr of Array.from(fromElement.attributes)) {
    if (
      isAttrNameLocalizable(attr.name, toElement, explicitlyAllowed) &&
      toElement.getAttribute(attr.name) !== attr.value
    ) {
      toElement.setAttribute(attr.name, attr.value);
    }
  }
}

/**
 * Sanitize a child element created by the translation.
 *
 * Try to find a corresponding child in sourceElement and use it as the base
 * for the sanitization. This will preserve functional attribtues defined on
 * the child element in the source HTML.
 *
 * @param   {Element} sourceElement - The source for data-l10n-name lookups.
 * @param   {Element} translatedChild - The translated child to be sanitized.
 * @returns {Element}
 * @private
 */
function getNodeForNamedElement(sourceElement, translatedChild) {
  const childName = translatedChild.getAttribute("data-l10n-name");
  const sourceChild = sourceElement.querySelector(
    `[data-l10n-name="${childName}"]`
  );

  if (!sourceChild) {
    console.warn(`An element named "${childName}" wasn't found in the source.`);
    return createTextNodeFromTextContent(translatedChild);
  }

  if (sourceChild.localName !== translatedChild.localName) {
    console.warn(
      `An element named "${childName}" was found in the translation ` +
        `but its type ${translatedChild.localName} didn't match the ` +
        `element found in the source (${sourceChild.localName}).`
    );
    return createTextNodeFromTextContent(translatedChild);
  }

  // Remove it from sourceElement so that the translation cannot use
  // the same reference name again.
  sourceElement.removeChild(sourceChild);
  // We can't currently guarantee that a translation won't remove
  // sourceChild from the element completely, which could break the app if
  // it relies on an event handler attached to the sourceChild. Let's make
  // this limitation explicit for now by breaking the identitiy of the
  // sourceChild by cloning it. This will destroy all event handlers
  // attached to sourceChild via addEventListener and via on<name>
  // properties.
  const clone = sourceChild.cloneNode(false);
  return shallowPopulateUsing(translatedChild, clone);
}

/**
 * Sanitize an allowed element.
 *
 * Text-level elements allowed in translations may only use safe attributes
 * and will have any nested markup stripped to text content.
 *
 * @param   {Element} element - The element to be sanitized.
 * @returns {Element}
 * @private
 */
function createSanitizedElement(element) {
  // Start with an empty element of the same type to remove nested children
  // and non-localizable attributes defined by the translation.
  const clone = element.ownerDocument.createElement(element.localName);
  return shallowPopulateUsing(element, clone);
}

/**
 * Convert an element to a text node.
 *
 * @param   {Element} element - The element to be sanitized.
 * @returns {Node}
 * @private
 */
function createTextNodeFromTextContent(element) {
  return element.ownerDocument.createTextNode(element.textContent);
}

/**
 * Check if element is allowed in the translation.
 *
 * This method is used by the sanitizer when the translation markup contains
 * an element which is not present in the source code.
 *
 * @param   {Element} element
 * @returns {boolean}
 * @private
 */
function isElementAllowed(element) {
  const allowed = TEXT_LEVEL_ELEMENTS[element.namespaceURI];
  return allowed && allowed.includes(element.localName);
}

/**
 * Check if attribute is allowed for the given element.
 *
 * This method is used by the sanitizer when the translation markup contains
 * DOM attributes, or when the translation has traits which map to DOM
 * attributes.
 *
 * `explicitlyAllowed` can be passed as a list of attributes explicitly
 * allowed on this element.
 *
 * @param   {string}         name
 * @param   {Element}        element
 * @param   {Array}          explicitlyAllowed
 * @returns {boolean}
 * @private
 */
function isAttrNameLocalizable(name, element, explicitlyAllowed = null) {
  if (explicitlyAllowed && explicitlyAllowed.includes(name)) {
    return true;
  }

  const allowed = LOCALIZABLE_ATTRIBUTES[element.namespaceURI];
  if (!allowed) {
    return false;
  }

  const attrName = name.toLowerCase();
  const elemName = element.localName;

  // Is it a globally safe attribute?
  if (allowed.global.includes(attrName)) {
    return true;
  }

  // Are there no allowed attributes for this element?
  if (!allowed[elemName]) {
    return false;
  }

  // Is it allowed on this element?
  if (allowed[elemName].includes(attrName)) {
    return true;
  }

  // Special case for value on HTML inputs with type button, reset, submit
  if (
    element.namespaceURI === "http://www.w3.org/1999/xhtml" &&
    elemName === "input" &&
    attrName === "value"
  ) {
    const type = element.type.toLowerCase();
    if (type === "submit" || type === "button" || type === "reset") {
      return true;
    }
  }

  return false;
}

/**
 * Helper to set textContent and localizable attributes on an element.
 *
 * @param   {Element} fromElement
 * @param   {Element} toElement
 * @returns {Element}
 * @private
 */
function shallowPopulateUsing(fromElement, toElement) {
  toElement.textContent = fromElement.textContent;
  overlayAttributes(fromElement, toElement);
  return toElement;
}

/* ------------------------------------------------------------------------- */
/* preserveNamed mode                                                         */
/* ------------------------------------------------------------------------- */

const DATA_L10N_NAME_ATTR = "data-l10n-name";
const DATA_L10N_ID_ATTR = "data-l10n-id";
const XHTML_NAMESPACE = "http://www.w3.org/1999/xhtml";

const TEXT_NODE_TYPE = 3;

/**
 * Application-owned attribute baselines and the last value synthesized by
 * localization for every tracked `(node, attribute)` pair. WeakMaps keyed by
 * the exact original node identity ensure that two nodes carrying the same
 * `data-l10n-name` never share records.
 *
 * @type {WeakMap<Element, Map<string, {base: string|null, last: string|null}>>}
 */
const attributeBaselines = new WeakMap();

/**
 * Active attribute contributions indexed by target node and attribute name,
 * then by the call root that made the contribution. This is the inverse index
 * used to synthesize the winning value across layered translation roots.
 *
 * @type {WeakMap<Element, Map<string, Map<Element, {value: string, rank: number}>>>}
 */
const contributionsByNode = new WeakMap();

/**
 * The most recent contribution record produced by each call root:
 * target node -> attribute name -> contribution. Replacing a call root's
 * record releases all of its previous contributions in one step.
 *
 * @type {WeakMap<Element, Map<Element, Map<string, {value: string, rank: number}>>>}
 */
const contributionsByRoot = new WeakMap();

/**
 * Translate an element while preserving the identity of matched named nodes.
 *
 * Unlike the legacy path, source nodes matched by `data-l10n-name` are moved
 * into the result directly (no clone), their subtrees are translated
 * recursively within the name scope they own, and attribute writes are routed
 * through the ownership/layering ledger below.
 *
 * @param   {Element} element
 * @param   {Object}  translation
 * @private
 */
function translateElementPreserved(element, translation) {
  const value = translation ? translation.value : undefined;
  const messageAttributes = translation ? translation.attributes : null;

  // Name relationships are snapshot from the DOM as it exists at the start
  // of this call, before any node is moved or removed.
  const index = buildNameScopes(element);
  const context = {
    root: element,
    scopes: index.scopes,
    depths: index.depths,
    // Fresh contribution record for this call root: target node ->
    // attribute name -> { value, rank }.
    contributions: new Map(),
  };

  if (typeof value === "string") {
    if (
      element.localName === "title" &&
      element.namespaceURI === XHTML_NAMESPACE
    ) {
      // A special case for the HTML title element whose content must be text.
      element.textContent = value;
    } else if (!reOverlay.test(value)) {
      // If the translation doesn't contain any markup skip the overlay logic.
      element.textContent = value;
    } else {
      overlayPreservedValue(element, value, context);
    }
  }
  // A null/undefined value leaves the node's content untouched; attribute
  // contributions are still reconciled below so omitted traits are released.

  collectRootAttributeContributions(element, messageAttributes, context);
  commitRootContributions(element, context.contributions);
}

/**
 * Build the naming scopes for one translation call.
 *
 * A named element belongs to the scope of its nearest named ancestor, or to
 * the call root when it has no named ancestor. Nameless wrappers do not open
 * a scope. Within each scope source names are unique and compared as full
 * strings. The returned depth map records the DOM distance of every named
 * source node from the call root, used as the layer priority rank.
 *
 * @param   {Element} root
 * @returns {{scopes: Map<Element, Map<string, Element>>, depths: Map<Element, number>}}
 * @private
 */
function buildNameScopes(root) {
  /** @type {Map<Element, Map<string, Element>>} */
  const scopes = new Map();
  /** @type {Map<Element, number>} */
  const depths = new Map();
  scopes.set(root, new Map());

  const rootIsNamed = root.hasAttribute(DATA_L10N_NAME_ATTR);

  const walk = (parent, nearestNamed, depth) => {
    const children = parent.childNodes;
    for (let i = 0; i < children.length; i++) {
      const child = children[i];
      if (child.nodeType !== 1 /* ELEMENT_NODE */) {
        continue;
      }

      const childDepth = depth + 1;
      if (child.hasAttribute(DATA_L10N_NAME_ATTR)) {
        // Every named element owns a scope for its named descendants.
        if (!scopes.has(child)) {
          scopes.set(child, new Map());
        }
        const ownerScope = scopes.get(nearestNamed || root);
        ownerScope.set(child.getAttribute(DATA_L10N_NAME_ATTR), child);
        depths.set(child, childDepth);
        walk(child, child, childDepth);
      } else {
        // Nameless wrappers are transparent to scope membership.
        walk(child, nearestNamed, childDepth);
      }
    }
  };

  walk(root, rootIsNamed ? root : null, 0);
  return { scopes, depths };
}

/**
 * Parse the translated value and rebuild the call root's content from the
 * processed translation nodes, reusing matched original nodes.
 *
 * The processed nodes are assembled in a fresh fragment first; matched source
 * nodes are explicitly removed from the live tree (which unlinks them cleanly
 * in the bundled DOM implementation) before being placed. The root is then
 * cleared and the fragment is appended in one bulk move, mirroring the proven
 * fragment-overlay mutation pattern.
 *
 * @param   {Element} root
 * @param   {string}  value
 * @param   {Object}  context
 * @private
 */
function overlayPreservedValue(root, value, context) {
  const templateElement = root.ownerDocument.createElementNS(
    XHTML_NAMESPACE,
    "template"
  );
  templateElement.innerHTML = value;
  const fragment = templateElement.content || templateElement;
  const rootScope = context.scopes.get(root);

  const resultFragment = root.ownerDocument.createDocumentFragment();
  populateContainer(
    resultFragment,
    Array.from(fragment.childNodes),
    rootScope,
    context
  );

  // Replace the root's old content with the assembled fragment. Reused nodes
  // were already removed from the tree when their reference was consumed;
  // remaining old children (unreferenced nodes) are removed through the clean
  // removeChild path so the bundled DOM's linked-list and NodeList child
  // representations stay consistent.
  replaceAllChildren(root, resultFragment);
}

/**
 * Replace every child of `element` with the nodes of `fragment`.
 *
 * Existing children are removed one by one through `removeChild` (which
 * unlinks the DOM implementation's sibling list and cached NodeList), then
 * the fragment is appended in one bulk move. Using `textContent = ""` here
 * would detach nodes without unlinking their sibling pointers; reusing those
 * exact nodes afterwards can leave traversal inconsistent in the bundled
 * Domino implementation.
 *
 * @param   {Element}         element
 * @param   {DocumentFragment} fragment
 * @private
 */
function replaceAllChildren(element, fragment) {
  while (element.firstChild) {
    element.removeChild(element.firstChild);
  }
  element.appendChild(fragment);
}

/**
 * Append processed translation children into `container`.
 *
 * @param   {Node}                 container
 * @param   {Array<Node>}          translatedChildren
 * @param   {Map<string, Element>} scope - The scope currently in effect.
 * @param   {Object}               context
 * @private
 */
function populateContainer(container, translatedChildren, scope, context) {
  for (const child of translatedChildren) {
    container.appendChild(processTranslationChild(child, scope, context));
  }
}

/**
 * Process one child node of a translated markup fragment.
 *
 * @param   {Node}    node
 * @param   {Map<string, Element>} scope - The scope currently in effect.
 * @param   {Object} context
 * @returns {Node} The node to insert into the result.
 * @private
 */
function processTranslationChild(node, scope, context) {
  if (node.nodeType === TEXT_NODE_TYPE) {
    // Keep the translated text node as-is.
    return node;
  }

  if (node.hasAttribute(DATA_L10N_NAME_ATTR)) {
    return processNamedTranslationChild(node, scope, context);
  }

  if (isElementAllowed(node)) {
    return processAllowedTranslationChild(node, scope, context);
  }

  console.warn(
    `An element of forbidden type "${node.localName}" was found in ` +
      "the translation. Only safe text-level elements and elements with " +
      "data-l10n-name are allowed."
  );

  // A disallowed unnamed subtree degrades to its text content; named
  // descendants inside it must not be extracted.
  return node.ownerDocument.createTextNode(node.textContent);
}

/**
 * Resolve a named translation element against the current scope and, on a
 * successful type-matched reference, consume it and reuse the source node.
 *
 * @param   {Element} translated
 * @param   {Map<string, Element>} scope
 * @param   {Object} context
 * @returns {Node}
 * @private
 */
function processNamedTranslationChild(translated, scope, context) {
  const name = translated.getAttribute(DATA_L10N_NAME_ATTR);
  const source = scope ? scope.get(name) : undefined;

  if (!source) {
    console.warn(`An element named "${name}" wasn't found in the source.`);
    // The whole rejected subtree becomes plain text; no nested named
    // references are extracted from it.
    return translated.ownerDocument.createTextNode(translated.textContent);
  }

  if (
    source.localName !== translated.localName ||
    source.namespaceURI !== translated.namespaceURI
  ) {
    console.warn(
      `An element named "${name}" was found in the translation ` +
        `but its type ${translated.localName} didn't match the ` +
        `element found in the source (${source.localName}).`
    );
    return translated.ownerDocument.createTextNode(translated.textContent);
  }

  // Consume this reference so a repeated name in the same call cannot reuse
  // the same original node.
  scope.delete(name);

  // Detach the original node cleanly. This preserves node identity, listeners
  // and the control's own state while making it safe to relocate into the
  // result fragment.
  if (source.parentNode) {
    source.remove();
  }

  recordElementAttributeContributions(
    source,
    translated,
    context,
    context.depths.get(source) ?? 0
  );

  // A named control that carries data-l10n-id is an independent localization
  // sub-root. The outer call may match, relocate and contribute attributes to
  // the original node, but it must not translate its content or search its
  // named descendants; that work belongs to the sub-root's own call.
  if (source.hasAttribute(DATA_L10N_ID_ATTR)) {
    return source;
  }

  // Recursively translate the ORIGINAL element's subtree using the scope owned
  // by that named source element. The processed children are assembled in a
  // fresh fragment first (nested matched nodes are cleanly detached while the
  // old subtree is still intact), then the original node's old content is
  // replaced with that fragment - the node itself keeps its identity. Nameless
  // wrappers inside the translated markup keep using this same scope.
  const sourceScope = context.scopes.get(source) || new Map();
  const subFragment = source.ownerDocument.createDocumentFragment();
  populateContainer(
    subFragment,
    Array.from(translated.childNodes),
    sourceScope,
    context
  );
  replaceAllChildren(source, subFragment);

  return source;
}

/**
 * Process an allowed unnamed text-level wrapper.
 *
 * A normal safe wrapper always becomes a freshly created clean element; only
 * the already-allowed attributes are copied onto it. Its children are
 * processed recursively so nested allowed wrappers and named references are
 * preserved instead of being flattened to text.
 *
 * @param   {Element} translated
 * @param   {Map<string, Element>} scope
 * @param   {Object} context
 * @returns {Element}
 * @private
 */
function processAllowedTranslationChild(translated, scope, context) {
  const clean = translated.ownerDocument.createElement(translated.localName);
  // Copy sanitized localizable attributes from the translation markup. The
  // clean element has no data-l10n-attrs authorization of its own.
  overlayAttributes(translated, clean);

  populateContainer(
    clean,
    Array.from(translated.childNodes),
    scope,
    context
  );

  return clean;
}

/**
 * Record this call root's attribute contributions for the call root itself
 * from the translation message's `attributes` array.
 *
 * @param   {Element} root
 * @param   {Array<{name: string, value: string}>|null} messageAttributes
 * @param   {Object} context
 * @private
 */
function collectRootAttributeContributions(root, messageAttributes, context) {
  if (!messageAttributes) {
    return;
  }

  const explicitlyAllowed = getExplicitlyAllowedAttributes(root);
  let targetMap = context.contributions.get(root);
  if (!targetMap) {
    targetMap = new Map();
    context.contributions.set(root, targetMap);
  }

  for (const attr of messageAttributes) {
    if (isAttrNameLocalizable(attr.name, root, explicitlyAllowed)) {
      // The call root acting as its own localization root has top priority.
      targetMap.set(attr.name, { value: attr.value, rank: 0 });
    }
  }
}

/**
 * Record attribute contributions offered by a named translation element onto
 * the matched original node, applying the same allow rules and
 * `data-l10n-attrs` authorization as the legacy path.
 *
 * @param   {Element} target
 * @param   {Element} translatedElement
 * @param   {Object}  context
 * @param   {number}  rank - DOM distance from this call root to the target.
 * @private
 */
function recordElementAttributeContributions(
  target,
  translatedElement,
  context,
  rank
) {
  const explicitlyAllowed = getExplicitlyAllowedAttributes(target);
  let targetMap = context.contributions.get(target);
  if (!targetMap) {
    targetMap = new Map();
    context.contributions.set(target, targetMap);
  }

  for (const attr of Array.from(translatedElement.attributes)) {
    if (isAttrNameLocalizable(attr.name, target, explicitlyAllowed)) {
      targetMap.set(attr.name, { value: attr.value, rank });
    }
  }
}

/**
 * Parse the `data-l10n-attrs` authorization list of an element.
 *
 * @param   {Element} element
 * @returns {Array<string>|null}
 * @private
 */
function getExplicitlyAllowedAttributes(element) {
  if (!element.hasAttribute("data-l10n-attrs")) {
    return null;
  }
  return element
    .getAttribute("data-l10n-attrs")
    .split(",")
    .map(name => name.trim());
}

/**
 * Replace all of one call root's previous attribute contributions with the
 * fresh record, detect application-side value changes, and re-synthesize the
 * affected attributes with layered priority.
 *
 * @param   {Element} callRoot
 * @param   {Map<Element, Map<string, {value: string, rank: number}>>} fresh
 * @private
 */
function commitRootContributions(callRoot, fresh) {
  const old = contributionsByRoot.get(callRoot);
  const affected = new Map();

  collectAffectedAttributes(old, affected);
  collectAffectedAttributes(fresh, affected);

  // Remove this root's previous entries from the per-node inverse index.
  if (old) {
    for (const [target, attrs] of old) {
      const byNode = contributionsByNode.get(target);
      if (!byNode) {
        continue;
      }
      for (const attrName of attrs.keys()) {
        const byRoot = byNode.get(attrName);
        if (byRoot) {
          byRoot.delete(callRoot);
        }
      }
    }
  }

  // Before any synthesis write in this call, reconcile application baselines
  // against the last value localization wrote. This is what prevents
  // localization's own intermediate writes from being mistaken for app edits.
  for (const [target, attrNames] of affected) {
    for (const attrName of attrNames) {
      detectApplicationAttributeChange(target, attrName);
    }
  }

  // Install the new contribution record.
  for (const [target, attrs] of fresh) {
    let byNode = contributionsByNode.get(target);
    if (!byNode) {
      byNode = new Map();
      contributionsByNode.set(target, byNode);
    }
    for (const [attrName, contribution] of attrs) {
      let byRoot = byNode.get(attrName);
      if (!byRoot) {
        byRoot = new Map();
        byNode.set(attrName, byRoot);
      }
      byRoot.set(callRoot, contribution);
    }
  }

  contributionsByRoot.set(callRoot, fresh);

  // Re-synthesize every attribute touched by the replacement.
  for (const [target, attrNames] of affected) {
    for (const attrName of attrNames) {
      synthesizeAttribute(target, attrName);
    }
  }
}

/**
 * Add every `(target, attribute)` pair present in a root contribution record
 * to the affected map.
 *
 * @param   {Map<Element, Map<string, *>>|undefined} rootRecord
 * @param   {Map<Element, Set<string>>} affected
 * @private
 */
function collectAffectedAttributes(rootRecord, affected) {
  if (!rootRecord) {
    return;
  }
  for (const [target, attrs] of rootRecord) {
    let attrNames = affected.get(target);
    if (!attrNames) {
      attrNames = new Set();
      affected.set(target, attrNames);
    }
    for (const attrName of attrs.keys()) {
      attrNames.add(attrName);
    }
  }
}

/**
 * Capture the application baseline for an attribute on an exact node.
 *
 * The first time localization overwrites an attribute, the current DOM value
 * (including the absence of the attribute) is saved as the application bottom
 * value. On later calls, if the DOM value differs from the last value
 * localization synthesized, the difference is treated as an application edit
 * between calls and the current value becomes the new baseline.
 *
 * @param   {Element} target
 * @param   {string}   attrName
 * @private
 */
function detectApplicationAttributeChange(target, attrName) {
  let states = attributeBaselines.get(target);
  let state = states ? states.get(attrName) : undefined;
  const current = target.hasAttribute(attrName)
    ? target.getAttribute(attrName)
    : null;

  if (!state) {
    state = { base: current, last: null };
    if (!states) {
      states = new Map();
      attributeBaselines.set(target, states);
    }
    states.set(attrName, state);
    return;
  }

  if (current !== state.last) {
    // The application (or something outside localization) changed the value
    // since the last synthesized write; adopt it as the new bottom value.
    state.base = current;
  }
}

/**
 * Synthesize the winning value of one attribute on one node from all active
 * contributions.
 *
 * The node's own call root (rank 0, the sub-root itself) outranks outer
 * layers; nearer outer layers (smaller DOM distance) outrank farther ones.
 * With no contributions left the application baseline is restored, which
 * removes the attribute when the baseline was absence.
 *
 * @param   {Element} target
 * @param   {string}  attrName
 * @private
 */
function synthesizeAttribute(target, attrName) {
  const states = attributeBaselines.get(target);
  const state = states ? states.get(attrName) : undefined;
  const byAttribute = contributionsByNode.get(target);
  const byRoot = byAttribute ? byAttribute.get(attrName) : undefined;

  let winner = null;
  if (byRoot) {
    for (const contribution of byRoot.values()) {
      if (winner === null || contribution.rank < winner.rank) {
        winner = contribution;
      }
    }
  }

  let nextValue;
  if (winner) {
    nextValue = winner.value;
  } else {
    nextValue = state ? state.base : null;
  }

  if (nextValue === null || nextValue === undefined) {
    if (target.hasAttribute(attrName)) {
      target.removeAttribute(attrName);
    }
  } else if (target.getAttribute(attrName) !== nextValue) {
    target.setAttribute(attrName, nextValue);
  }

  if (state) {
    state.last = nextValue === undefined ? null : nextValue;
  }
}
