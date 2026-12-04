/* eslint-disable */
/**
 * Contract tests for Menubar.moveSubmenu.
 *
 * The test runs the real Menubar implementation from `src/` against the
 * bundled jsdom runtime. Every case builds a fresh document so event listener
 * registries and `window.AccessibleMenu` state never leak between checks.
 */
const { JSDOM } = require("../task_support/runtime/node_modules/jsdom");
const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");

const FRAME_TIMEOUT = 200;

/**
 * Builds a three-level menubar with a portal container.
 *
 * Structure:
 *   File > (Export > (PDF, SVG)), Recent
 *   Edit
 *   Second bar > (View > (HTML, JSON))
 *
 * @return {Object} The created document helpers.
 */
function createDocument() {
  const html = `<!doctype html><body>
    <nav><ul id="root">
      <li id="file-li"><a id="file" href="#file">File</a>
        <ul id="file-menu">
          <li id="export-li"><a id="export" href="#export">Export</a>
            <ul id="export-menu">
              <li id="pdf-li"><a id="pdf" href="#pdf">PDF</a></li>
              <li id="svg-li"><a id="svg" href="#svg">SVG</a></li>
            </ul>
          </li>
          <li id="recent-li"><a id="recent" href="#recent">Recent</a></li>
        </ul>
      </li>
      <li id="edit-li"><a id="edit" href="#edit">Edit</a></li>
    </ul></nav>
    <div id="portal"><button id="static">Static</button></div>
    <nav><ul id="second">
      <li id="view-li"><a id="view" href="#view">View</a>
        <ul id="view-menu">
          <li id="html-li"><a id="html" href="#html">HTML</a>
            <ul id="html-menu">
              <li id="h1-li"><a id="h1" href="#h1">H1</a></li>
              <li id="tags-li"><a id="tags" href="#tags">Tags</a>
                <ul id="tags-menu">
                  <li id="one-li"><a id="one" href="#one">One</a></li>
                  <li id="two-li"><a id="two" href="#two">Two</a></li>
                </ul>
              </li>
            </ul>
          </li>
        </ul>
      </li>
      <li id="second-edit-li"><a id="second-edit" href="#second-edit">Other</a></li>
    </ul></nav>
    <button id="outside">Outside</button>
  </body>`;

  const dom = new JSDOM(html, { pretendToBeVisual: true });
  const win = dom.window;

  for (const name of [
    "window",
    "document",
    "HTMLElement",
    "Element",
    "Node",
    "CustomEvent",
    "Event",
    "KeyboardEvent",
    "MouseEvent",
    "FocusEvent",
    "HTMLButtonElement",
    "HTMLInputElement",
  ]) {
    Object.defineProperty(globalThis, name, {
      configurable: true,
      writable: true,
      value: name === "window" ? win : win[name],
    });
  }

  globalThis.requestAnimationFrame = win.requestAnimationFrame.bind(win);
  globalThis.cancelAnimationFrame = win.cancelAnimationFrame.bind(win);

  const frame = () => new Promise((resolve) => win.requestAnimationFrame(resolve));

  /**
   * Waits until the document's active element matches the predicate.
   *
   * Uses real animation frames; no artificial sleeps.
   *
   * @param {Function} predicate - Returns true when focus has settled.
   * @param {number}   [timeout] - Maximum frames to wait.
   * @return {Promise<void>}
   */
  const waitForFocus = async (predicate, timeout = FRAME_TIMEOUT) => {
    for (let i = 0; i < timeout; i++) {
      if (predicate(win.document.activeElement)) return;
      await frame();
    }
    throw new Error("Timed out waiting for focus");
  };

  const keyup = (target, key) =>
    target.dispatchEvent(
      new win.KeyboardEvent("keyup", {
        key,
        code: key,
        bubbles: true,
        cancelable: true,
      })
    );

  const click = (target, button = 0) =>
    target.dispatchEvent(
      new win.MouseEvent("click", { bubbles: true, cancelable: true, button })
    );

  return { dom, win, frame, waitForFocus, keyup, click };
}

