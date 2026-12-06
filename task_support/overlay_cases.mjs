/**
 * task_support/overlay_cases.mjs
 *
 * Cases for the `{ preserveNamed: true }` mode added to
 * `fluent-dom/src/overlay.js` and wired through
 * `DOMLocalization`'s third constructor argument / `applyTranslations`.
 *
 * The runner (task_support/run-target.cjs) invokes `run` once per group with
 * a fresh `check(actual, expected, message)` backed by node:assert's
 * deepStrictEqual. All DOM assertions below compare primitive values or
 * plain signature objects; node identity is compared as a boolean.
 *
 * Groups:
 *   - scopes      : naming scopes, recursive overlay, rejected subtrees,
 *                   identity of same-named controls in different scopes,
 *                   real event dispatch on the preserved original nodes.
 *   - ownership   : continuous attribute overrides, application-side value
 *                   edits, baseline capture/restore, per-node record
 *                   isolation, data-l10n-attrs authorization revocation and
 *                   control state / custom object properties.
 *   - integration : grandparent/child localization roots batched in both
 *                   element orders, layered attribute release, references
 *                   staying on result original nodes, and the default
 *                   clone-and-overlay contrast.
 */

const PRESERVE = Object.freeze({ preserveNamed: true });
const XHTML_NS = "http://www.w3.org/1999/xhtml";

/** Create a bundled-DOM document from an HTML string. */
function documentFrom(createDocument, html) {
  return createDocument(html);
}

/** Attach a real click listener and return a tiny driver. */
function clickCounter(doc, node) {
  let count = 0;
  node.addEventListener("click", () => {
    count += 1;
  });
  return {
    get count() {
      return count;
    },
    click() {
      const event = doc.createEvent("Event");
      event.initEvent("click", true, true);
      node.dispatchEvent(event);
    },
  };
}

/** domino's querySelector may return undefined when nothing matches. */
function exists(node, selector) {
  return Boolean(node && node.querySelector(selector));
}

export async function run(context) {
  const { group } = context;
  if (group === "scopes") {
    return runScopes(context);
  }
  if (group === "ownership") {
    return runOwnership(context);
  }
  if (group === "integration") {
    return runIntegration(context);
  }
  throw new Error(`overlay_cases: unknown group "${group}"`);
}

/* ========================================================================= */
/* scopes                                                                    */
/* ========================================================================= */

