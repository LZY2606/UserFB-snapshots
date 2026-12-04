import { test } from "node:test";
import { Window } from "../testdata/dom-runtime/packages/happy-dom/lib/index.js";
import * as PropertySymbol from "../testdata/dom-runtime/packages/happy-dom/lib/PropertySymbol.js";
import { verify } from "./checks.mjs";

// bootstrap globals (components evaluate some globals at import time)
const bootstrap = new Window({ url: "https://bootstrap.local/" });
for (const name of [
  "window", "document", "Node", "Element", "HTMLElement", "HTMLDocument",
  "Document", "HTMLBodyElement", "HTMLInputElement", "HTMLButtonElement",
  "HTMLAnchorElement", "HTMLFormElement", "Event", "CustomEvent",
  "KeyboardEvent", "MouseEvent", "ResizeObserver", "IntersectionObserver",
  "MutationObserver", "getComputedStyle", "requestAnimationFrame",
  "cancelAnimationFrame", "navigator",
]) {
  const value = name === "window"
    ? bootstrap
    : name === "document"
    ? bootstrap.document
    : typeof bootstrap[name] === "function" &&
        ["getComputedStyle", "requestAnimationFrame", "cancelAnimationFrame"]
          .includes(name)
    ? bootstrap[name].bind(bootstrap)
    : bootstrap[name];
  if (value !== undefined) {
    Object.defineProperty(globalThis, name, {
      value,
      configurable: true,
      writable: true,
    });
  }
}

const { default: Modal } = await import("../src/components/modal.ts");
const { default: Dropdown } = await import("../src/components/dropdown.ts");
const { default: PopupSession } = await import(
  "../src/components/popup-session.ts"
);

// every test gets two brand new, independent windows / documents.
// BSN resolves the "active document" through globalThis, so the primary
// window is installed globally for the duration of each (sequential) test.
const GLOBAL_NAMES = [
  "window", "document", "Node", "Element", "HTMLElement", "HTMLDocument",
  "Document", "HTMLBodyElement", "HTMLInputElement", "HTMLButtonElement",
  "HTMLAnchorElement", "HTMLFormElement", "Event", "CustomEvent",
  "KeyboardEvent", "MouseEvent", "ResizeObserver", "IntersectionObserver",
  "MutationObserver", "getComputedStyle", "requestAnimationFrame",
  "cancelAnimationFrame", "navigator",
];

const installGlobals = (win) => {
  for (const name of GLOBAL_NAMES) {
    const value = name === "window"
      ? win
      : name === "document"
      ? win.document
      : typeof win[name] === "function" &&
          ["getComputedStyle", "requestAnimationFrame", "cancelAnimationFrame"]
            .includes(name)
      ? win[name].bind(win)
      : win[name];
    if (value !== undefined) {
      Object.defineProperty(globalThis, name, {
        value,
        configurable: true,
        writable: true,
      });
    }
  }
};

const createDomPair = () => {
  const winA = new Window({ url: "https://doc-a.local/" });
  const winB = new Window({ url: "https://doc-b.local/" });
  installGlobals(winA);
  const key = (win, type, code, init = {}) =>
    win.document.dispatchEvent(
      new win.KeyboardEvent(type, {
        code,
        bubbles: true,
        cancelable: true,
        ...init,
      }),
    );
  const listenerCount = (win, type) =>
    win.document[PropertySymbol.listeners].bubbling.get(type)?.length || 0;
  return {
    winA,
    winB,
    keydown: (win, code, init) => key(win, "keydown", code, init),
    keyup: (win, code, init) => key(win, "keyup", code, init),
    listenerCount,
    shutdown: async () => {
      await winA.happyDOM.abort();
      await winB.happyDOM.abort();
    },
  };
};

