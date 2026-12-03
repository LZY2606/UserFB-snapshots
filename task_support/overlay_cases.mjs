/**
 * Behavioral cases for the {preserveNamed: true} overlay mode.
 *
 * Exported entry point:
 *   run({translateElement, DOMLocalization, createDocument, check, group})
 *
 * `group` is one of "scopes", "ownership" and "integration". Every group
 * performs at least six real comparisons through `check` and dispatches real
 * DOM events to prove that listeners stay on the original nodes.
 */

const HTML = `
<div id="root">
  <p data-l10n-name="alpha">
    <a id="a-label" data-l10n-name="label" href="http://a.example" title="a-title">A</a>
  </p>
  <span data-l10n-name="beta">
    <button id="b-label" data-l10n-name="label" type="button">B</button>
  </span>
  <input id="field" data-l10n-name="field" type="button" value="Go">
</div>`;

function click(doc, element) {
  const event = doc.createEvent("Event");
  event.initEvent("click", true, true);
  element.dispatchEvent(event);
}

function listen(element) {
  let calls = 0;
  element.addEventListener("click", () => {
    calls += 1;
  });
  return () => calls;
}

// domino's querySelector returns undefined when nothing matches; normalize
// to null so comparisons describe the standard DOM contract.
function qs(element, selector) {
  return element.querySelector(selector) || null;
}

async function runScopes({ translateElement, createDocument, check }) {
  const doc = createDocument(HTML);
  const root = doc.getElementById("root");
  const anchor = doc.getElementById("a-label");
  const button = doc.getElementById("b-label");
  const field = doc.getElementById("field");

  const anchorClicks = listen(anchor);
  const buttonClicks = listen(button);
  anchor.appState = { id: "anchor" };
  button.appState = { id: "button" };

  translateElement(
    root,
    {
      value:
        '<p data-l10n-name="alpha">Intro ' +
        '<strong class="must-not-survive">bold <em>deep</em></strong> ' +
        '<span><a data-l10n-name="label" title="fr-a">Lien</a></span></p>' +
        '<span data-l10n-name="beta">' +
        '<button data-l10n-name="label" title="fr-b">Bouton</button></span>',
      attributes: null,
    },
    { preserveNamed: true }
  );

  // The original named nodes are reused, not cloned.
  check(root.querySelector("#a-label"), anchor, "alpha/label keeps its original node");
  check(root.querySelector("#b-label"), button, "beta/label keeps its original node");

  // Same names in different scopes never cross wires: the anchor is still an
  // anchor and received its own translation, the button kept its own type.
  check(anchor.localName, "a", "scoped label identity: anchor");
  check(button.localName, "button", "scoped label identity: button");
  check(anchor.getAttribute("title"), "fr-a", "anchor received its own title");
  check(button.getAttribute("title"), "fr-b", "button received its own title");
  check(anchor.textContent, "Lien", "anchor subtree was recursively translated");
  check(button.textContent, "Bouton", "button subtree was recursively translated");

  // Allowed unnamed wrappers are rebuilt as clean elements but processed
  // recursively: nested markup is no longer flattened to plain text.
  const strong = root.querySelector("strong");
  check(Boolean(strong), true, "allowed wrapper is retained");
  check(strong.hasAttribute("class"), false, "safe wrapper is created clean");
  check(root.querySelector("em").textContent, "deep", "nested wrapper survives recursion");

  // Unnamed wrappers establish no scope of their own, but they don't break
  // the enclosing scope either: the label was matched through a <span>.
  check(anchor.parentNode.localName, "span", "named node moved through an unnamed wrapper");

  // Listeners and application-defined object properties live on the nodes.
  click(doc, anchor);
  click(doc, button);
  check(anchorClicks(), 1, "anchor listener still fires on the original node");
  check(buttonClicks(), 1, "button listener still fires on the original node");
  check(anchor.appState.id, "anchor", "application state survives on anchor");
  check(button.appState.id, "button", "application state survives on button");

  // An unreferenced old node simply leaves the result; it is not parked for
  // a later translation to recover.
  check(qs(root, "#field"), null, "unreferenced named node leaves the result");
  check(field.parentNode, null, "the old field node is detached, not re-registered");
  check(anchor.getAttribute("href"), "http://a.example", "undeclared attributes stay untouched");

  // --- Rejected references ------------------------------------------------

  const missingDoc = createDocument(HTML);
  const missingRoot = missingDoc.getElementById("root");
  translateElement(
    missingRoot,
    { value: '<a data-l10n-name="ghost">Ghost</a>', attributes: null },
    { preserveNamed: true }
  );
  check(
    qs(missingRoot, '[data-l10n-name="ghost"]'),
    null,
    "missing named reference degrades to text"
  );
  check(missingRoot.textContent.includes("Ghost"), true, "rejected reference keeps its text");

  const mismatchDoc = createDocument(HTML);
  const mismatchRoot = mismatchDoc.getElementById("root");
  translateElement(
    mismatchRoot,
    { value: '<span data-l10n-name="alpha">Wrong type</span>', attributes: null },
    { preserveNamed: true }
  );
  check(
    qs(mismatchRoot, '[data-l10n-name="alpha"]'),
    null,
    "type-mismatched reference is not inserted"
  );
  check(
    qs(mismatchRoot, "#a-label"),
    null,
    "failed match does not preserve the unmatched source subtree"
  );
  check(
    mismatchRoot.textContent.includes("Wrong type"),
    true,
    "type-mismatched subtree degrades to its text"
  );

  const twiceDoc = createDocument(HTML);
  const twiceRoot = twiceDoc.getElementById("root");
  translateElement(
    twiceRoot,
    {
      value:
        '<p data-l10n-name="alpha">First</p>' +
        '<p data-l10n-name="alpha">Second</p>',
      attributes: null,
    },
    { preserveNamed: true }
  );
  check(
    twiceRoot.querySelectorAll('[data-l10n-name="alpha"]').length,
    1,
    "a consumed reference cannot be matched a second time"
  );
  check(twiceRoot.textContent.includes("Second"), true, "duplicate reference degrades to text");

  const forbiddenDoc = createDocument(HTML);
  const forbiddenRoot = forbiddenDoc.getElementById("root");
  translateElement(
    forbiddenRoot,
    {
      value: '<div>Safe? <a data-l10n-name="label">inside</a></div>',
      attributes: null,
    },
    { preserveNamed: true }
  );
  check(qs(forbiddenRoot, "div"), null, "forbidden unnamed element is not inserted");
  check(
    qs(forbiddenRoot, "#a-label"),
    null,
    "named descendants are not extracted from a rejected subtree"
  );
  check(
    forbiddenRoot.textContent.includes("inside"),
    true,
    "rejected subtree falls back to its text content"
  );

  // Plain text translations still work and clear the old markup.
  const plainDoc = createDocument(HTML);
  const plainRoot = plainDoc.getElementById("root");
  translateElement(
    plainRoot,
    { value: "Just text", attributes: null },
    { preserveNamed: true }
  );
  check(plainRoot.textContent, "Just text", "plain text translation still supported");
  check(qs(plainRoot, "[data-l10n-name]"), null, "plain text drops old named nodes");
}