/**
 * Instantiates the menus for a document.
 *
 * @param {Object} env - The environment from createDocument.
 * @return {Promise<Object>} The menus and element references.
 */
async function createMenus(env) {
  const { win } = env;
  const { default: Menubar } = await import(
    pathToFileURL(path.resolve("src/menubar.js"))
  );

  const document = win.document;
  const first = new Menubar({
    menuElement: document.querySelector("#root"),
    transitionClass: "",
    transitionDuration: 0,
  });
  const second = new Menubar({
    menuElement: document.querySelector("#second"),
    transitionClass: "",
    transitionDuration: 0,
  });

  const fileItem = first.elements.menuItems[0];
  const editItem = first.elements.menuItems[1];
  const fileMenu = fileItem.elements.childMenu;
  const exportItem = fileMenu.elements.menuItems[0];
  const exportMenu = exportItem.elements.childMenu;
  const pdfItem = exportMenu.elements.menuItems[0];
  const svgItem = exportMenu.elements.menuItems[1];

  const viewItem = second.elements.menuItems[0];
  const secondEditItem = second.elements.menuItems[1];
  const viewMenu = viewItem.elements.childMenu;
  const htmlItem = viewMenu.elements.menuItems[0];
  const htmlMenu = htmlItem.elements.childMenu;
  const tagsItem = htmlMenu.elements.menuItems[1];
  const tagsMenu = tagsItem.elements.childMenu;

  return {
    first,
    second,
    fileItem,
    editItem,
    fileMenu,
    exportItem,
    exportMenu,
    pdfItem,
    svgItem,
    viewItem,
    secondEditItem,
    viewMenu,
    htmlItem,
    htmlMenu,
    tagsItem,
    tagsMenu,
    elements: {
      file: document.querySelector("#file"),
      edit: document.querySelector("#edit"),
      export: document.querySelector("#export"),
      pdf: document.querySelector("#pdf"),
      svg: document.querySelector("#svg"),
      portal: document.querySelector("#portal"),
      staticButton: document.querySelector("#static"),
      outside: document.querySelector("#outside"),
    },
  };
}

/**
 * Opens the File > Export branch and focuses a leaf item.
 *
 * @param {Object} ctx    - The menu context.
 * @param {Object} env    - The environment.
 * @param {string} leafId - The id of the leaf link to focus.
 * @return {Promise<void>}
 */
async function openExportBranch(ctx, env, leafId) {
  const { first, fileItem, fileMenu, exportItem, exportMenu } = ctx;

  first.currentEvent = "keyboard";
  fileMenu.currentEvent = "keyboard";
  exportMenu.currentEvent = "keyboard";
  fileItem.elements.toggle.open();
  exportItem.elements.toggle.open();
  exportMenu.focusChild(exportMenu.elements.menuItems.findIndex(
    (item) => item.dom.link.id === leafId
  ));
  await env.waitForFocus((el) => el.id === leafId);
}

/**
 * Checks the current owner's ARIA wiring for a submenu.
 *
 * @param {Object} item   - The entry menu item.
 * @param {Object} submenu - The controlled menu.
 * @param {boolean} open  - The expected open state.
 */
function assertOwnerAria(item, submenu, open) {
  const link = item.dom.link;

  assert.equal(link.getAttribute("aria-expanded"), open ? "true" : "false");
  assert.equal(link.getAttribute("aria-controls"), submenu.dom.menu.id);
  assert.equal(link.getAttribute("aria-haspopup"), "true");
  assert.equal(submenu.dom.menu.getAttribute("aria-labelledby"), link.id);
}

/**
 * Checks that an item has been reverted to a normal menu item.
 *
 * @param {Object} item - The menu item.
 */