const buildEditFixture = (doc) => {
  doc.body.innerHTML = `
    <button id="opener">open</button>
    <div id="m1" class="modal" tabindex="-1"><div class="modal-dialog">
      <input id="m1-in"><button id="m1-ok">ok</button>
    </div></div>
    <div id="m2" class="modal" tabindex="-1"><div class="modal-dialog">
      <button id="m2-yes">yes</button><button id="m2-no" disabled>no</button>
      <div class="dropdown" id="dd-wrap">
        <button id="dd-btn" data-bs-toggle="dropdown">menu</button>
        <div class="dropdown-menu">
          <button class="dropdown-item" id="dd-i1">i1</button>
          <button class="dropdown-item" id="dd-i2" disabled>i2</button>
        </div>
      </div>
    </div></div>`;
  return {
    opener: doc.querySelector("#opener"),
    m1: doc.querySelector("#m1"),
    m2: doc.querySelector("#m2"),
    ddBtn: doc.querySelector("#dd-btn"),
  };
};

// node:test schedules tests concurrently; BSN reads globalThis.document,
// so each test body runs behind a simple promise-chain mutex.
let queue = Promise.resolve();
const serial = (fn) => async (context) => {
  const previous = queue;
  let release;
  queue = new Promise((resolve) => {
    release = resolve;
  });
  await previous;
  try {
    return await fn(context);
  } finally {
    release();
  }
};

test.after(async () => {
  await bootstrap.happyDOM.abort();
});

// 1. three-layer tree: staged Escape, explicit parent hide, veto, retry
test("three layer close veto and retry", serial(async () => {
  const dom = createDomPair();
  try {
    await verify(async (check) => {
      const { winA } = dom;
      const doc = winA.document;
      const { opener, m1, m2, ddBtn } = buildEditFixture(doc);
      const modal1 = new Modal(m1, { backdrop: false });
      const modal2 = new Modal(m2, { backdrop: false });
      const dropdown = new Dropdown(ddBtn);
      const session = new PopupSession();
      session.attach(modal1, { parent: null, returnFocus: opener });
      session.attach(modal2, { parent: modal1 });
      session.attach(dropdown, { parent: modal2 });

      opener.focus();
      modal1.show();
      modal2.show();
      dropdown.show();
      check(dropdown.open && m1.classList.contains("show") &&
        m2.classList.contains("show"), "all three layers open");
      check(m2.contains(doc.activeElement), "top layer owns initial focus");

      // deepest layer owns Escape: dropdown first, then each modal in turn
      dom.keydown(winA, "Escape");
      check(dropdown.open === false, "first Escape closes dropdown only");
      check(m2.classList.contains("show") && m1.classList.contains("show"),
        "parent modals stay open on dropdown Escape");
      check(doc.activeElement === ddBtn,
        "focus returns to the dropdown button");

      dom.keydown(winA, "Escape");
      check(!m2.classList.contains("show") && m1.classList.contains("show"),
        "second Escape closes confirm modal only");
      check(doc.activeElement === m1,
        "focus uses the layer previousActive (parent modal container)");

      dom.keydown(winA, "Escape");
      check(!m1.classList.contains("show"), "third Escape closes root modal");
      check(doc.activeElement === opener,
        "focus restored once to returnFocus");
      check(doc.body.style.overflow === "", "scroll lock released");

      // explicit hide of a parent with the whole subtree open
      modal1.show();
      modal2.show();
      dropdown.show();
      const order = [];
      const events = { dd: [], m2: [], m1: [] };
      ddBtn.parentElement.addEventListener("hide.bs.dropdown", (e) => {
        order.push("dd");
        events.dd.push(e);
      });
      m2.addEventListener("hide.bs.modal", (e) => {
        order.push("m2");
        events.m2.push(e);
      });
      m1.addEventListener("hide.bs.modal", (e) => {
        order.push("m1");
        events.m1.push(e);
      });
      const veto = (e) => e.preventDefault();
      m2.addEventListener("hide.bs.modal", veto);

      doc.querySelector("#m2-yes").focus();
      const snapshot = {
        ddOpen: dropdown.open,
        m2Show: m2.classList.contains("show"),
        m1Show: m1.classList.contains("show"),
        m2AriaModal: m2.getAttribute("aria-modal"),
        m2AriaHidden: m2.getAttribute("aria-hidden"),
        active: doc.activeElement,
        overflow: doc.body.style.overflow,
      };
      modal1.hide(); // explicit parent hide
      check(order.join(",") === "dd,m2",
        "hide events fire deepest first, veto stops before the parent event");
      check(events.dd.length === 1 && events.m2.length === 1 &&
        events.m1.length === 0, "each layer emits at most once per attempt");
      check(dropdown.open === snapshot.ddOpen &&
        m2.classList.contains("show") === snapshot.m2Show &&
        m1.classList.contains("show") === snapshot.m1Show,
        "veto keeps every show class untouched");
      check(m2.getAttribute("aria-modal") === snapshot.m2AriaModal &&
        m2.getAttribute("aria-hidden") === snapshot.m2AriaHidden,
        "veto keeps aria attributes untouched");
      check(doc.activeElement === snapshot.active,
        "veto keeps focus untouched");
      check(doc.body.style.overflow === snapshot.overflow,
        "veto keeps scroll lock untouched");
      check(!doc.querySelector(".popup-session-backdrop") ||
        doc.querySelector(".popup-session-backdrop").isConnected,
        "veto keeps the backdrop in place");

      // remove veto and retry: fresh event objects must make it succeed
      m2.removeEventListener("hide.bs.modal", veto);
      modal1.hide();
      check(order.join(",") === "dd,m2,dd,m2,m1",
        "retry walks the whole chain again");
      check(events.dd[0] !== events.dd[1] && events.m2[0] !== events.m2[1],
        "retry never reuses an already defaultPrevented event object");
      check(!dropdown.open && !m2.classList.contains("show") &&
        !m1.classList.contains("show"), "retry closes every layer");
      check(m2.getAttribute("aria-hidden") === "true" &&
        !m2.hasAttribute("aria-modal"), "hidden aria state applied");
      check(doc.activeElement === opener,
        "single focus restoration on success");
      check(doc.body.style.overflow === "",
        "scroll lock restored after close");
      session.dispose();
    });
  } finally {
    await dom.shutdown();
  }
}));