async function runOwnership({ translateElement, createDocument, check }) {
  const doc = createDocument(
    '<div id="root" title="app">' +
      '<a id="link" data-l10n-name="link" href="http://x" title="link-app" ' +
      'aria-label="keep">L</a></div>'
  );
  const root = doc.getElementById("root");
  const link = doc.getElementById("link");
  const linkClicks = listen(link);

  // First translation overrides title; the application base is captured.
  translateElement(
    root,
    { value: null, attributes: [{ name: "title", value: "fr" }] },
    { preserveNamed: true }
  );
  check(root.getAttribute("title"), "fr", "first translation overrides the title");
  check(root.textContent.includes("L"), true, "value:null keeps the node content");

  // Dropping the attribute from the message reveals the application base.
  translateElement(root, { value: null, attributes: null }, { preserveNamed: true });
  check(root.getAttribute("title"), "app", "released override returns to the application base");

  // An application edit between calls becomes the new base.
  translateElement(
    root,
    { value: null, attributes: [{ name: "title", value: "fr" }] },
    { preserveNamed: true }
  );
  root.setAttribute("title", "custom");
  translateElement(
    root,
    { value: null, attributes: [{ name: "title", value: "de" }] },
    { preserveNamed: true }
  );
  check(root.getAttribute("title"), "de", "later translation overrides the application edit");
  translateElement(root, { value: null, attributes: null }, { preserveNamed: true });
  check(
    root.getAttribute("title"),
    "custom",
    "releasing the override reveals the application's edited base, not the old one"
  );

  // An attribute that never existed disappears once its override is released.
  translateElement(
    root,
    { value: null, attributes: [{ name: "aria-label", value: "hi" }] },
    { preserveNamed: true }
  );
  check(root.getAttribute("aria-label"), "hi", "absent attribute can be created by translation");
  translateElement(root, { value: null, attributes: null }, { preserveNamed: true });
  check(root.hasAttribute("aria-label"), false, "released override of an absent attribute removes it");

  // Attributes the localization never owned are not touched.
  check(root.getAttribute("id"), "root", "non-localizable root attribute is never deleted");
  check(link.getAttribute("href"), "http://x", "undeclared named-node attribute stays untouched");
  check(link.getAttribute("aria-label"), "keep", "named node keeps its own application attribute");

  // data-l10n-attrs grants ownership of an otherwise non-localizable
  // attribute; revoking the grant releases the override back to the base.
  const authDoc = createDocument(
    '<div id="auth" data-l10n-attrs="data-x" data-x="base">X</div>'
  );
  const auth = authDoc.getElementById("auth");
  translateElement(
    auth,
    { value: null, attributes: [{ name: "data-x", value: "fr" }] },
    { preserveNamed: true }
  );
  check(auth.getAttribute("data-x"), "fr", "data-l10n-attrs authorizes the attribute override");
  translateElement(auth, { value: null, attributes: null }, { preserveNamed: true });
  check(auth.getAttribute("data-x"), "base", "omitting an authorized attribute reveals its base");
  translateElement(
    auth,
    { value: null, attributes: [{ name: "data-x", value: "de" }] },
    { preserveNamed: true }
  );
  auth.removeAttribute("data-l10n-attrs");
  translateElement(auth, { value: null, attributes: null }, { preserveNamed: true });
  check(
    auth.getAttribute("data-x"),
    "base",
    "revoking data-l10n-attrs authorization releases the owned override"
  );

  // Attribute records are keyed by node identity: another node never inherits
  // the first node's base values or contributions.
  const peerDoc = createDocument(
    '<div id="one" title="app-one"></div><div id="two" title="app-two"></div>'
  );
  const one = peerDoc.getElementById("one");
  const two = peerDoc.getElementById("two");
  translateElement(
    one,
    { value: null, attributes: [{ name: "title", value: "fr-one" }] },
    { preserveNamed: true }
  );
  translateElement(
    two,
    { value: null, attributes: [{ name: "title", value: "fr-two" }] },
    { preserveNamed: true }
  );
  translateElement(one, { value: null, attributes: null }, { preserveNamed: true });
  check(one.getAttribute("title"), "app-one", "first node falls back to its own base");
  check(two.getAttribute("title"), "fr-two", "second node keeps its own contribution");

  // Ownership works on matched named nodes as well, and the original node
  // (with its listener) is still the one in the document.
  translateElement(
    root,
    {
      value: '<a data-l10n-name="link" title="fr-link">Lien</a>',
      attributes: null,
    },
    { preserveNamed: true }
  );
  check(qs(root, "#link"), link, "named node ownership uses the original node");
  check(link.getAttribute("title"), "fr-link", "outer call contributes to the named node");
  translateElement(
    root,
    { value: '<a data-l10n-name="link">Lien</a>', attributes: null },
    { preserveNamed: true }
  );
  check(link.getAttribute("title"), "link-app", "named node falls back to its own base value");
  click(doc, link);
  check(linkClicks(), 1, "named node listener survives repeated attribute reconciliations");
}

