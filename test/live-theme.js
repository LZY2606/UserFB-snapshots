import { define, html, createTheme } from "../src/index.js";

/*
 * End-to-end checks for the live theme system. Runs in a real browser through
 * `node task_support/run.mjs target` - every assertion below reads actual
 * computed styles, DOM node identities, render counters or stylesheet
 * identities. Both the constructable stylesheet path and the <style> element
 * fallback are exercised.
 */

const frame = () =>
  new Promise((resolve) =>
    requestAnimationFrame(() => requestAnimationFrame(resolve)),
  );

const RED = "rgb(255, 0, 0)";
const GREEN = "rgb(0, 128, 0)";
const BLUE = "rgb(0, 0, 255)";
const ORANGE = "rgb(255, 165, 0)";
const PURPLE = "rgb(128, 0, 128)";
const BLACK = "rgb(0, 0, 0)";

const ORDINARY_CSS = [
  "p.accent{color:var(--accent)}",
  "p.space{padding-top:var(--space)}",
  "p.radius{border-radius:var(--radius)}",
].join("");

let cardRenders = 0;
let plainRenders = 0;

/* Themes selected per instance through a writable string property. */
const themeRegistry = {};

define({
  tag: "lt-card",
  themeKey: "leaf",
  note: "note",
  render: ({ themeKey, note }) => {
    cardRenders += 1;
    return html`
      <input value="edit me" />
      <p class="accent">accent</p>
      <p class="space">space</p>
      <p class="radius">radius</p>
      <span class="note">${note}</span>
    `.style(themeRegistry[themeKey] || null, ORDINARY_CSS);
  },
});

/*
 * Shadow-DOM component used with adoptedStyleSheets switched off before its
 * first render, so the engine takes the <style> element fallback path.
 */
define({
  tag: "lt-plain",
  themeKey: "leaf",
  note: "note",
  render: ({ themeKey, note }) => {
    plainRenders += 1;
    return html`
      <input value="edit me" />
      <p class="accent">accent</p>
      <p class="space">space</p>
      <span class="note">${note}</span>
    `.style(themeRegistry[themeKey] || null, ORDINARY_CSS);
  },
});

function colorOf(root) {
  return getComputedStyle(root.querySelector(".accent")).color;
}
function spaceOf(root) {
  return getComputedStyle(root.querySelector(".space")).paddingTop;
}
function radiusOf(root) {
  return getComputedStyle(root.querySelector(".radius")).borderRadius;
}

/* Theme sheets always expose --accent on their :host rule; the external
 * fixture sheet below only declares --external, so it is never matched. */
function findThemeSheet(root) {
  return root.adoptedStyleSheets.find(
    (sheet) =>
      sheet.cssRules.length > 0 &&
      sheet.cssRules[0].selectorText === ":host" &&
      sheet.cssRules[0].style.getPropertyValue("--accent") !== "",
  );
}

async function mountCard() {
  const el = document.createElement("lt-card");
  document.body.appendChild(el);
  await frame();
  return el;
}

function fails(fn, label) {
  let threw = false;
  try {
    fn();
  } catch (error) {
    threw = true;
  }
  check.ok(threw, label);
}

let check;