// 2. parent/child split across two documents: relocation + composition input
test("cross document relocation and composition lock", serial(async () => {
  const dom = createDomPair();
  try {
    await verify(async (check) => {
      const { winA, winB } = dom;
      const doc1 = winA.document;
      const doc2 = winB.document;
      doc1.body.innerHTML = `
        <button id="opener">open</button>
        <div id="m1" class="modal" tabindex="-1"><div class="modal-dialog">
          <input id="m1-in">
          <div class="dropdown" id="dd-wrap">
            <button id="dd-btn" data-bs-toggle="dropdown">menu</button>
            <div class="dropdown-menu" id="dd-menu">
              <button class="dropdown-item" id="dd-i1">i1</button>
            </div>
          </div>
        </div></div>`;
      doc2.body.innerHTML = '<div id="host"></div><div id="host2"></div>';

      const opener = doc1.querySelector("#opener");
      const m1 = doc1.querySelector("#m1");
      const input = doc1.querySelector("#m1-in");
      const menu = doc1.querySelector("#dd-menu");
      const modal1 = new Modal(m1, { backdrop: false });
      const dropdown = new Dropdown(doc1.querySelector("#dd-btn"));
      const session = new PopupSession();
      session.attach(modal1, { parent: null, returnFocus: opener });
      session.attach(dropdown, { parent: modal1 });

      opener.focus();
      modal1.show();
      dropdown.show();
      check(dom.listenerCount(winA, "keydown") === 1 &&
        dom.listenerCount(winB, "keydown") === 0,
        "handlers live in the layer owner document");
      check(doc1.body.style.overflow === "hidden", "doc A scroll locked");

      // composition starts in the old document, survives node adoption and
      // is only released by compositionend in the new document
      input.dispatchEvent(new winA.Event("compositionstart", {
        bubbles: true,
      }));
      dom.keydown(winA, "Escape");
      check(dropdown.open,
        "composition lock blocks keyboard close before relocation");

      session.relocate(modal1, doc2.querySelector("#host"));
      check(m1.ownerDocument === doc2 && m1.parentElement.id === "host",
        "modal popup node adopted into the second document");
      check(menu.ownerDocument === doc2,
        "physically contained dropdown menu travels with the node");
      check(dom.listenerCount(winA, "keydown") === 0 &&
        dom.listenerCount(winA, "compositionstart") === 0,
        "old document handlers removed with no leftovers");
      check(dom.listenerCount(winB, "keydown") === 1 &&
        dom.listenerCount(winB, "compositionstart") === 1,
        "new document receives exactly one handler set");
      check(doc1.body.style.overflow === "",
        "doc A restored to its pre-session styles");
      check(doc2.body.style.overflow === "hidden", "doc B scroll locked");
      check(!!doc2.querySelector(".popup-session-backdrop"),
        "doc B keeps its own backdrop");

      // the same composition lock keeps working across the document boundary
      dom.keydown(winB, "Escape");
      check(dropdown.open && m1.classList.contains("show"),
        "lock survives relocation; Escape still blocked in the new document");
      input.dispatchEvent(new winB.Event("compositionend", {
        bubbles: true,
      }));
      dom.keydown(winB, "Escape");
      check(!dropdown.open,
        "compositionend in the new document releases the same lock");

      // the old document must no longer drive the migrated layer
      dropdown.show();
      dom.keydown(winA, "Escape");
      check(dropdown.open && m1.classList.contains("show"),
        "old document Escape no longer controls the layer");
      dom.keydown(winB, "Escape");
      check(!dropdown.open && m1.classList.contains("show"),
        "owning document Escape closes the dropdown alone");
      check(doc2.activeElement === doc2.querySelector("#dd-btn"),
        "dropdown Escape returns focus to its button in the new document");

      // composition lock, including isComposing / keyCode 229 variants
      dropdown.show();
      input.dispatchEvent(new winB.CompositionEvent("compositionstart", {
        bubbles: true,
      }));
      dom.keydown(winB, "Escape");
      check(dropdown.open, "Escape locked while composing");
      dom.keydown(winB, "Escape", { isComposing: true });
      check(dropdown.open, "isComposing events never close");
      dom.keydown(winB, "Escape", { keyCode: 229 });
      check(dropdown.open, "keyCode 229 events never close");
      dom.keydown(winB, "ArrowDown", { keyCode: 229 });
      check(doc2.activeElement === doc2.querySelector("#dd-btn"),
        "keyCode 229 also blocks navigation");
      input.dispatchEvent(new winB.Event("compositionend", {
        bubbles: true,
      }));
      dom.keydown(winB, "Escape");
      check(!dropdown.open,
        "compositionend releases the lock for normal navigation again");

      // closing the layer that owns the composing node releases the lock too
      dropdown.show();
      input.dispatchEvent(new winB.Event("compositionstart", {
        bubbles: true,
      }));
      modal1.hide();
      check(!m1.classList.contains("show"),
        "explicit hide still closes while a composition was active");
      modal1.show();
      dom.keydown(winB, "Escape");
      check(!m1.classList.contains("show"),
        "reopened layer handles keyboard again after lock release");
      check(doc1.activeElement === opener,
        "logical returnFocus target survives relocation");
      check(!doc2.querySelector(".popup-session-backdrop") &&
        doc2.body.style.overflow === "", "doc B fully restored");
      check(dom.listenerCount(winB, "keydown") === 0,
        "handlers removed after the last layer exits");
      session.dispose();
    });
  } finally {
    await dom.shutdown();
  }
}));

