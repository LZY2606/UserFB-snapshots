/* eslint no-console: ["error", {allow: ["warn"]}] */
/* global console */

// Match the opening angle bracket (<) in HTML tags, and HTML entities like
// &amp;, &#0038;, &#x0026;.
const reOverlay = /<|&#?\w+;/;

const HTML_NS = "http://www.w3.org/1999/xhtml";

const L10N_NAME_ATTR = "data-l10n-name";
const L10N_ID_ATTR = "data-l10n-id";
const L10N_ATTRS_ATTR = "data-l10n-attrs";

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

// Sentinel recording that an attribute did not exist when its application
// base value was captured.
const ABSENT = Symbol("absent");

/**
 * Attribute ownership records for elements translated with
 * `{preserveNamed: true}`. Keyed by the element the attributes belong to.
 *
 * Each record stores:
 *   - bases: application base values captured before the first l10n override,
 *     ABSENT meaning the attribute didn't exist;
 *   - contributions: per-attribute maps of call-root element -> l10n value,
 *     so two roots can own the same attribute without inheriting each other's
 *     records;
 *   - lastWritten: values the localization synthesized on the last call,
 *     used to tell application edits apart from its own writes.
 */
const attributeRecords = new WeakMap();

/**
 * Translate an element.
 *
 * Translate the element's text content and attributes. Some HTML markup is
 * allowed in the translation. The element's children with the data-l10n-name
 * attribute will be treated as arguments to the translation. If the
 * translation defines the same children, their attributes and text contents
 * will be used for translating the matching source child.
 *
 * When `options.preserveNamed` is true, matched named children keep their
 * original DOM nodes (with their event listeners and application state) and
 * attribute ownership is tracked across calls. Without the option, the
 * historical clone-and-shallow-overlay behavior is used.
 *
 * @param   {Element} element
 * @param   {Object} translation
 * @param   {{preserveNamed?: boolean}} [options]
 * @private
 */