async function runScopes({ translateElement, createDocument, check }) {
  /* ---- S1: a matched named control is the original node, listener intact - */
  {
    const doc = documentFrom(
      createDocument,
      '<div id="root"><button data-l10n-name="go" title="app" type="button" name="goBtn">Go</button></div>'
    );
    const root = doc.getElementById("root");
    const original = root.firstChild;
    const clicks = clickCounter(doc, original);

    translateElement(
      root,
      {
        value: '<button data-l10n-name="go" title="fr">Aller</button>',
        attributes: null,
      },
      PRESERVE
    );

    const translated = root.firstChild;
    check(translated === original, true, "S1 matched named node keeps original identity");
    check(translated.localName, "button", "S1 localName unchanged");
    check(translated.namespaceURI, XHTML_NS, "S1 namespaceURI unchanged");
    check(translated.textContent, "Aller", "S1 translated text replaces content");
    check(translated.getAttribute("title"), "fr", "S1 translation attribute applied");
    check(translated.getAttribute("type"), "button", "S1 undeclared control attribute type preserved");
    check(translated.getAttribute("name"), "goBtn", "S1 undeclared control attribute name preserved");

    clicks.click();
    check(clicks.count, 1, "S1 real click still dispatches to the original listener");
  }

  /* ---- S2: two groups both named "label" never cross; reorder is safe ---- */
  {
    const doc = documentFrom(
      createDocument,
      [
        '<div id="root">',
        '  <form data-l10n-name="left">',
        '    <label data-l10n-name="label" for="a" title="Lapp">Left</label>',
        '    <input id="a" name="a">',
        "  </form>",
        '  <form data-l10n-name="right">',
        '    <label data-l10n-name="label" for="b" title="Rapp">Right</label>',
        '    <input id="b" name="b">',
        "  </form>",
        "</div>",
      ].join("\n")
    );
    const root = doc.getElementById("root");
    const leftLabel = doc.querySelector('form[data-l10n-name="left"] label');
    const rightLabel = doc.querySelector('form[data-l10n-name="right"] label');
    const leftClicks = clickCounter(doc, leftLabel);
    const rightClicks = clickCounter(doc, rightLabel);

    // The translation presents the right group before the left group.
    translateElement(
      root,
      {
        value: [
          '<form data-l10n-name="right">',
          '  <label data-l10n-name="label" title="Rfr">R-fr</label>',
          "</form>",
          '<form data-l10n-name="left">',
          '  <label data-l10n-name="label" title="Lfr">L-fr</label>',
          "</form>",
        ].join("\n"),
        attributes: null,
      },
      PRESERVE
    );

    const newLeft = doc.querySelector('form[data-l10n-name="left"] label');
    const newRight = doc.querySelector('form[data-l10n-name="right"] label');

    check(newLeft === leftLabel, true, "S2 left label keeps its original node");
    check(newRight === rightLabel, true, "S2 right label keeps its original node");
    check(newLeft.getAttribute("title"), "Lfr", "S2 left label receives left translation");
    check(newRight.getAttribute("title"), "Rfr", "S2 right label receives right translation");
    check(newLeft.textContent, "L-fr", "S2 left label text is the left copy");
    check(newRight.textContent, "R-fr", "S2 right label text is the right copy");
    check(newLeft.getAttribute("for"), "a", "S2 left label keeps its for association");
    check(newRight.getAttribute("for"), "b", "S2 right label keeps its for association");
    check(root.children[0].getAttribute("data-l10n-name"), "right", "S2 translation order reorders the groups");
    check(root.querySelectorAll("label").length, 2, "S2 exactly two label controls remain");

    leftClicks.click();
    rightClicks.click();
    check(leftClicks.count, 1, "S2 left listener fires on the left original");
    check(rightClicks.count, 1, "S2 right listener fires on the right original");
  }

  /* ---- S3: recursion through allowed wrappers reaches nested named scope - */
  {
    const doc = documentFrom(
      createDocument,
      '<div id="root"><section data-l10n-name="box"><p>Intro <strong data-l10n-name="inner">x</strong></p></section></div>'
    );
    const root = doc.getElementById("root");
    const box = root.querySelector('[data-l10n-name="box"]');
    const inner = root.querySelector('[data-l10n-name="inner"]');

    translateElement(
      root,
      {
        value:
          '<section data-l10n-name="box"><span><em>Hi <strong data-l10n-name="inner" title="s">y</strong></em></span></section>',
        attributes: null,
      },
      PRESERVE
    );

    const boxNow = root.querySelector('[data-l10n-name="box"]');
    const innerNow = root.querySelector('[data-l10n-name="inner"]');
    check(boxNow === box, true, "S3 named container original node reused");
    check(innerNow === inner, true, "S3 nested named descendant resolved in container scope");
    check(innerNow.textContent, "y", "S3 nested named subtree translated recursively");
    check(innerNow.getAttribute("title"), "s", "S3 nested named attribute applied");
    check(exists(boxNow, "span > em"), true, "S3 allowed unnamed wrappers are rebuilt as clean elements");
    check(boxNow.querySelector("em").textContent, "Hi y", "S3 nested tags are processed instead of flattened");
    check(boxNow.querySelector("em strong") === innerNow, true, "S3 nested named node stays inside the rebuilt wrapper chain");
  }

  /* ---- S4: rejected references and forbidden subtrees degrade to text ---- */
  {
    // S4a: missing named reference whose subtree contains a name that does
    // exist in the root scope; the rejected subtree must not yield it.
    const docA = documentFrom(
      createDocument,
      '<div id="root"><button data-l10n-name="good">G</button></div>'
    );
    const rootA = docA.getElementById("root");
    const goodA = rootA.querySelector('[data-l10n-name="good"]');
    translateElement(
      rootA,
      {
        value:
          '<button data-l10n-name="missing"><em data-l10n-name="good">nested</em></button>' +
          '<button data-l10n-name="good">Ok</button>',
        attributes: null,
      },
      PRESERVE
    );
    check(exists(rootA, '[data-l10n-name="missing"]'), false, "S4a missing named reference degrades (no named node)");
    check(rootA.textContent.includes("nested"), true, "S4a rejected subtree keeps its text content");
    check(rootA.querySelectorAll('[data-l10n-name="good"]').length, 1, "S4a nested name inside rejected subtree is not extracted/consumed");
    check(rootA.querySelector('[data-l10n-name="good"]') === goodA, true, "S4a later valid reference still reuses the source node");
    check(goodA.textContent, "Ok", "S4a valid reference translation applied");

    // S4b: type mismatch (span source vs button translation).
    const docB = documentFrom(
      createDocument,
      '<div id="root"><span data-l10n-name="x">S</span></div>'
    );
    const rootB = docB.getElementById("root");
    translateElement(
      rootB,
      { value: '<button data-l10n-name="x">B</button>', attributes: null },
      PRESERVE
    );
    check(rootB.textContent, "B", "S4b type-mismatched reference degrades to text");
    check(exists(rootB, "[data-l10n-name=x]"), false, "S4b mismatched named element is not inserted");

    // S4c: a consumed reference cannot be used a second time in the same call.
    const docC = documentFrom(
      createDocument,
      '<div id="root"><button data-l10n-name="go">Go</button></div>'
    );
    const rootC = docC.getElementById("root");
    const goC = rootC.querySelector('[data-l10n-name="go"]');
    translateElement(
      rootC,
      {
        value:
          '<button data-l10n-name="go" title="a">A</button>' +
          '<button data-l10n-name="go" title="b">B</button>',
        attributes: null,
      },
      PRESERVE
    );
    check(rootC.querySelectorAll("button").length, 1, "S4c only the first reference consumes the source node");
    check(rootC.querySelector("button") === goC, true, "S4c consumed node identity is the original");
    check(goC.getAttribute("title"), "a", "S4c only the successful contribution is applied");
    check(rootC.textContent.includes("B"), true, "S4c duplicate reference degrades to its text");

    // S4d: an disallowed unnamed element flattens its whole subtree.
    const docD = documentFrom(
      createDocument,
      '<div id="root"><span data-l10n-name="ok">K</span></div>'
    );
    const rootD = docD.getElementById("root");
    translateElement(
      rootD,
      {
        value:
          '<p>forbidden <strong>ok <em>nested</em></strong></p>' +
          '<span data-l10n-name="ok">Keep</span>',
        attributes: null,
      },
      PRESERVE
    );
    check(exists(rootD, "p"), false, "S4d forbidden p is not inserted");
    check(exists(rootD, "strong"), false, "S4d nested tags in forbidden subtree are flattened");
    check(exists(rootD, "em"), false, "S4d nested em in forbidden subtree is flattened");
    check(rootD.textContent.includes("forbidden ok nested"), true, "S4d forbidden subtree text preserved");
    check(rootD.querySelector('[data-l10n-name="ok"]').textContent, "Keep", "S4d valid named sibling still processed");
  }
}