// 3. repeated relocation cleanup, portal descendants, session isolation
test("repeated relocation cleanup and isolated sessions", serial(async () => {
  const dom = createDomPair();
  try {
    await verify(async (check) => {
      const { winA, winB } = dom;
      const doc1 = winA.document;
      const doc2 = winB.document;
      doc1.body.innerHTML = `
        <button id="opener">open</button>
        <div id="m1" class="modal" tabindex="-1"><div class="modal-dialog">
          <button id="m1-btn">inside</button>
        </div></div>
        <div class="dropdown" id="p-wrap">
          <button id="p-btn" data-bs-toggle="dropdown">p</button>
          <div class="dropdown-menu" id="p-menu">
            <button class="dropdown-item" id="p-i">pi</button>
          </div>
        </div>
        <div id="x1" class="modal" tabindex="-1"><div class="modal-dialog">
          <button id="x-btn">x</button>
        </div></div>`;
      doc2.body.innerHTML = '<div id="h1"></div><div id="h2"></div>';

      const modal1 = new Modal(doc1.querySelector("#m1"), { backdrop: false });
      const portalDropdown = new Dropdown(doc1.querySelector("#p-btn"));
      const otherModal = new Modal(doc1.querySelector("#x1"), {
        backdrop: false,
      });

      const session = new PopupSession();
      const otherSession = new PopupSession();
      session.attach(modal1, { parent: null });
      session.attach(portalDropdown, { parent: modal1 });
      otherSession.attach(otherModal, { parent: null });

      // portal: menu adopted into doc2 while its button stays in doc1
      const menu = portalDropdown.menu;
      doc2.body.appendChild(menu);
      check(menu.ownerDocument === doc2 &&
        portalDropdown.element.ownerDocument === doc1,
        "portal menu and button live in different documents");

      modal1.show();
      portalDropdown.show();
      otherModal.show();

      session.relocate(modal1, doc2.querySelector("#h1"));
      const firstB = dom.listenerCount(winB, "keydown");
      session.relocate(modal1, doc2.querySelector("#h2"));
      session.relocate(modal1, doc1.body);
      session.relocate(modal1, doc2.querySelector("#h1"));
      check(dom.listenerCount(winB, "keydown") === firstB && firstB === 1,
        "continuous relocation leaves one handler, never duplicates");
      check(dom.listenerCount(winA, "keydown") === 1,
        "the other session keeps its handler in the old document");
      check(menu.ownerDocument === doc2,
        "portal descendant stays put while its ancestor moves");
      check(modal1.element.ownerDocument === doc2,
        "relocated layer follows its container");

      // each document only answers for the layers it currently owns
      dom.keydown(winA, "Escape");
      check(otherModal.element.classList.contains("show") === false,
        "doc A Escape drives only the other session's layer");
      check(portalDropdown.open && modal1.element.classList.contains("show"),
        "session one layers are unaffected by another document's event");
      dom.keydown(winB, "Escape");
      check(portalDropdown.open === false &&
        modal1.element.classList.contains("show"),
        "doc B Escape drives the portal dropdown");

      // relocating the Dropdown itself moves only the menu, button stays put
      session.relocate(portalDropdown, doc1.body);
      check(portalDropdown.menu.ownerDocument === doc1 &&
        portalDropdown.element.ownerDocument === doc1,
        "dropdown relocate moves its menu back to doc A, button never moved");
      check(dom.listenerCount(winA, "keydown") === 0,
        "a closed relocated layer registers no handler yet");
      portalDropdown.show();
      check(portalDropdown.open, "relocated dropdown reopens in doc A");
      check(dom.listenerCount(winA, "keydown") === 1,
        "doc A receives the handler only once the layer opens");
      dom.keydown(winA, "Escape");
      check(portalDropdown.open === false,
        "doc A drives the relocated dropdown via its own keyboard event");
      check(modal1.element.classList.contains("show"),
        "the modal layer in doc B remains open");

      let hideEvents = 0;
      modal1.element.addEventListener("hide.bs.modal", () => hideEvents++);
      session.dispose();
      check(!modal1.element.classList.contains("show") && hideEvents === 0,
        "dispose force-closes without cancelable hide events");
      otherModal.show();
      check(otherModal.element.classList.contains("show"),
        "the other session still works after neighbour disposal");
      dom.keydown(winA, "Escape");
      check(!otherModal.element.classList.contains("show"),
        "remaining session keyboard path intact");
      otherSession.dispose();
      check(dom.listenerCount(winA, "keydown") === 0 &&
        dom.listenerCount(winB, "keydown") === 0, "all listeners cleaned up");
    });
  } finally {
    await dom.shutdown();
  }
}));