export async function run(assert) {
  check = assert;

  /* -------------------------------------------------------------- */
  /* Theme graph: base -> mid -> leaf (three levels of inheritance) */
  /* -------------------------------------------------------------- */
  const base = createTheme({
    "--accent": RED,
    "--space": "4px",
    "--radius": "3px",
  });
  const mid = base.fork({ "--accent": GREEN });
  const leaf = mid.fork({ "--space": "12px" });

  themeRegistry.leaf = leaf;
  themeRegistry.warm = null;
  themeRegistry.cool = null;
  themeRegistry.twin = null;
  themeRegistry.none = null;

  const el1 = await mountCard();
  const el2 = await mountCard();
  const root1 = el1.shadowRoot;
  const root2 = el2.shadowRoot;

  /* Three-layer inheritance through real computed styles. */
  check.equal(colorOf(root1), GREEN, "leaf inherits mid accent override");
  check.equal(spaceOf(root1), "12px", "leaf uses its own space override");
  check.equal(radiusOf(root1), "3px", "leaf inherits base radius twice over");
  check.equal(colorOf(root2), GREEN, "second instance inherits the same chain");

  /* Two instances share one live sheet for one theme inside the document. */
  const leafSheet = findThemeSheet(root1);
  check.ok(
    leafSheet instanceof CSSStyleSheet,
    "theme uses a constructable sheet",
  );
  check.equal(
    findThemeSheet(root2),
    leafSheet,
    "both instances share the theme sheet",
  );

  /* External adoptedStyleSheets keep identity and relative order, and the
   * ordinary string argument keeps its own engine-managed sheet. */
  const external = new CSSStyleSheet();
  external.replaceSync(":host{--external:kept}");
  const ordinarySheet = root1.adoptedStyleSheets.find(
    (sheet) => sheet !== leafSheet,
  );
  root1.adoptedStyleSheets = [external, ...root1.adoptedStyleSheets];

  el1.note = "first note";
  await frame();
  check.equal(
    root1.adoptedStyleSheets[0],
    external,
    "external CSSStyleSheet stays first after render",
  );
  check.ok(
    root1.adoptedStyleSheets.includes(ordinarySheet),
    "ordinary string sheet retained",
  );

  /* -------------------------------------------------------------- */
  /* Live updates: no re-render, no input rebuild, selection kept   */
  /* -------------------------------------------------------------- */
  const input = root1.querySelector("input");
  input.value = "edited text";
  input.setSelectionRange(2, 6);

  const rendersBeforeUpdate = cardRenders;
  let replaceSyncCalls = 0;
  const originalReplaceSync = CSSStyleSheet.prototype.replaceSync;
  CSSStyleSheet.prototype.replaceSync = function spy(...args) {
    replaceSyncCalls += 1;
    return originalReplaceSync.apply(this, args);
  };

  /* base changes a variable that mid overrides: leaf must be untouched. */
  base.update({ "--accent": BLUE });
  check.equal(
    replaceSyncCalls,
    0,
    "shadowed parent update rewrites no stylesheet resource",
  );
  CSSStyleSheet.prototype.replaceSync = originalReplaceSync;

  check.equal(colorOf(root1), GREEN, "masked accent does not change");
  check.equal(
    cardRenders,
    rendersBeforeUpdate,
    "theme update does not re-render",
  );
  check.equal(
    root1.querySelector("input"),
    input,
    "input node identity preserved",
  );
  check.equal(input.value, "edited text", "input value preserved");
  check.equal(input.selectionStart, 2, "input selection start preserved");
  check.equal(input.selectionEnd, 6, "input selection end preserved");

  /* An effective change is readable synchronously, before any frame. */
  mid.update({ "--accent": ORANGE });
  check.equal(
    colorOf(root1),
    ORANGE,
    "effective accent readable right after update()",
  );
  check.equal(
    colorOf(root2),
    ORANGE,
    "shared theme reaches every bound instance",
  );
  check.equal(cardRenders, rendersBeforeUpdate, "still no re-render");

  /* -------------------------------------------------------------- */
  /* Deleting a local override re-exposes the parent value          */
  /* -------------------------------------------------------------- */
  mid.update({ "--accent": null });
  check.equal(colorOf(root1), BLUE, "deleted override reveals base accent");
  mid.update({ "--never-declared": null });
  check.equal(
    colorOf(root1),
    BLUE,
    "deleting an absent override is a no-op",
  );

  /* -------------------------------------------------------------- */
  /* Invalid batches are rejected atomically                        */
  /* -------------------------------------------------------------- */
  fails(() => base.update({ "--Bad-Name": "x" }), "uppercase key rejected");
  fails(
    () => base.update({ "--1starts-digit": "x" }),
    "digit start rejected",
  );
  fails(() => base.update({ "-accent": "x" }), "single dash prefix rejected");
  fails(() => base.update({ "--accent": 5 }), "numeric value rejected");
  fails(() => base.update({ "--accent": "" }), "empty string rejected");
  fails(() => base.update(null), "null patch rejected");
  fails(() => createTheme({ "--accent": "" }), "invalid initial rejected");
  fails(
    () => createTheme({}, { not: "a theme" }),
    "foreign parent rejected",
  );
  fails(
    () => base.fork({ "--accent": "red", "--Bad": "x" }),
    "invalid fork batch rejected",
  );

  /* Mixed valid+invalid batch: nothing from it lands. */
  fails(
    () => base.update({ "--space": "99px", "--Bad": "x" }),
    "mixed batch rejected",
  );
  check.equal(spaceOf(root1), "12px", "rejected batch changes nothing");
  check.equal(colorOf(root1), BLUE, "rejected batch keeps earlier state");

  /* -------------------------------------------------------------- */
  /* Rebase: swap warm parent for cool parent, keep local overrides */
  /* -------------------------------------------------------------- */
  const warm = createTheme({ "--accent": RED, "--space": "4px" });
  const cool = createTheme({ "--accent": PURPLE, "--space": "8px" });
  const derived = warm.fork({ "--space": "20px" });

  themeRegistry.warm = derived;
  el1.themeKey = "warm";
  await frame();
  check.equal(colorOf(el1.shadowRoot), RED, "derived reads warm accent");
  check.equal(
    spaceOf(el1.shadowRoot),
    "20px",
    "derived keeps its local space override",
  );

  derived.rebase(cool);
  check.equal(
    colorOf(el1.shadowRoot),
    PURPLE,
    "rebase switches the inherited accent",
  );
  check.equal(
    spaceOf(el1.shadowRoot),
    "20px",
    "rebase preserves local overrides",
  );

  warm.update({ "--accent": GREEN });
  check.equal(
    colorOf(el1.shadowRoot),
    PURPLE,
    "old parent updates stop affecting the rebased theme",
  );
  cool.update({ "--accent": ORANGE });
  check.equal(
    colorOf(el1.shadowRoot),
    ORANGE,
    "new parent updates flow through live",
  );

  /* Cycle and foreign-parent failures leave the relation untouched. */
  const grandchild = derived.fork({ "--space": "30px" });
  fails(() => derived.rebase({}), "plain object parent rejected");
  fails(() => derived.rebase(derived), "self rebase rejected");
  fails(() => derived.rebase(grandchild), "descendant rebase rejected");
  check.equal(
    colorOf(el1.shadowRoot),
    ORANGE,
    "failed rebases keep the current parent",
  );
  check.equal(
    spaceOf(el1.shadowRoot),
    "20px",
    "failed rebases keep local overrides",
  );

  /* Rebase onto null detaches inheritance; rebasing back reconnects. */
  derived.rebase(null);
  check.equal(
    colorOf(el1.shadowRoot),
    BLACK,
    "detached theme leaves var() unresolved",
  );
  check.equal(
    spaceOf(el1.shadowRoot),
    "20px",
    "local values survive the detach",
  );
  derived.rebase(cool);
  check.equal(colorOf(el1.shadowRoot), ORANGE, "rebase back restores parent");

  /* -------------------------------------------------------------- */
  /* Distinct theme objects never share a sheet, even with same text */
  /* -------------------------------------------------------------- */
  const twin = createTheme({
    "--accent": ORANGE,
    "--space": "20px",
  });
  themeRegistry.twin = twin;
  el2.themeKey = "twin";
  await frame();
  check.ok(
    findThemeSheet(el2.shadowRoot) !== findThemeSheet(el1.shadowRoot),
    "equal CSS text from different theme objects gets separate sheets",
  );
  el2.themeKey = "leaf";
  await frame();

  /* -------------------------------------------------------------- */
  /* Template switches theme or drops it: old association removed    */
  /* -------------------------------------------------------------- */
  themeRegistry.cool = cool;
  const previousSheet = findThemeSheet(el1.shadowRoot);
  el1.themeKey = "cool";
  await frame();
  const coolSheet = findThemeSheet(el1.shadowRoot);
  check.ok(coolSheet !== previousSheet, "theme switch attaches the new sheet");
  check.ok(
    !el1.shadowRoot.adoptedStyleSheets.includes(previousSheet),
    "theme switch removes the old sheet",
  );
  check.equal(colorOf(el1.shadowRoot), ORANGE, "switched theme is effective");
  check.equal(
    el1.shadowRoot.adoptedStyleSheets[0],
    external,
    "external sheet identity and order kept across the switch",
  );

  /* Ordinary render with the same theme must not re-attach anything. */
  const sheetsSnapshot = el1.shadowRoot.adoptedStyleSheets.slice();
  el1.note = "second note";
  await frame();
  const afterRender = el1.shadowRoot.adoptedStyleSheets;
  check.ok(
    afterRender.length === sheetsSnapshot.length &&
      afterRender.every((sheet, index) => sheet === sheetsSnapshot[index]),
    "ordinary render does not duplicate or replace sheets",
  );

  el1.themeKey = "none";
  await frame();
  check.ok(
    !findThemeSheet(el1.shadowRoot),
    "dropping the theme removes its sheet",
  );
  check.ok(
    el1.shadowRoot.adoptedStyleSheets.includes(ordinarySheet),
    "ordinary styles remain after the theme is dropped",
  );
  el1.themeKey = "cool";
  await frame();
  check.ok(findThemeSheet(el1.shadowRoot), "theme can be re-attached");

  /* -------------------------------------------------------------- */
  /* Disconnect: offline edits leave no sheet, reconnect catches up  */
  /* -------------------------------------------------------------- */
  const sharedSheet = findThemeSheet(root2);
  el2.remove();
  await frame();
  check.ok(
    !root2.adoptedStyleSheets.includes(sharedSheet),
    "disconnect releases the theme sheet",
  );

  leaf.update({ "--space": "44px" });
  check.ok(
    !root2.adoptedStyleSheets.includes(sharedSheet),
    "offline updates keep the sheet detached",
  );

  document.body.appendChild(el2);
  await frame();
  check.equal(
    findThemeSheet(root2),
    sharedSheet,
    "reconnect reuses the shared live sheet",
  );
  check.equal(spaceOf(root2), "44px", "reconnect reads the latest value");
  check.equal(
    root2.adoptedStyleSheets.filter((sheet) => sheet === sharedSheet).length,
    1,
    "reconnect attaches the sheet exactly once",
  );
  check.equal(
    root2.querySelector("input").value,
    "edit me",
    "reconnect keeps the original input nodes",
  );

  /* -------------------------------------------------------------- */
  /* Fallback backend: <style> element without adoptedStyleSheets    */
  /* -------------------------------------------------------------- */
  const plain = document.createElement("lt-plain");
  const plainRoot = plain.attachShadow({ mode: "open" });
  /* Writable own data property: engine reads undefined and never throws. */
  Object.defineProperty(plainRoot, "adoptedStyleSheets", {
    configurable: true,
    writable: true,
    value: undefined,
  });
  document.body.appendChild(plain);
  await frame();

  const themeStyle = () =>
    plainRoot.querySelector("style[data-hybrids-theme]");
  check.ok(themeStyle(), "fallback uses a marked theme style element");
  check.equal(colorOf(plainRoot), BLUE, "fallback computed accent");
  check.equal(spaceOf(plainRoot), "44px", "fallback computed space");

  const styleTextBefore = themeStyle().textContent;
  /* Masked update (leaf shadows --space locally) must not rewrite it. */
  base.update({ "--space": "9px" });
  check.equal(
    themeStyle().textContent,
    styleTextBefore,
    "fallback skips rewriting unchanged resources",
  );

  const rendersBeforeFallbackUpdate = plainRenders;
  leaf.update({ "--space": "55px" });
  check.equal(spaceOf(plainRoot), "55px", "fallback live update works");
  check.ok(
    themeStyle().textContent !== styleTextBefore,
    "fallback rewrites only on real changes",
  );
  check.equal(
    plainRenders,
    rendersBeforeFallbackUpdate,
    "fallback theme updates do not re-render",
  );

  /* Theme switch and removal on the fallback path. */
  themeRegistry.leaf = cool;
  plain.themeKey = "leaf";
  await frame();
  check.equal(colorOf(plainRoot), ORANGE, "fallback theme switch applies");
  check.equal(
    plainRoot.querySelectorAll("style[data-hybrids-theme]").length,
    1,
    "fallback switch leaves no duplicate style elements",
  );
  plain.themeKey = "none";
  await frame();
  check.ok(
    !themeStyle(),
    "fallback theme removal deletes its style element",
  );
  plain.themeKey = "leaf";
  await frame();
  check.ok(themeStyle(), "fallback theme re-attach works");
  themeRegistry.leaf = leaf;
  plain.themeKey = "leaf";
  await frame();

  /* Disconnect / reconnect on the fallback path. */
  plain.remove();
  await frame();
  check.ok(
    !themeStyle(),
    "fallback disconnect removes the style element",
  );
  leaf.update({ "--space": "77px" });
  document.body.appendChild(plain);
  await frame();
  check.ok(
    themeStyle(),
    "fallback reconnect re-adds the style element",
  );
  check.equal(
    spaceOf(plainRoot),
    "77px",
    "fallback reconnect shows the latest value",
  );
  check.equal(
    plainRoot.querySelectorAll("style[data-hybrids-theme]").length,
    1,
    "fallback reconnect accumulates no style elements",
  );
  check.equal(
    plainRoot.querySelector("input").value,
    "edit me",
    "fallback reconnect keeps the original input",
  );

  el1.remove();
  el2.remove();
  plain.remove();
}