function nestedDoc(createDocument) {
  return createDocument(
    '<div id="outer" data-l10n-id="outer">' +
      '<button id="inner" data-l10n-id="inner" data-l10n-name="inner" ' +
      'type="button" title="app">Own content</button></div>'
  );
}

function nestedMessages() {
  return {
    outer: {
      value: '<button data-l10n-name="inner" title="outer">Outer text</button>',
      attributes: null,
    },
    inner: { value: null, attributes: [{ name: "title", value: "self" }] },
  };
}

function snapshot(outer, inner) {
  return {
    outerHtml: outer.innerHTML,
    innerConnected: outer.contains(inner),
    innerText: inner.textContent,
    innerTitle: inner.getAttribute("title"),
    innerHasTitle: inner.hasAttribute("title"),
  };
}

async function runIntegration({ DOMLocalization, createDocument, check }) {
  const makeL10n = options =>
    new DOMLocalization(
      [],
      function* () {},
      options
    );

  const messages = nestedMessages();
  const snapshots = [];

  for (const order of ["ancestor-first", "descendant-first"]) {
    const doc = nestedDoc(createDocument);
    const outer = doc.getElementById("outer");
    const inner = doc.getElementById("inner");
    const clicks = listen(inner);

    const l10n = makeL10n({ preserveNamed: true });

    // References collected before any translation must keep pointing at the
    // original nodes once the batch has been applied.
    const translatables = l10n.getTranslatables(outer);
    check(translatables.includes(inner), true, `getTranslatables collects the nested root (${order})`);

    if (order === "ancestor-first") {
      l10n.applyTranslations([outer, inner], [messages.outer, messages.inner]);
    } else {
      l10n.applyTranslations([inner, outer], [messages.inner, messages.outer]);
    }

    check(outer.firstChild, inner, `outer reuses the original inner node (${order})`);
    check(
      l10n.getTranslatables(outer).includes(inner),
      true,
      `collected references still resolve to the node in the result (${order})`
    );
    check(
      inner.textContent,
      "Own content",
      `outer call does not translate the nested sub-root's content (${order})`
    );
    check(
      inner.getAttribute("title"),
      "self",
      `sub-root's own attribute contribution wins over the outer one (${order})`
    );

    click(doc, inner);
    check(clicks(), 1, `listener remains on the original nested node (${order})`);

    snapshots.push(snapshot(outer, inner));

    // Release the high-priority self contribution: the still-valid outer
    // contribution must show through.
    l10n.applyTranslations([inner], [{ value: null, attributes: null }]);
    check(
      inner.getAttribute("title"),
      "outer",
      `removing the sub-root contribution reveals the outer one (${order})`
    );
    check(inner.textContent, "Own content", `value:null still preserves the sub-root content (${order})`);

    // Release the outer contribution too: only the application base remains.
    l10n.applyTranslations(
      [outer],
      [{ value: '<button data-l10n-name="inner"></button>', attributes: null }]
    );
    check(
      inner.getAttribute("title"),
      "app",
      `releasing every layer reveals the application base value (${order})`
    );
    check(outer.contains(inner), true, `inner node stays in the result after outer retranslation (${order})`);
  }

  // Both application orders must converge on identical results.
  check(snapshots[1], snapshots[0], "ancestor-first and descendant-first converge");

  // --- Default mode keeps the historical behavior -------------------------

  const defaultDoc = nestedDoc(createDocument);
  const defaultOuter = defaultDoc.getElementById("outer");
  const defaultInner = defaultDoc.getElementById("inner");
  const defaultClicks = listen(defaultInner);
  const defaultL10n = makeL10n();

  defaultL10n.applyTranslations(
    [defaultOuter, defaultInner],
    [messages.outer, messages.inner]
  );
  const defaultClone = defaultOuter.firstChild;
  check(defaultClone === defaultInner, false, "default mode still replaces the named node with a clone");
  check(defaultInner.parentNode, null, "default mode detaches the original node");
  check(
    defaultClone.getAttribute("title"),
    "outer",
    "default mode clone keeps the shallow overlay title from the outer message"
  );
  click(defaultDoc, defaultClone);
  check(defaultClicks(), 0, "default mode clone no longer carries the original listener");

  const shallowDoc = createDocument('<div id="shallow"></div>');
  const shallowRoot = shallowDoc.getElementById("shallow");
  defaultL10n.applyTranslations(
    [shallowRoot],
    [{ value: "<strong>Hello <em>world</em></strong>", attributes: null }]
  );
  check(shallowRoot.innerHTML, "<strong>Hello world</strong>", "default mode still flattens nested markup");
  check(Boolean(shallowRoot.querySelector("em")), false, "default mode strips nested allowed elements");

  // A DOMLocalization constructed without options behaves exactly like a
  // direct call without the third argument.
  const directDoc = createDocument('<div id="direct" title="app"></div>');
  const directRoot = directDoc.getElementById("direct");
  defaultL10n.applyTranslations(
    [directRoot],
    [{ value: null, attributes: [{ name: "title", value: "x" }] }]
  );
  defaultL10n.applyTranslations([directRoot], [{ value: null, attributes: null }]);
  check(
    directRoot.hasAttribute("title"),
    false,
    "default mode keeps its historical attribute cleanup semantics"
  );
}

export async function run(context) {
  switch (context.group) {
    case "scopes":
      return runScopes(context);
    case "ownership":
      return runOwnership(context);
    case "integration":
      return runIntegration(context);
    default:
      throw new Error(`Unknown test group: ${context.group}`);
  }
}