/* ========================================================================= */
/* ownership                                                                 */
/* ========================================================================= */

async function runOwnership({ translateElement, createDocument, check }) {
  /* ---- O1: the title example: fr -> omitted -> app; app edit -> de -> omit -- */
  {
    const doc = documentFrom(
      createDocument,
      '<div id="root"><a data-l10n-name="link" href="/home" title="app" data-track="x">Home</a></div>'
    );
    const root = doc.getElementById("root");
    const link = doc.querySelector('[data-l10n-name="link"]');
    const clicks = clickCounter(doc, link);

    const linkMsg = (title, text) => ({
      value: title === undefined
        ? `<a data-l10n-name="link">${text}</a>`
        : `<a data-l10n-name="link" title="${title}">${text}</a>`,
      attributes: null,
    });

    translateElement(root, linkMsg("fr", "Accueil"), PRESERVE);
    check(link.getAttribute("title"), "fr", "O1 first translation writes fr");
    check(link.textContent, "Accueil", "O1 link text translated");
    check(link.getAttribute("href"), "/home", "O1 undeclared href stays on original node");
    check(link.getAttribute("data-track"), "x", "O1 undeclared custom attribute stays");

    translateElement(root, linkMsg(undefined, "Accueil"), PRESERVE);
    check(link.getAttribute("title"), "app", "O1 omitting title restores the application baseline app");

    translateElement(root, linkMsg("fr2", "Accueil"), PRESERVE);
    check(link.getAttribute("title"), "fr2", "O1 second override writes fr2");
    // The application changes the value between localization calls.
    link.setAttribute("title", "custom");
    check(link.getAttribute("title"), "custom", "O1 application edit is visible in DOM");

    translateElement(root, linkMsg("de", "Start"), PRESERVE);
    check(link.getAttribute("title"), "de", "O1 de override follows the application edit");
    check(link.textContent, "Start", "O1 de text applied");

    translateElement(root, linkMsg(undefined, "Start"), PRESERVE);
    check(link.getAttribute("title"), "custom", "O1 omitting title restores the adopted application value custom");

    clicks.click();
    check(clicks.count, 1, "O1 listener still responds after the full override/revert sequence");
  }

  /* ---- O2: originally absent attribute disappears; null value keeps body - */
  {
    const doc = documentFrom(createDocument, '<div id="root"><button>Plain body</button></div>');
    const root = doc.getElementById("root");
    const body = root.querySelector("button");

    translateElement(
      root,
      { value: null, attributes: [{ name: "aria-label", value: "go" }] },
      PRESERVE
    );
    check(root.getAttribute("aria-label"), "go", "O2 previously absent aria-label is written");
    check(body.textContent, "Plain body", "O2 value=null keeps the root content");

    translateElement(root, { value: null, attributes: null }, PRESERVE);
    check(root.hasAttribute("aria-label"), false, "O2 revoked aria-label that was originally absent is removed");
    check(body.textContent, "Plain body", "O2 content still untouched after attribute release");

    const doc2 = documentFrom(createDocument, '<div id="root" aria-label="app">x</div>');
    const root2 = doc2.getElementById("root");
    translateElement(
      root2,
      { value: null, attributes: [{ name: "aria-label", value: "fr" }] },
      PRESERVE
    );
    check(root2.getAttribute("aria-label"), "fr", "O2 existing app aria-label is overridden");
    translateElement(root2, { value: null, attributes: null }, PRESERVE);
    check(root2.getAttribute("aria-label"), "app", "O2 revoked aria-label returns to the app baseline");
  }

  /* ---- O3: same-named labels in two scopes keep separate baselines/state -- */
  {
    const doc = documentFrom(
      createDocument,
      [
        '<div id="root">',
        '  <form data-l10n-name="left"><label data-l10n-name="label" title="Lapp">Left</label></form>',
        '  <form data-l10n-name="right"><label data-l10n-name="label" title="Rapp">Right</label></form>',
        "</div>",
      ].join("\n")
    );
    const root = doc.getElementById("root");
    const left = doc.querySelector('form[data-l10n-name="left"] label');
    const right = doc.querySelector('form[data-l10n-name="right"] label');
    const leftClicks = clickCounter(doc, left);
    const rightClicks = clickCounter(doc, right);
    left.appState = { side: "left", n: 1 };
    right.appState = { side: "right", n: 2 };

    const labelMsg = (order, titles, texts) => ({
      value: order
        .map((group) => {
          const t = titles[group];
          const text = texts[group];
          return `<form data-l10n-name="${group}"><label data-l10n-name="label" title="${t}">${text}</label></form>`;
        })
        .join("\n"),
      attributes: null,
    });

    // Round 1: exchanged order with translation overrides.
    translateElement(
      root,
      labelMsg(["right", "left"], { right: "Rfr", left: "Lfr" }, { right: "R-fr", left: "L-fr" }),
      PRESERVE
    );
    check(left.getAttribute("title"), "Lfr", "O3 round1 left title");
    check(right.getAttribute("title"), "Rfr", "O3 round1 right title");

    // Application edits both controls between rounds.
    left.setAttribute("title", "Lcustom");
    right.setAttribute("title", "Rcustom");

    // Round 2: original order, new overrides. The ledger must adopt each
    // node's own edited value as its baseline.
    translateElement(
      root,
      labelMsg(["left", "right"], { left: "Lde", right: "Rde" }, { left: "L-de", right: "R-de" }),
      PRESERVE
    );
    check(left.getAttribute("title"), "Lde", "O3 round2 left override");
    check(right.getAttribute("title"), "Rde", "O3 round2 right override");

    // Round 3: titles omitted on both labels -> each returns to its own
    // application-edited baseline, never the other group's record.
    translateElement(
      root,
      {
        value: [
          '<form data-l10n-name="left"><label data-l10n-name="label">L</label></form>',
          '<form data-l10n-name="right"><label data-l10n-name="label">R</label></form>',
        ].join("\n"),
        attributes: null,
      },
      PRESERVE
    );
    check(left.getAttribute("title"), "Lcustom", "O3 left reverts to its own custom baseline");
    check(right.getAttribute("title"), "Rcustom", "O3 right reverts to its own custom baseline");
    check(left.appState.side, "left", "O3 left custom object property survives");
    check(right.appState.n, 2, "O3 right custom object property survives");

    leftClicks.click();
    rightClicks.click();
    check(leftClicks.count, 1, "O3 left listener still on the left original");
    check(rightClicks.count, 1, "O3 right listener still on the right original");
  }

  /* ---- O4: data-l10n-attrs grants extra attributes; revocation releases - */
  {
    const doc = documentFrom(
      createDocument,
      '<div id="root"><button data-l10n-name="b" data-l10n-attrs="data-x,data-y" data-x="base-x" data-y="base-y">B</button></div>'
    );
    const root = doc.getElementById("root");
    const button = root.querySelector('[data-l10n-name="b"]');

    translateElement(
      root,
      {
        value: '<button data-l10n-name="b" data-x="tr-x" data-y="tr-y" data-z="not-allowed">B</button>',
        attributes: null,
      },
      PRESERVE
    );
    check(button.getAttribute("data-x"), "tr-x", "O4 explicitly authorized data-x is localized");
    check(button.getAttribute("data-y"), "tr-y", "O4 explicitly authorized data-y is localized");
    check(button.hasAttribute("data-z"), false, "O4 attributes outside allow rules and grant are not copied");
    check(button.getAttribute("data-l10n-attrs"), "data-x,data-y", "O4 the grant attribute itself is untouched");

    // App narrows the grant to data-x only.
    button.setAttribute("data-l10n-attrs", "data-x");
    translateElement(
      root,
      {
        value: '<button data-l10n-name="b" data-x="tr-x" data-y="tr-y">B</button>',
        attributes: null,
      },
      PRESERVE
    );
    check(button.getAttribute("data-x"), "tr-x", "O4 still-granted data-x keeps its contribution");
    check(button.getAttribute("data-y"), "base-y", "O4 revoked data-y coverage releases the override to its base");

    // App removes the grant entirely; built-in allow rules still apply.
    button.removeAttribute("data-l10n-attrs");
    translateElement(
      root,
      {
        value: '<button data-l10n-name="b" data-x="tr-x" title="t">B</button>',
        attributes: null,
      },
      PRESERVE
    );
    check(button.getAttribute("data-x"), "base-x", "O4 ungranted custom data-x returns to its base");
    check(button.getAttribute("title"), "t", "O4 built-in allowed title still localizes without the grant");
  }

  /* ---- O5: input control state and undeclared attributes survive --------- */
  {
    const doc = documentFrom(
      createDocument,
      '<div id="root"><input data-l10n-name="q" type="text" name="q" maxlength="20" value="default"></div>'
    );
    const root = doc.getElementById("root");
    const input = root.querySelector('[data-l10n-name="q"]');
    // Simulate application/user state on the control.
    input.value = "typed by app";

    translateElement(
      root,
      { value: '<input data-l10n-name="q" placeholder="Search">', attributes: null },
      PRESERVE
    );

    check(input === root.querySelector('[data-l10n-name="q"]'), true, "O5 input original node reused");
    check(input.getAttribute("type"), "text", "O5 input type preserved");
    check(input.getAttribute("name"), "q", "O5 input name preserved");
    check(input.getAttribute("maxlength"), "20", "O5 input maxlength preserved");
    check(input.getAttribute("value"), "typed by app", "O5 input value state untouched by translation");
    check(input.value, "typed by app", "O5 input value property still holds application state");
    check(input.getAttribute("placeholder"), "Search", "O5 allowed placeholder attribute localized");
  }
}

