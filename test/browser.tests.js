import {
  Fragment,
  el,
  fragment,
  list,
  mount,
  setChildren,
  text,
  unmount,
} from "../esm/index.js";

// Browser checks for multi-root Fragment components, covering direct
// mount / unmount / setChildren manipulation and the keyed list path.
// The file is environment-agnostic: it renders its result into the
// document, so test/browser.mjs can run it in headless Chrome (dumped
// DOM) or in jsdom.

const failures = [];

function ok(condition, message) {
  if (!condition) {
    failures.push(message);
  }
}

function equal(actual, expected, message) {
  if (actual !== expected) {
    failures.push(`${message}: expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
  }
}

function deepEqual(actual, expected, message) {
  if (JSON.stringify(actual) !== JSON.stringify(expected)) {
    failures.push(`${message}: expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
  }
}

function reset() {
  setChildren(document.body, []);
}

// --- direct manipulation -------------------------------------------------

reset();

// a logical component outputs consecutive siblings without a wrapper
const field = fragment(
  text("Name: "),
  el("input"),
  el("p.error", "required"),
);

ok(field instanceof Fragment, "fragment() creates a Fragment");

mount(document.body, field);
equal(
  document.body.innerHTML,
  'Name: <input><p class="error">required</p>',
  "mount renders the whole range",
);

unmount(document.body, field);
equal(document.body.innerHTML, "", "unmount removes the whole range");

mount(document.body, field);
equal(
  document.body.innerHTML,
  'Name: <input><p class="error">required</p>',
  "remount restores the whole range",
);
unmount(document.body, field);

// empty fragment and multi-root -> empty -> multi-root transitions
reset();

const changing = fragment(el("b", "a"), el("i", "b"));

mount(document.body, changing);
equal(document.body.innerHTML, "<b>a</b><i>b</i>", "two roots render");

setChildren(changing);
equal(document.body.innerHTML, "", "fragment content can go empty");

setChildren(changing, el("u", "c"));
equal(document.body.innerHTML, "<u>c</u>", "fragment content comes back");

setChildren(changing, el("b", "d"), el("i", "e"));
equal(document.body.innerHTML, "<b>d</b><i>e</i>", "and back to multi-root");

unmount(document.body, changing);
equal(document.body.innerHTML, "", "unmounted clean");

// moving a fragment moves its whole contiguous range, siblings stay put
reset();

const inner = fragment(el("em", "in1"), el("em", "in2"));
const outer = fragment(el("b", "before"), inner, el("b", "after"));
const sibling = el("u", "sibling");

mount(document.body, outer);
mount(document.body, sibling);
mount(document.body, outer); // move to the end
equal(
  document.body.innerHTML,
  "<u>sibling</u><b>before</b><em>in1</em><em>in2</em><b>after</b>",
  "nested fragment range moves as one, sibling not captured",
);

unmount(document.body, outer);
equal(document.body.innerHTML, "<u>sibling</u>", "nested range unmounted");
unmount(document.body, sibling);

// lifecycle: real mount / unmount fire hooks exactly once,
// reordering does not produce a fake unmount
reset();

const events = [];

function Hooked(name) {
  this.el = el("input");
  this.onmount = function () {
    events.push(name + ":onmount");
  };
  this.onunmount = function () {
    events.push(name + ":onunmount");
  };
}

const fragA = fragment(el("label", "A"), new Hooked("a"));
const fragB = fragment(el("label", "B"), new Hooked("b"));

setChildren(document.body, [fragA, fragB]);
setChildren(document.body, [fragB, fragA]); // reorder only
equal(
  document.body.innerHTML,
  "<label>B</label><input><label>A</label><input>",
  "setChildren reorders fragment ranges",
);

unmount(document.body, fragA);
unmount(document.body, fragB);

deepEqual(
  events,
  ["a:onmount", "b:onmount", "a:onunmount", "b:onunmount"],
  "hooks fire exactly once per real mount / unmount",
);

// --- keyed list path -----------------------------------------------------

reset();

let innerMounted = 0;
let innerUnmounted = 0;

function Inner() {
  this.el = el("em.hint", "!");
  this.onmount = function () {
    innerMounted++;
  };
  this.onunmount = function () {
    innerUnmounted++;
  };
}

class Row extends Fragment {
  constructor() {
    const input = el("input");
    const error = el("span.err");
    super(text("row: "), input, error, new Inner());
    this.input = input;
    this.error = error;
  }
  update(data) {
    this.input.name = data.id;
    this.error.textContent = data.error || "";
  }
}

const rows = list("div", Row, "id");

mount(document.body, rows);
rows.update([{ id: "a", error: "ea" }, { id: "b" }, { id: "c" }]);

const viewA = rows.views[0];
const viewB = rows.views[1];
const viewC = rows.views[2];

viewA.input.value = "typed";

rows.update([{ id: "c" }, { id: "a", error: "ea2" }, { id: "b" }]);

ok(rows.views[0] === viewC, "list reorder keeps view instance (c)");
ok(rows.views[1] === viewA, "list reorder keeps view instance (a)");
ok(rows.views[2] === viewB, "list reorder keeps view instance (b)");
equal(viewA.input.value, "typed", "input state preserved over reorder");
equal(innerMounted, 3, "no extra mount on reorder");
equal(innerUnmounted, 0, "no fake unmount on reorder");

const names = Array.prototype.map.call(
  rows.el.querySelectorAll("input"),
  function (input) {
    return input.name;
  },
);
deepEqual(names, ["c", "a", "b"], "DOM order follows data");

rows.update([{ id: "b" }]);
equal(innerUnmounted, 2, "removed rows unmounted exactly once");

rows.update([]);
equal(rows.el.innerHTML, "", "list can go empty");

rows.update([{ id: "d" }]);
equal(rows.el.querySelectorAll("input").length, 1, "list comes back");

unmount(document.body, rows);
equal(innerMounted, innerUnmounted, "every mount paired with an unmount");
equal(document.body.innerHTML, "", "list unmounted clean");

// --- result --------------------------------------------------------------

const pre = document.createElement("pre");

pre.id = "result";
pre.textContent = failures.length
  ? `FRAGMENT_BROWSER_TESTS_FAIL\n${failures.join("\n")}`
  : "FRAGMENT_BROWSER_TESTS_OK";

document.body.appendChild(pre);