export default function translateElement(element, translation, options) {
  if (options && options.preserveNamed) {
    translateElementPreserving(element, translation);
    return;
  }

  const { value } = translation;

  if (typeof value === "string") {
    if (
      element.localName === "title" &&
      element.namespaceURI === HTML_NS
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
        HTML_NS,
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
 * Translate an element while preserving the identity of its named controls.
 *
 * @param   {Element} element
 * @param   {Object} translation
 * @private
 */
function translateElementPreserving(element, translation) {
  const context = {
    document: element.ownerDocument,
    callRoot: element,
    scopes: buildScopeIndex(element),
    consumed: new Set(),
  };

  const { value } = translation;

  if (typeof value === "string") {
    if (element.localName === "title" && element.namespaceURI === HTML_NS) {
      // A special case for the HTML title element whose content must be text.
      element.textContent = value;
    } else if (!reOverlay.test(value)) {
      // Plain text: unreferenced old nodes simply leave the result.
      element.textContent = value;
    } else {
      // Parse the translation's HTML using an inert template element and
      // rebuild the content around the original named nodes.
      const templateElement = element.ownerDocument.createElementNS(
        HTML_NS,
        "template"
      );
      templateElement.innerHTML = value;
      const fragment = buildPreservedFragment(
        templateElement.content,
        context,
        element
      );
      element.textContent = "";
      element.appendChild(fragment);
    }
  }

  // Reconcile the root's attributes even when value is null or when the
  // translation defines no attributes: this releases overrides the current
  // call no longer provides.
  reconcileAttributes(element, translation, context);
}

/**
 * Build the named-element scopes of a translation root from the DOM as it
 * exists when the translation call starts.
 *
 * A `data-l10n-name` belongs to its nearest named ancestor; elements without
 * a name don't establish scopes. Names are unique within a scope. The result
 * maps every scope owner (the root and each named element) to its
 * name -> element table.
 *
 * @param   {Element} rootElement
 * @returns {Map<Element, Map<string, Element>>}
 * @private
 */
function buildScopeIndex(rootElement) {
  const scopes = new Map();
  scopes.set(rootElement, new Map());

  const walk = (node, scopeOwner) => {
    for (const child of Array.from(node.childNodes)) {
      if (child.nodeType !== child.ELEMENT_NODE) {
        continue;
      }
      if (child.hasAttribute(L10N_NAME_ATTR)) {
        const name = child.getAttribute(L10N_NAME_ATTR);
        scopes.get(scopeOwner).set(name, child);
        scopes.set(child, new Map());
        walk(child, child);
      } else {
        // Unnamed wrappers don't establish a scope.
        walk(child, scopeOwner);
      }
    }
  };

  walk(rootElement, rootElement);
  return scopes;
}

/**
 * Sanitize translated markup into a fragment, reusing the original named
 * nodes instead of cloning them.
 *
 * @param   {Node} fromNode - Parsed translation content.
 * @param   {Object} context - Per-call translation context.
 * @param   {Element} scopeOwner - Source element owning the current scope.
 * @returns {DocumentFragment}
 * @private
 */
function buildPreservedFragment(fromNode, context, scopeOwner) {
  const result = context.document.createDocumentFragment();
  const scope = context.scopes.get(scopeOwner);

  for (const child of Array.from(fromNode.childNodes)) {
    if (child.nodeType === child.TEXT_NODE) {
      // Keep the translated text node.
      result.appendChild(child);
      continue;
    }

    if (child.nodeType !== child.ELEMENT_NODE) {
      result.appendChild(createTextNodeFromTextContent(child));
      continue;
    }

    if (child.hasAttribute(L10N_NAME_ATTR)) {
      result.appendChild(
        resolveNamedChild(child, context, scopeOwner, scope)
      );
      continue;
    }

    if (isElementAllowed(child)) {
      // Safe wrappers are always freshly created, but their children are
      // processed recursively so nested markup isn't flattened to text.
      const cleanElement = context.document.createElementNS(
        child.namespaceURI,
        child.localName
      );
      cleanElement.appendChild(
        buildPreservedFragment(child, context, scopeOwner)
      );
      result.appendChild(cleanElement);
      continue;
    }

    console.warn(
      `An element of forbidden type "${child.localName}" was found in ` +
        "the translation. Only safe text-level elements and elements with " +
        "data-l10n-name are allowed."
    );

    // Reject the whole subtree to its text content. Named descendants of
    // this node are never extracted: they stay unreferenced and leave the
    // result with the other old nodes.
    result.appendChild(createTextNodeFromTextContent(child));
  }

  return result;
}

/**
 * Resolve a translated named element against the source node of the current
 * scope.
 *
 * A reference succeeds only when a source element of the same name still
 * exists in this scope, hasn't been consumed yet, and matches the translated
 * element's localName and namespaceURI. Any failure degrades the whole
 * translated subtree to its text content.
 *
 * @param   {Element} translatedChild
 * @param   {Object} context
 * @param   {Element} scopeOwner
 * @param   {Map<string, Element>} scope
 * @returns {Node}
 * @private
 */
function resolveNamedChild(translatedChild, context, scopeOwner, scope) {
  const name = translatedChild.getAttribute(L10N_NAME_ATTR);
  const sourceChild = scope.get(name);

  if (!sourceChild) {
    console.warn(`An element named "${name}" wasn't found in the source.`);
    return createTextNodeFromTextContent(translatedChild);
  }

  if (context.consumed.has(sourceChild)) {
    console.warn(
      `An element named "${name}" was referenced more than once in the ` +
        "translation. Each named element can only be used once."
    );
    return createTextNodeFromTextContent(translatedChild);
  }

  if (
    sourceChild.localName !== translatedChild.localName ||
    sourceChild.namespaceURI !== translatedChild.namespaceURI
  ) {
    console.warn(
      `An element named "${name}" was found in the translation ` +
        `but its type ${translatedChild.localName} didn't match the ` +
        `element found in the source (${sourceChild.localName}).`
    );
    return createTextNodeFromTextContent(translatedChild);
  }

  // The reference is consumed so the same source node can't be matched again.
  context.consumed.add(sourceChild);

  if (sourceChild.hasAttribute(L10N_ID_ATTR)) {
    // The matched control is an independent localization sub-root. The
    // outer call may move it and contribute attributes, but must not
    // translate its content or look for named descendants inside it.
    reconcileAttributes(sourceChild, translatedChild, context);
    return sourceChild;
  }

  // Recursively translate the original element's subtree. The original node
  // is moved rather than cloned, so listeners and application properties are
  // retained untouched.
  const childFragment = buildPreservedFragment(
    translatedChild,
    context,
    sourceChild
  );
  sourceChild.textContent = "";
  sourceChild.appendChild(childFragment);
  reconcileAttributes(sourceChild, translatedChild, context);
  return sourceChild;
}

/**
 * Reconcile the localizable attributes of one element for a single
 * translation call.
 *
 * Application base values are captured before the first localization write
 * and refreshed whenever the application changes an attribute between calls.
 * The call root's past contributions are replaced wholesale; contributions
 * from other roots (e.g. an independent nested sub-root) stay valid and take
 * part in priority-based synthesis.
 *
 * @param   {Element} target
 * @param   {Element|Object} fromElement - Parsed element or translation object.
 * @param   {Object} context
 * @private
 */
function reconcileAttributes(target, fromElement, context) {
  const explicitlyAllowed = target.hasAttribute(L10N_ATTRS_ATTR)
    ? target
        .getAttribute(L10N_ATTRS_ATTR)
        .split(",")
        .map(i => i.trim())
    : null;

  let record = attributeRecords.get(target);
  if (!record) {
    record = {
      bases: new Map(),
      contributions: new Map(),
      lastWritten: new Map(),
    };
    attributeRecords.set(target, record);
  }

  // 1. Detect application edits. Compare the current DOM value with the value
  //    the localization last synthesized; a difference means the application
  //    changed the attribute between calls and the new value becomes the base.
  for (const [name, lastValue] of record.lastWritten) {
    const currentValue = target.hasAttribute(name)
      ? target.getAttribute(name)
      : ABSENT;
    if (currentValue !== lastValue) {
      record.bases.set(name, currentValue);
    }
  }

  // 2. Replace this call root's previous contributions on every attribute.
  for (const contributors of record.contributions.values()) {
    contributors.delete(context.callRoot);
  }
  for (const [name, contributors] of Array.from(record.contributions)) {
    if (contributors.size === 0) {
      record.contributions.delete(name);
    }
  }

  // 3. Release overrides the application no longer authorizes through
  //    data-l10n-attrs (or which otherwise stop being localizable).
  for (const name of Array.from(record.contributions.keys())) {
    if (!isAttrNameLocalizable(name, target, explicitlyAllowed)) {
      record.contributions.delete(name);
    }
  }

  // 4. Record the attributes offered by this translation call.
  if (fromElement.attributes) {
    for (const attr of Array.from(fromElement.attributes)) {
      if (isAttrNameLocalizable(attr.name, target, explicitlyAllowed)) {
        if (!record.contributions.has(attr.name)) {
          record.contributions.set(attr.name, new Map());
        }
        record.contributions
          .get(attr.name)
          .set(context.callRoot, attr.value);
      }
    }
  }

  // 5. Synthesize the final attribute state.
  const newLastWritten = new Map();
  const attributeNames = new Set([
    ...record.bases.keys(),
    ...record.contributions.keys(),
  ]);

  for (const name of attributeNames) {
    const contributors = record.contributions.get(name);
    let desiredValue;

    if (contributors && contributors.size > 0) {
      // Capture the application base before the very first l10n override.
      if (!record.bases.has(name)) {
        record.bases.set(
          name,
          target.hasAttribute(name) ? target.getAttribute(name) : ABSENT
        );
      }
      desiredValue = selectContribution(target, contributors);
    } else if (record.bases.has(name)) {
      // No localization owns the attribute anymore: reveal the base.
      desiredValue = record.bases.get(name);
    } else {
      // Never owned by the localization: leave the application value alone.
      continue;
    }

    if (desiredValue === ABSENT) {
      if (target.hasAttribute(name)) {
        target.removeAttribute(name);
      }
    } else if (
      !target.hasAttribute(name) ||
      target.getAttribute(name) !== desiredValue
    ) {
      target.setAttribute(name, desiredValue);
    }

    newLastWritten.set(name, desiredValue);
  }

  record.lastWritten = newLastWritten;
}

/**
 * Pick the winning l10n value among the call roots contributing to one
 * attribute.
 *
 * A nested sub-root's own contribution wins over any outer root; among outer
 * roots the one nearest the target wins.
 *
 * @param   {Element} target
 * @param   {Map<Element, string>} contributors
 * @returns {string}
 * @private
 */
function selectContribution(target, contributors) {
  let winnerRoot = null;
  let winnerValue = null;

  for (const [root, value] of contributors) {
    if (winnerRoot === null || hasHigherPriority(target, root, winnerRoot)) {
      winnerRoot = root;
      winnerValue = value;
    }
  }

  return winnerValue;
}

function hasHigherPriority(target, candidate, current) {
  if (candidate === target) {
    return true;
  }
  if (current === target) {
    return false;
  }
  // Only roots that actually contain the target can outrank another root.
  if (!candidate.contains(target)) {
    return false;
  }
  // Both contributing roots are ancestors of target: the nearer one wins.
  return current.contains(candidate);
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
  // it relies on an event handler attached to sourceChild. Let's make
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
 * an element which is not present in the source.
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
    element.namespaceURI === HTML_NS &&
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