/* ========================================================================= */
/* integration                                                               */
/* ========================================================================= */

function buildChainDocument(createDocument) {
  const doc = createDocument(
    [
      '<div id="grand" data-l10n-id="grand" title="grand-app">',
      '  <section id="mid" data-l10n-id="mid" data-l10n-name="mid" title="mid-app">',
      '    <button id="btn" data-l10n-id="btn" data-l10n-name="btn" title="btn-app">Go</button>',
      "  </section>",
      "</div>",
    ].join("\n")
  );
  return {
    doc,
    grand: doc.getElementById("grand"),
    mid: doc.getElementById("mid"),
    btn: doc.getElementById("btn"),
  };
}

function chainMessages(round) {
  if (round === 1) {
    return {
      grand: {
        value: '<section data-l10n-name="mid" title="grand-mid">Grand markup text</section>',
        attributes: [{ name: "title", value: "grand-self" }],
      },
      mid: {
        value: '<button data-l10n-name="btn" title="mid-btn">Mid markup</button>',
        attributes: [{ name: "title", value: "mid-self" }],
      },
      btn: {
        value: "Btn own text",
        attributes: [{ name: "title", value: "btn-self" }],
      },
    };
  }
  // Round 2: high layers drop their attribute contributions.
  return {
    grand: {
      value: '<section data-l10n-name="mid">Grand markup text</section>',
      attributes: null,
    },
    mid: {
      value: '<button data-l10n-name="btn">Mid markup</button>',
      attributes: [{ name: "title", value: "mid-self" }],
    },
    btn: {
      value: null,
      attributes: [{ name: "title", value: "btn-self" }],
    },
  };
}