// 4. components without a session keep their original standalone behavior
test("plain modal and dropdown without session", serial(async () => {
  const dom = createDomPair();
  try {
    await verify(async (check) => {
      const { winA } = dom;
      const doc = winA.document;
      doc.body.innerHTML = `
        <div id="one" class="modal" tabindex="-1"><div class="modal-dialog">
          <input><div class="dropdown">
            <button id="toggle" data-bs-toggle="dropdown">menu</button>
            <div class="dropdown-menu">
              <button class="dropdown-item">item</button>
            </div>
          </div>
        </div></div>
        <div id="two" class="modal" tabindex="-1"><div class="modal-dialog">
          <button>confirm</button>
        </div></div>`;
      const one = doc.querySelector("#one");
      const two = doc.querySelector("#two");
      const a = new Modal(one, { backdrop: false });
      const b = new Modal(two, { backdrop: false });
      const d = new Dropdown(doc.querySelector("#toggle"));

      a.show();
      check(one.classList.contains("show"), "standalone modal opens");
      b.show();
      check(!one.classList.contains("show") && two.classList.contains("show"),
        "standalone second modal still replaces the first");
      b.hide();
      check(!two.classList.contains("show"), "standalone hide works");

      a.show();
      d.show();
      check(d.open && d.menu.classList.contains("show"),
        "standalone dropdown opens");
      dom.keyup(winA, "Escape");
      check(!d.open, "standalone dropdown native Escape handler works");
      d.show();
      d.hide();
      check(!d.open, "standalone dropdown hide works");

      a.show();
      dom.keydown(winA, "Escape");
      check(!one.classList.contains("show"),
        "standalone modal document Escape handler works");
      d.dispose();
      a.dispose();

      // native component-level veto still functions without a session.
      // BSN reuses a single namespaced event object per component, so the
      // veto scenario is exercised last on its own instance, mirroring
      // the package's own baseline.
      b.show();
      const veto = (e) => e.preventDefault();
      two.addEventListener("hide.bs.modal", veto);
      b.hide();
      check(two.classList.contains("show"), "native hide veto preserved");
      two.removeEventListener("hide.bs.modal", veto);
      check(two.classList.contains("show"),
        "standalone component keeps its original event semantics");
      b.dispose();
      check(true, "standalone dispose completes");
    });
  } finally {
    await dom.shutdown();
  }
}));