function assertNormalItem(item) {
  assert.equal(item.isSubmenuItem, false, "item should not be a submenu item");
  assert.equal(item.elements.childMenu, null, "item childMenu should be cleared");
  assert.equal(item.elements.toggle, null, "item toggle should be cleared");
  assert.equal(item.dom.link.getAttribute("aria-expanded"), "false");
  assert.equal(item.dom.link.hasAttribute("aria-controls"), false);
  assert.equal(item.dom.link.hasAttribute("aria-haspopup"), false);
}

/**
 * Returns the only root-level link with tabIndex 0.
 *
 * @param {Object} rootMenu - The root menu.
 * @return {string[]} The ids of links with tabIndex 0.
 */
function rootTabStops(rootMenu) {
  return rootMenu.elements.menuItems
    .filter((item) => item.dom.link.tabIndex === 0)
    .map((item) => item.dom.link.id);
}

/**
 * Exported contract. Receives `{run}` from the harness.
 *
 * @param {Object}   options    - The harness options.
 * @param {Function} options.run - Case runner.
 * @return {Promise<void>}
 */
module.exports = async function ({ run }) {
  await run("transfer owns ARIA, identity, and DOM location", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { exportMenu, editItem, exportItem, fileMenu, elements } = ctx;

    await openExportBranch(ctx, env, "pdf");

    const beforeParent = exportMenu.elements.parentMenu;
    const beforeMenuElement = exportMenu.dom.menu;

    const result = ctx.first.moveSubmenu(exportMenu, editItem, elements.portal);

    check(result === exportMenu, "returns the original submenu object");
    check(beforeMenuElement === exportMenu.dom.menu, "submenu DOM element preserved");
    check(exportMenu.elements.parentMenu === ctx.first, "submenu reparented to root menu");
    check(editItem.isSubmenuItem, "new entry becomes a submenu item");
    check(editItem.elements.childMenu === exportMenu, "new entry controls the menu");
    check(exportItem.isSubmenuItem === false, "old entry becomes a normal item");
    check(exportItem.elements.childMenu === null, "old entry child menu cleared");
    check(exportItem.elements.toggle === null, "old entry toggle cleared");
    check(fileMenu.elements.submenuToggles.length === 0, "old owner list updated");
    check(ctx.first.elements.submenuToggles.length === 2, "root toggle list updated");
    check(elements.portal.contains(exportMenu.dom.menu), "DOM placed in portal host");
    check(!fileMenu.dom.menu.contains(exportMenu.dom.menu), "DOM no longer nested");
    check(beforeParent === fileMenu, "captured old parent");
    assertOwnerAria(editItem, exportMenu, true);
    assertNormalItem(exportItem);
    check(exportMenu.elements.controller !== null, "existing menu keeps a controller");

    env.dom.window.close();
  });

  await run("transfer keeps focus and rebuilds ancestor path", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, fileMenu, fileItem } = ctx;

    await openExportBranch(ctx, env, "pdf");
    const focused = env.win.document.activeElement;
    check(focused.id === "pdf", "precondition: PDF focused");

    ctx.first.moveSubmenu(exportMenu, editItem, ctx.elements.portal);
    await env.waitForFocus((el) => el.id === "pdf");

    check(env.win.document.activeElement === focused, "same DOM node stays focused");
    check(first.focusState === "child", "root focus state follows new path");
    check(editItem.elements.parentMenu === first, "new entry in root");
    check(fileItem.elements.toggle.isOpen === false, "abandoned File branch collapsed");
    check(editItem.elements.toggle.isOpen === true, "Edit branch stays open");
    check(exportMenu.focusState === "self", "moved menu holds focus");
    check(fileMenu.focusState === "none", "old menu state cleared");

    const stops = rootTabStops(first);
    check(stops.length === 1, "exactly one root tab stop");
    check(stops[0] === "edit", "tab stop follows the owning entry");

    env.dom.window.close();
  });

  await run("Escape walks back to the new entry, not the old one", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, fileItem } = ctx;

    await openExportBranch(ctx, env, "pdf");
    first.moveSubmenu(exportMenu, editItem, ctx.elements.portal);
    await env.waitForFocus((el) => el.id === "pdf");

    env.keyup(env.win.document.activeElement, "Escape");
    await env.waitForFocus((el) => el.id === "edit");

    check(env.win.document.activeElement.id === "edit", "Escape lands on new entry");
    check(editItem.elements.toggle.isOpen === false, "moved branch collapsed");
    check(ctx.elements.file.contains(env.win.document.activeElement) === false, "not File");
    check(env.win.document.activeElement === ctx.elements.edit, "not old Export node");

    env.dom.window.close();
  });

  await run("deep submenus unwind through the current owner chain", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, second, htmlMenu, tagsMenu, tagsItem, secondEditItem } = ctx;

    // Transfer a three-level branch into the second root's other entry:
    // second root > Other > HTML > Tags > One.
    second.moveSubmenu(htmlMenu, secondEditItem, ctx.elements.portal);
    await env.frame();

    second.currentEvent = "keyboard";
    htmlMenu.currentEvent = "keyboard";
    tagsMenu.currentEvent = "keyboard";
    secondEditItem.elements.toggle.open();
    tagsItem.elements.toggle.open();
    tagsMenu.focusChild(0);
    await env.waitForFocus((el) => el.id === "one");

    check(htmlMenu.elements.parentMenu === second, "HTML now owned by the second root");
    check(secondEditItem.elements.toggle.isOpen === true, "transfer entry open");
    check(tagsMenu.elements.parentMenu === htmlMenu, "nested menu keeps its parent");

    // First Escape closes the Tags level, staying inside the moved branch.
    env.keyup(env.win.document.activeElement, "Escape");
    await env.waitForFocus((el) => el.id === "tags");

    check(env.win.document.activeElement.id === "tags", "deepest level unwinds to Tags");
    check(tagsItem.elements.toggle.isOpen === false, "Tags level collapsed");
    check(secondEditItem.elements.toggle.isOpen === true, "outer transferred level stays open");

    // Second Escape closes the HTML level and returns to the current entry.
    env.keyup(env.win.document.activeElement, "Escape");
    await env.waitForFocus((el) => el.id === "second-edit");

    check(env.win.document.activeElement.id === "second-edit", "next level returns to current entry");
    check(secondEditItem.elements.toggle.isOpen === false, "HTML level collapsed");
    check(ctx.elements.file.contains(env.win.document.activeElement) === false, "never returns to old branch");

    env.dom.window.close();
  });

  await run("old entry stops controlling the moved branch", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, exportItem, editItem } = ctx;

    await openExportBranch(ctx, env, "pdf");
    first.moveSubmenu(exportMenu, editItem, ctx.elements.portal);
    await env.waitForFocus((el) => el.id === "pdf");

    let clicks = 0;
    const onClick = () => clicks++;
    exportItem.dom.link.addEventListener("click", onClick);

    env.click(ctx.elements.export);
    await env.frame();

    check(clicks === 1, "old entry click still runs its own listener once");
    check(exportItem.elements.toggle === null, "old entry no longer owns a toggle");
    check(editItem.elements.toggle.isOpen === false, "old click did not open the branch");
    check(ctx.elements.export.getAttribute("aria-expanded") === "false", "old entry stays collapsed");
    check(ctx.elements.export.hasAttribute("aria-controls") === false, "old entry loses aria-controls");

    // Its own link remains a usable navigation link.
    check(ctx.elements.export.getAttribute("href") === "#export", "old entry keeps its href");

    // ArrowDown on the old entry must not open the moved branch.
    first.currentEvent = "keyboard";
    ctx.fileItem.elements.toggle.open();
    ctx.fileMenu.currentEvent = "keyboard";
    env.keyup(ctx.elements.export, "ArrowDown");
    await env.frame();

    check(editItem.elements.toggle.isOpen === false, "ArrowDown on old entry does not open branch");
    check(ctx.fileItem.elements.toggle.isOpen === true, "File level still usable");

    env.dom.window.close();
  });

  await run("new entry opens the same branch by mouse and keyboard", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, elements } = ctx;

    first.moveSubmenu(exportMenu, editItem, elements.portal);
    ctx.first.currentEvent = "mouse";

    env.click(elements.edit);
    await env.frame();

    check(editItem.elements.toggle.isOpen === true, "mouse click opens the same menu");
    check(exportMenu.dom.menu.id !== "", "menu keeps its id");
    assertOwnerAria(editItem, exportMenu, true);
    check(elements.portal !== null, "host still exists");

    env.click(elements.edit);
    await env.frame();
    check(editItem.elements.toggle.isOpen === false, "second mouse click closes it");

    first.currentEvent = "keyboard";
    env.keyup(elements.edit, "ArrowDown");
    await env.waitForFocus((el) => el.id === "pdf");

    check(editItem.elements.toggle.isOpen === true, "ArrowDown reopens from new entry");
    check(env.win.document.activeElement.id === "pdf", "keyboard focus reaches PDF");

    env.keyup(env.win.document.activeElement, "Escape");
    await env.waitForFocus((el) => el.id === "edit");
    check(env.win.document.activeElement.id === "edit", "Escape returns to Edit");

    env.dom.window.close();
  });

  await run("shared portal keys and clicks resolve by logical ownership", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, second, exportMenu, editItem, fileItem, elements } = ctx;

    await openExportBranch(ctx, env, "pdf");

    // Both roots put branches into the same portal, sharing the host.
    second.moveSubmenu(ctx.htmlMenu, ctx.secondEditItem, elements.portal);
    first.moveSubmenu(exportMenu, editItem, elements.portal);
    await env.waitForFocus((el) => el.id === "pdf");

    // Focus is in the portal, but keyboard handling must happen once.
    let arrowHandled = 0;
    const keyListener = () => arrowHandled++;
    exportMenu.dom.menu.addEventListener("keyup", keyListener);
    env.keyup(env.win.document.activeElement, "ArrowDown");
    await env.waitForFocus((el) => el.id === "svg");

    check(arrowHandled === 1, "portal key event handled exactly once");
    check(env.win.document.activeElement.id === "svg", "ArrowDown moved within the branch");
    exportMenu.dom.menu.removeEventListener("keyup", keyListener);

    // Clicking another root's menu inside the shared host is external to the
    // first root and must close it.
    env.click(ctx.elements.edit); // no-op click on edit while open? it toggles...
    await env.frame();

    // Click the static button inside the host: external for both roots.
    env.click(elements.staticButton);
    await env.frame();
    check(editItem.elements.toggle.isOpen === false, "static button in host closes this root");
    check(ctx.secondEditItem.elements.toggle.isOpen === false, "other root also closed by outside click");

    env.dom.window.close();
  });

  await run("moving back with host=null restores the new entry", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, exportItem, editItem, fileMenu, elements } = ctx;

    first.moveSubmenu(exportMenu, editItem, elements.portal);
    check(elements.portal.contains(exportMenu.dom.menu), "initially in portal");

    await openExportBranch(ctx, env, "pdf").catch(() => {});
    first.moveSubmenu(exportMenu, exportItem, null);

    check(exportMenu.elements.parentMenu === fileMenu, "moved back under File");
    check(exportItem.isSubmenuItem, "original entry is a submenu item again");
    check(editItem.isSubmenuItem === false, "intermediate entry reverted");
    check(exportMenu.dom.menu.parentElement === exportItem.dom.item, "DOM back inside item");
    check(!elements.portal.contains(exportMenu.dom.menu), "DOM left the host");
    assertOwnerAria(exportItem, exportMenu, false);

    env.dom.window.close();
  });

  await run("repeated same-entry calls do not stack handlers", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, elements } = ctx;

    first.moveSubmenu(exportMenu, editItem, elements.portal);
    first.moveSubmenu(exportMenu, editItem, elements.portal);
    first.moveSubmenu(exportMenu, editItem, elements.portal);

    check(first.elements.submenuToggles.length === 2, "no duplicate toggles");
    check(first.elements.submenuToggles.filter((t) => t.elements.controlledMenu === exportMenu).length === 1, "single toggle per branch");

    first.currentEvent = "mouse";
    let expands = 0;
    const onExpand = () => expands++;
    exportMenu.dom.menu.addEventListener("accessibleMenuExpand", onExpand);
    editItem.dom.link.addEventListener("accessibleMenuExpand", onExpand);

    env.click(elements.edit);
    await env.frame();

    check(expands === 1, "one open event per click");
    check(editItem.elements.toggle.isOpen === true, "branch opens once");
    check(editItem.dom.link.getAttribute("aria-expanded") === "true", "ARIA reflects a single open");
    exportMenu.dom.menu.removeEventListener("accessibleMenuExpand", onExpand);

    // Move back into the entry item with host=null, then confirm keys fire once.
    first.moveSubmenu(exportMenu, editItem, null);
    check(editItem.dom.item.contains(exportMenu.dom.menu), "menu placed in entry item");

    let keys = 0;
    const onKey = () => keys++;
    first.dom.menu.addEventListener("keyup", onKey);
    editItem.elements.toggle.close();
    await env.frame();
    first.currentEvent = "keyboard";
    env.keyup(elements.edit, "ArrowDown");
    await env.frame();
    await env.frame();
    check(keys === 1, "keyup reaches the root once after move-back");
    check(editItem.elements.toggle.isOpen === true, "branch still opens once after move-back");
    first.dom.menu.removeEventListener("keyup", onKey);

    env.dom.window.close();
  });

  await run("programmatic closeChildren unwinds deeper levels", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { second, htmlMenu, tagsItem, tagsMenu, secondEditItem, elements } = ctx;

    second.moveSubmenu(htmlMenu, secondEditItem, elements.portal);
    await env.frame();

    second.currentEvent = "keyboard";
    htmlMenu.currentEvent = "keyboard";
    tagsMenu.currentEvent = "keyboard";
    secondEditItem.elements.toggle.open();
    tagsItem.elements.toggle.open();
    tagsMenu.focusChild(0);
    await env.waitForFocus((el) => el.id === "one");

    // Focus belongs to the Tags branch, so closing its children returns focus
    // to the Tags entry within the moved HTML menu.
    htmlMenu.closeChildren();
    await env.frame();
    await env.frame();

    check(tagsItem.elements.toggle.isOpen === false, "Tags closed programmatically");
    check(env.win.document.activeElement.id === "tags", "focus unwinds to the Tags entry");
    check(secondEditItem.elements.toggle.isOpen === true, "transferred entry stays open");

    // With focus outside the branch, a programmatic close must not steal it.
    elements.outside.focus();
    secondEditItem.elements.toggle.close();
    await env.frame();
    await env.frame();

    check(env.win.document.activeElement === elements.outside, "outside focus preserved");
    check(secondEditItem.elements.toggle.isOpen === false, "outer level closed");

    env.dom.window.close();
  });

  await run("ordinary nested navigation still works alongside transfers", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, fileMenu, exportMenu, editItem, elements } = ctx;

    // Ordinary nested usage: File > Export opens with keyboard, Escape returns.
    first.currentEvent = "keyboard";
    fileMenu.currentEvent = "keyboard";
    exportMenu.currentEvent = "keyboard";
    ctx.fileItem.elements.toggle.open();
    ctx.exportItem.elements.toggle.open();
    exportMenu.focusChild(0);
    await env.waitForFocus((el) => el.id === "pdf");

    check(ctx.fileItem.elements.toggle.isOpen === true, "nested File open");
    check(ctx.exportItem.elements.toggle.isOpen === true, "nested Export open");
    check(ctx.exportItem.dom.link.getAttribute("aria-expanded") === "true", "nested ARIA expanded");

    env.keyup(env.win.document.activeElement, "Escape");
    await env.waitForFocus((el) => el.id === "export");
    check(env.win.document.activeElement.id === "export", "nested Escape returns to Export");

    env.keyup(env.win.document.activeElement, "Escape");
    await env.waitForFocus((el) => el.id === "file");
    check(env.win.document.activeElement.id === "file", "nested Escape returns to File");

    // Home / End / arrow and first-character navigation still work on the root.
    first.currentEvent = "keyboard";
    first.focusFirstChild();
    await env.waitForFocus((el) => el.id === "file");

    env.keyup(elements.file, "End");
    await env.waitForFocus((el) => el.id === "edit");
    check(env.win.document.activeElement.id === "edit", "End moves to last root item");

    env.keyup(elements.edit, "Home");
    await env.waitForFocus((el) => el.id === "file");
    check(env.win.document.activeElement.id === "file", "Home moves to first root item");

    env.keyup(elements.file, "ArrowRight");
    await env.waitForFocus((el) => el.id === "edit");
    check(env.win.document.activeElement.id === "edit", "ArrowRight moves to next root item");

    first.focusChild(0);
    await env.waitForFocus((el) => el.id === "file");
    env.keyup(elements.file, "e");
    await env.waitForFocus((el) => el.id === "edit");
    check(env.win.document.activeElement.id === "edit", "first-character search works");

    check(rootTabStops(first).length === 1, "still a single root tab stop");

    env.dom.window.close();
  });

  await run("moving a branch without focus leaves focus untouched", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, elements } = ctx;

    elements.outside.focus();
    const outside = env.win.document.activeElement;

    first.moveSubmenu(exportMenu, editItem, elements.portal);
    await env.frame();
    await env.frame();

    check(env.win.document.activeElement === outside, "external focus is preserved");
    check(env.win.document.activeElement.id === "outside", "outside button still active");
    check(editItem.elements.toggle.isOpen === false, "closed branch stays closed");
    check(editItem.dom.link.getAttribute("aria-expanded") === "false", "ARIA stays collapsed");

    env.dom.window.close();
  });

  await run("queued focus from the old path cannot pull focus back", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, elements } = ctx;

    // Queue a focus action on PDF via its focus method, then transfer the
    // branch before the queued animation frame runs.
    exportMenu.focusChild(0);
    first.moveSubmenu(exportMenu, editItem, elements.portal);

    await env.frame();
    await env.frame();

    check(env.win.document.activeElement.id !== "pdf", "stale focus action rejected");
    check(env.win.document.activeElement === env.win.document.body, "focus not moved by stale action");

    // A valid focus action queued after the transfer must still run.
    elements.outside.focus();
    elements.outside.addEventListener("blur", () => {}, { once: true });
    first.currentEvent = "keyboard";
    exportMenu.currentEvent = "keyboard";
    exportMenu.focusChild(0);
    await env.waitForFocus((el) => el.id === "pdf");

    check(env.win.document.activeElement.id === "pdf", "new path focus action still runs");

    env.dom.window.close();
  });

  await run("programmatic close only restores focus inside the closed branch", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, elements } = ctx;

    await openExportBranch(ctx, env, "pdf");
    first.moveSubmenu(exportMenu, editItem, elements.portal);
    await env.waitForFocus((el) => el.id === "pdf");

    const toggle = editItem.elements.toggle;

    // close() while focus is in the branch restores focus to the entry.
    toggle.close();
    await env.waitForFocus((el) => el.id === "edit");
    check(env.win.document.activeElement.id === "edit", "close restores focus to entry");

    // Move focus outside and reopen; close() must not steal external focus.
    first.currentEvent = "keyboard";
    exportMenu.currentEvent = "keyboard";
    exportMenu.focusChild(1);
    await env.waitForFocus((el) => el.id === "svg");
    elements.outside.focus();
    await env.frame();
    toggle.close();
    await env.frame();
    await env.frame();

    check(env.win.document.activeElement.id === "outside", "external focus not stolen");

    env.dom.window.close();
  });

  await run("outside clicks close the portal branch but keep button focus", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, exportMenu, editItem, elements } = ctx;

    await openExportBranch(ctx, env, "pdf");
    await env.waitForFocus((el) => el.id === "pdf");
    first.moveSubmenu(exportMenu, editItem, elements.portal);
    await env.waitForFocus((el) => el.id === "pdf");

    elements.outside.focus();
    env.click(elements.outside);
    await env.frame();
    await env.frame();

    check(editItem.elements.toggle.isOpen === false, "outside click closes the branch");
    check(env.win.document.activeElement === elements.outside, "outside button keeps focus");

    // Static button inside the shared host is still external to this root.
    first.currentEvent = "mouse";
    env.click(elements.edit);
    await env.frame();
    check(editItem.elements.toggle.isOpen === true, "branch opens before external host click");

    elements.staticButton.focus();
    env.click(elements.staticButton);
    await env.frame();
    check(editItem.elements.toggle.isOpen === false, "static host button closes the branch");
    check(env.win.document.activeElement === elements.staticButton, "static button keeps focus");

    env.dom.window.close();
  });

  await run("rejects invalid transfers without side effects", async (check) => {
    const env = createDocument();
    const ctx = await createMenus(env);
    const { first, second, exportMenu, editItem, exportItem, fileItem, elements } = ctx;

    const parentBefore = exportMenu.elements.parentMenu;
    const editBefore = editItem.isSubmenuItem;
    const exportBefore = exportItem.isSubmenuItem;
    const menuParentBefore = exportMenu.dom.menu.parentElement;
    const firstToggles = first.elements.submenuToggles.length;

    const assertRejected = (fn, message) => {
      let threw = false;
      try {
        fn();
      } catch (error) {
        threw = true;
        check(error instanceof Error, message + " throws an Error");
      }
      check(threw, message + " throws");
    };

    // Non-root receiver.
    assertRejected(
      () => ctx.fileMenu.moveSubmenu(exportMenu, editItem, elements.portal),
      "non-root receiver"
    );

    // Root menu as the submenu.
    assertRejected(
      () => first.moveSubmenu(first, editItem, elements.portal),
      "cannot move the root"
    );

    // Entry point inside the moved subtree.
    assertRejected(
      () => first.moveSubmenu(exportMenu, ctx.pdfItem, elements.portal),
      "entry inside subtree"
    );

    // Entry already controlling a different branch.
    assertRejected(
      () => first.moveSubmenu(exportMenu, fileItem, elements.portal),
      "entry already owns a branch"
    );

    // Detached host.
    const detached = env.win.document.createElement("div");
    assertRejected(
      () => first.moveSubmenu(exportMenu, editItem, detached),
      "detached host"
    );

    // Cross-document host.
    const other = new JSDOM("<!doctype html><div id='host'></div>").window.document.querySelector("#host");
    assertRejected(
      () => first.moveSubmenu(exportMenu, editItem, other),
      "cross-document host"
    );

    // Cross-root submenu and item.
    assertRejected(
      () => first.moveSubmenu(ctx.htmlMenu, editItem, elements.portal),
      "submenu from another root"
    );
    assertRejected(
      () => second.moveSubmenu(exportMenu, ctx.viewItem, elements.portal),
      "item from another root"
    );

    // Host inside the moved subtree.
    assertRejected(
      () => first.moveSubmenu(exportMenu, editItem, exportMenu.dom.menu.firstElementChild),
      "host inside subtree"
    );

    // No side effects after every rejection.
    check(exportMenu.elements.parentMenu === parentBefore, "submenu parent unchanged");
    check(editItem.isSubmenuItem === editBefore, "target item unchanged");
    check(exportItem.isSubmenuItem === exportBefore, "old entry unchanged");
    check(exportMenu.dom.menu.parentElement === menuParentBefore, "DOM location unchanged");
    check(first.elements.submenuToggles.length === firstToggles, "toggle list unchanged");

    env.dom.window.close();
  });
};