function chainSignature(chain, clicks) {
  const { doc, grand, mid, btn } = chain;
  return {
    docRootFound: Boolean(doc.getElementById("grand")),
    midIsResultNode: grand.querySelector('[data-l10n-name="mid"]') === mid,
    btnIsResultNode: mid.querySelector('[data-l10n-name="btn"]') === btn,
    midParentIsGrand: mid.parentNode === grand,
    btnParentIsMid: btn.parentNode === mid,
    grandTitle: grand.getAttribute("title"),
    midTitle: mid.getAttribute("title"),
    btnTitle: btn.getAttribute("title"),
    midText: mid.textContent,
    btnText: btn.textContent,
    clickCount: clicks.count,
  };
}

async function runIntegration({ translateElement, DOMLocalization, createDocument, check }) {
  /* ---- I1: three-generation roots batched in both orders ----------------- */
  const signatures = [];
  for (const order of ["ancestor-first", "descendant-first"]) {
    const chain = buildChainDocument(createDocument);
    const { doc, grand, mid, btn } = chain;
    const clicks = clickCounter(doc, btn);
    const l10n = new DOMLocalization([], function* generateBundles() {}, PRESERVE);
    check(l10n.preserveNamed, true, `I1 ${order}: DOMLocalization accepted preserveNamed option`);

    const collected = l10n.getTranslatables(grand);
    // getTranslatables builds its array inside the VM module realm; copy the
    // primitive ids into this realm before handing the array to the runner's
    // deepStrictEqual (which also checks the array prototype).
    const collectedIds = [];
    for (let i = 0; i < collected.length; i += 1) {
      collectedIds.push(collected[i].id);
    }
    check(
      collectedIds,
      ["mid", "btn", "grand"],
      `I1 ${order}: getTranslatables returns descendants then root`
    );
    check(collected[0] === mid && collected[1] === btn && collected[2] === grand, true,
      `I1 ${order}: collected references are the original nodes`);

    const messages = chainMessages(1);
    const elements =
      order === "ancestor-first" ? [grand, mid, btn] : [btn, mid, grand];
    const translations =
      order === "ancestor-first"
        ? [messages.grand, messages.mid, messages.btn]
        : [messages.btn, messages.mid, messages.grand];

    l10n.applyTranslations(elements, translations);

    clicks.click();
    const sig = chainSignature(chain, clicks);
    signatures.push(sig);

    check(sig.midIsResultNode, true, `I1 ${order}: outer matching keeps the mid original in the result`);
    check(sig.btnIsResultNode, true, `I1 ${order}: nested named control remains the original node`);
    check(sig.midParentIsGrand, true, `I1 ${order}: mid is relocated under grand`);
    check(sig.btnParentIsMid, true, `I1 ${order}: btn stays under mid`);
    check(sig.grandTitle, "grand-self", `I1 ${order}: grand own attribute contribution wins on grand`);
    check(sig.midTitle, "mid-self", `I1 ${order}: sub-root self title outranks the outer grand contribution`);
    check(sig.btnTitle, "btn-self", `I1 ${order}: btn self title outranks the mid outer contribution`);
    check(sig.btnText, "Btn own text", `I1 ${order}: btn content is translated by its own root call only`);
    check(sig.midText, "Btn own text", `I1 ${order}: outer/mid markup text does not replace the sub-root content`);
    check(sig.clickCount, 1, `I1 ${order}: real click reaches the preserved btn listener`);
  }

  check(signatures[0], signatures[1], "I1 both batch orders produce identical final content, attributes and events");

  /* ---- I2: layered attribute release across two retranslation rounds ----- */
  {
    const chain = buildChainDocument(createDocument);
    const { doc, grand, mid, btn } = chain;
    const clicks = clickCounter(doc, btn);
    const l10n = new DOMLocalization([], function* generateBundles() {}, PRESERVE);
    const order = [grand, mid, btn];

    l10n.applyTranslations(order, [chainMessages(1).grand, chainMessages(1).mid, chainMessages(1).btn]);
    check(grand.getAttribute("title"), "grand-self", "I2 round1 grand title");
    check(mid.getAttribute("title"), "mid-self", "I2 round1 mid self title");
    check(btn.getAttribute("title"), "btn-self", "I2 round1 btn self title");

    // Round 2: grand drops both its own trait and its mid attribute; mid drops
    // its btn attribute but keeps its own title; btn keeps its own title and
    // value=null keeps its content.
    const m2 = chainMessages(2);
    l10n.applyTranslations(order, [m2.grand, m2.mid, m2.btn]);
    check(grand.getAttribute("title"), "grand-app", "I2 grand withdrawal reveals the grand application baseline");
    check(mid.getAttribute("title"), "mid-self", "I2 high grand layer removed: mid self contribution still effective");
    check(btn.getAttribute("title"), "btn-self", "I2 mid layer removed its btn trait: btn self contribution still effective");
    check(btn.textContent, "Btn own text", "I2 value=null on btn preserves its translated content");
    check(mid.querySelector('[data-l10n-name="btn"]') === btn, true, "I2 nodes stay original after round 2");

    // Round 3: every self layer is withdrawn too -> application baselines.
    l10n.applyTranslations(order, [
      m2.grand,
      { value: '<button data-l10n-name="btn">x</button>', attributes: null },
      { value: null, attributes: null },
    ]);
    check(grand.getAttribute("title"), "grand-app", "I2 all layers withdrawn: grand baseline restored");
    check(mid.getAttribute("title"), "mid-app", "I2 all layers withdrawn: mid baseline restored");
    check(btn.getAttribute("title"), "btn-app", "I2 all layers withdrawn: btn baseline restored");
    check(grand.querySelector('[data-l10n-name="mid"]') === mid && mid.querySelector('[data-l10n-name="btn"]') === btn, true,
      "I2 identity preserved through layered release rounds");

    clicks.click();
    check(clicks.count, 1, "I2 listener still fires after layered release rounds");
  }

  /* ---- I3: default mode (option omitted) keeps the clone behavior -------- */
  {
    const doc = createDocument(
      '<div id="outer" data-l10n-id="outer"><button data-l10n-id="inner" data-l10n-name="inner" title="app">Own content</button></div>'
    );
    const outer = doc.getElementById("outer");
    const inner = outer.firstChild;
    const clicks = clickCounter(doc, inner);

    const legacyL10n = new DOMLocalization([], function* generateBundles() {});
    check(legacyL10n.preserveNamed, false, "I3 DOMLocalization without options defaults to legacy overlay");
    check(legacyL10n.overlayOptions, null, "I3 no overlay options are forwarded by default");

    const outerMessage = {
      value: '<button data-l10n-name="inner" title="outer">Outer text</button>',
      attributes: null,
    };
    const innerMessage = { value: null, attributes: [{ name: "title", value: "self" }] };

    // Ancestor-first order, same pairing as the preserve case.
    legacyL10n.applyTranslations([outer, inner], [outerMessage, innerMessage]);

    const visible = outer.firstChild;
    check(visible !== inner, true, "I3 default mode clones the named node instead of preserving it");
    check(inner.parentNode === null, true, "I3 default mode detaches the original node");
    check(visible.localName, "button", "I3 default clone keeps the element type");
    check(visible.getAttribute("title"), "outer", "I3 default mode lets the outer markup overlay win on the clone");
    check(visible.textContent, "Outer text", "I3 default shallow overlay uses the outer text");

    // The listener was attached to the original; the clone has none.
    const cloneEvent = doc.createEvent("Event");
    cloneEvent.initEvent("click", true, true);
    visible.dispatchEvent(cloneEvent);
    check(clicks.count, 0, "I3 cloned result does not carry the original listener");

    const originalEvent = doc.createEvent("Event");
    originalEvent.initEvent("click", true, true);
    inner.dispatchEvent(originalEvent);
    check(clicks.count, 1, "I3 the detached original still responds to its own listener");
  }
}