// 5. only the deepest, latest layer handles Tab / arrows / Escape
test("keyboard scope and tab cycling on the deepest layer", serial(async () => {
  const dom = createDomPair();
  try {
    await verify(async (check) => {
      const { winA } = dom;
      const doc = winA.document;
      doc.body.innerHTML = `
        <button id="ext">external</button>
        <div id="m1" class="modal" tabindex="-1"><div class="modal-dialog">
          <input id="m1-in"><button id="m1-ok">ok</button>
        </div></div>
        <div id="m2" class="modal" tabindex="-1"><div class="modal-dialog">
          <button id="m2-yes">yes</button>
          <button id="m2-no" disabled>no</button>
          <a href="#link" id="m2-link">link</a>
        </div></div>`;
      const modal1 = new Modal(doc.querySelector("#m1"), { backdrop: false });
      const modal2 = new Modal(doc.querySelector("#m2"), { backdrop: false });
      const session = new PopupSession();
      session.attach(modal1, { parent: null });
      session.attach(modal2, { parent: modal1 });

      modal1.show();
      modal2.show();
      const yes = doc.querySelector("#m2-yes");
      const link = doc.querySelector("#m2-link");
      yes.focus();

      dom.keydown(winA, "Tab");
      check(doc.activeElement === link,
        "Tab skips disabled nodes and moves within the top layer");
      dom.keydown(winA, "Tab");
      check(doc.activeElement === yes, "Tab cycles back to first candidate");
      dom.keydown(winA, "Tab", { shiftKey: true });
      check(doc.activeElement === link, "shift Tab cycles backwards");
      dom.keydown(winA, "ArrowDown");
      check(doc.activeElement === link,
        "arrow keys do not move focus inside a modal layer");

      // Escape belongs to the top layer only
      dom.keydown(winA, "Escape");
      check(!doc.querySelector("#m2").classList.contains("show") &&
        doc.querySelector("#m1").classList.contains("show"),
        "Escape closes only the deepest layer");
      check(doc.activeElement === modal1.element,
        "focus uses previousActive of the closed child layer");

      // previousActive disconnected -> parent layer first focusable wins
      const ext = doc.querySelector("#ext");
      ext.focus();
      modal2.show();
      check(modal2.element.classList.contains("show"), "child reopens");
      ext.remove(); // previousActive of modal2 is now disconnected
      dom.keydown(winA, "Escape");
      check(!modal2.element.classList.contains("show"), "child closes again");
      check(doc.activeElement === doc.querySelector("#m1-in"),
        "disconnected previousActive skipped, parent first focusable wins");

      // a layer without focusable nodes lands Tab on its container
      const bareWrap = doc.createElement("div");
      bareWrap.innerHTML =
        '<div id="bare" class="modal" tabindex="-1"><div class="modal-dialog"></div></div>';
      const bareEl = bareWrap.firstElementChild;
      doc.body.append(bareEl);
      const bare = new Modal(bareEl, { backdrop: false });
      session.attach(bare, { parent: null });
      bare.show();
      dom.keydown(winA, "Tab");
      check(doc.activeElement === bareEl,
        "Tab with no candidates focuses the layer container");
      dom.keydown(winA, "Escape");
      check(!bareEl.classList.contains("show"),
        "container layer closes with Escape");

      // keyboard:false keeps the layer open on Escape inside a session
      const kbWrap = doc.createElement("div");
      kbWrap.innerHTML =
        '<div id="kb" class="modal" tabindex="-1"><div class="modal-dialog"><button>x</button></div></div>';
      const kbEl = kbWrap.firstElementChild;
      doc.body.append(kbEl);
      const kbModal = new Modal(kbEl, { backdrop: false, keyboard: false });
      session.attach(kbModal, { parent: null });
      kbModal.show();
      const kbEvent = new winA.KeyboardEvent("keydown", {
        code: "Escape",
        bubbles: true,
        cancelable: true,
      });
      doc.dispatchEvent(kbEvent);
      check(kbEl.classList.contains("show"),
        "keyboard:false layer ignores Escape inside a session");
      check(kbEvent.defaultPrevented === false,
        "keyboard:false Escape is not force-prevented");
      kbModal.hide();
      check(!kbEl.classList.contains("show"),
        "explicit hide still closes a keyboard:false layer");
      session.dispose();
    });
  } finally {
    await dom.shutdown();
  }
}));

// 6. attach guards and focus restoration precedence
test("attach guards and focus restoration order", serial(async () => {
  const dom = createDomPair();
  try {
    await verify(async (check) => {
      const { winA } = dom;
      const doc = winA.document;
      doc.body.innerHTML = `
        <button id="opener">open</button>
        <div id="m1" class="modal" tabindex="-1"><div class="modal-dialog">
          <input id="m1-in"><button id="m1-ok">ok</button>
        </div></div>
        <div id="m2" class="modal" tabindex="-1"><div class="modal-dialog">
          <button id="m2-yes">yes</button>
        </div></div>`;
      const modal1 = new Modal(doc.querySelector("#m1"), { backdrop: false });
      const modal2 = new Modal(doc.querySelector("#m2"), { backdrop: false });
      const session = new PopupSession();
      session.attach(modal1, { parent: null });

      let threw = false;
      try {
        session.attach(modal1, { parent: null });
      } catch {
        threw = true;
      }
      check(threw, "an instance cannot be attached twice");

      threw = false;
      const otherSession = new PopupSession();
      try {
        otherSession.attach(modal1, { parent: null });
      } catch {
        threw = true;
      }
      check(threw, "an instance cannot join two sessions");

      threw = false;
      try {
        session.attach(modal2, { parent: modal2 });
      } catch {
        threw = true;
      }
      check(threw, "self parenting is rejected");

      threw = false;
      try {
        session.attach(modal2, { parent: otherSession });
      } catch {
        threw = true;
      }
      check(threw, "parent must be an instance already in this session");

      threw = false;
      try {
        session.attach(modal2, { parent: null, returnFocus: {} });
      } catch {
        threw = true;
      }
      check(threw, "returnFocus must be an HTMLElement");

      // no returnFocus -> previousActive is used
      session.attach(modal2, { parent: modal1 });
      modal1.show();
      doc.querySelector("#m1-in").focus();
      modal2.show();
      dom.keydown(winA, "Escape");
      check(doc.activeElement === doc.querySelector("#m1-in"),
        "previous active element is used without returnFocus");

      // disconnected returnFocus -> skip -> previousActive -> body fallback
      const orphan = doc.createElement("input"); // never connected
      const rootWrap = doc.createElement("div");
      rootWrap.innerHTML =
        '<div id="r1" class="modal" tabindex="-1"><div class="modal-dialog"></div></div>';
      const rootEl = rootWrap.firstElementChild;
      doc.body.append(rootEl);
      const rootModal = new Modal(rootEl, { backdrop: false });
      const layerSession = new PopupSession();
      layerSession.attach(rootModal, {
        parent: null,
        returnFocus: orphan,
      });
      doc.body.focus();
      rootModal.show();
      dom.keydown(winA, "Escape");
      check(doc.activeElement === doc.body,
        "disconnected returnFocus skipped, focus falls back to body");

      // disabled returnFocus -> skip; disconnected previousActive -> skip;
      // parent with no focusable node -> body
      const disabledTarget = doc.createElement("button");
      disabledTarget.disabled = true;
      doc.body.append(disabledTarget);
      const temp = doc.createElement("input");
      doc.body.append(temp);
      const childWrap = doc.createElement("div");
      childWrap.innerHTML =
        '<div id="r2" class="modal" tabindex="-1"><div class="modal-dialog"></div></div>';
      const childEl = childWrap.firstElementChild;
      doc.body.append(childEl);
      const layer2 = new Modal(childEl, { backdrop: false });
      layerSession.attach(layer2, {
        parent: rootModal,
        returnFocus: disabledTarget,
      });
      rootModal.show();
      temp.focus();
      layer2.show();
      temp.remove(); // previousActive of layer2 is now disconnected
      dom.keydown(winA, "Escape");
      check(!childEl.classList.contains("show"),
        "child layer closes despite a disabled returnFocus target");
      check(doc.activeElement === doc.body,
        "disabled and disconnected targets skipped, parent has no focusable node, body wins");
      layerSession.dispose();
      session.dispose();
      otherSession.dispose();
    });
  } finally {
    await dom.shutdown();
  }
}));
