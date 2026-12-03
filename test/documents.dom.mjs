// Fixed dual-document JSDOM verification for WinBox cross-document migration.
// The host supplies two real, independent same-origin Window/Document instances;
// every event is created and dispatched through the owning defaultView and no
// production WinBox method is replaced.
import WinBox from "../src/js/winbox.js";

export function run(check, host){

    const doc = host.document;
    const odoc = host.otherDocument;
    const win = doc.defaultView;
    const owin = odoc.defaultView;

    // ---- event helpers: always use the owning document's real constructors ----

    function mouse(view, type, target, x = 0, y = 0){

        target.dispatchEvent(new view.MouseEvent(type, {
            bubbles: true,
            cancelable: true,
            clientX: x,
            clientY: y,
            pageX: x,
            pageY: y
        }));
    }

    function touch(view, type, target, points){

        target.dispatchEvent(new view.TouchEvent(type, {
            bubbles: true,
            cancelable: true,
            touches: points.map(p => ({ clientX: p[0], clientY: p[1], pageX: p[0], pageY: p[1] }))
        }));
    }

    function touchWindow(view, type, points){

        view.dispatchEvent(new view.TouchEvent(type, {
            bubbles: true,
            cancelable: true,
            touches: points.map(p => ({ clientX: p[0], clientY: p[1], pageX: p[0], pageY: p[1] }))
        }));
    }

    // ------------------------------------------------------------------
    // 1. round-trip ordinary geometry with per-document memory + clamping
    // ------------------------------------------------------------------

    const w = new WinBox({ title: "editor", x: 40, y: 50, width: 320, height: 240 });
    w.move(60, 80).resize(350, 260);

    check(w.dom.ownerDocument === doc && w.body.ownerDocument === doc, "window starts in the main document");
    check(WinBox.stack(doc).length === 1 && WinBox.stack(odoc).length === 0, "per-document stacks reflect initial placement");

    w.moveToDocument(odoc);

    check(w.dom.ownerDocument === odoc && odoc.body.contains(w.dom), "same dom node is adopted by the target document");
    check(w.x === 60 && w.y === 80 && w.width === 350 && w.height === 260, "first visit seeds the source ordinary rectangle");
    check(w.dom.style.left === "60px" && w.dom.style.width === "350px", "seeded rectangle is rendered through production styles");

    w.move(10, 10).resize(200, 200);
    check(w.x === 10 && w.y === 10 && w.width === 200 && w.height === 200, "ordinary move/resize works in the new host");

    w.moveToDocument(doc);
    check(w.x === 60 && w.y === 80 && w.width === 350 && w.height === 260, "returning restores the main document rectangle");

    w.moveToDocument(odoc);
    check(w.x === 10 && w.y === 10 && w.width === 200 && w.height === 200, "re-visiting restores the target document rectangle");

    // x/y must be clamped so the whole frame stays visible
    const c = new WinBox({ title: "corner", x: 1000, y: 700, width: 320, height: 240 });
    c.moveToDocument(odoc);
    check(c.x <= 640 - c.width && c.y <= 480 - c.height && c.x >= 0 && c.y >= 0, "position is clamped to a fully visible frame");
    check(c.width === 320 && c.height === 240, "fitting dimensions are kept while clamping position");

    // viewport smaller than the window minimum: minimum size wins, origin 0
    host.setViewport(odoc, 300, 200);
    owin.dispatchEvent(new owin.Event("resize"));
    const tiny = new WinBox({ title: "tiny-host", width: 300, height: 200, minwidth: 500, minheight: 400 });
    tiny.moveToDocument(odoc);
    check(tiny.x === 0 && tiny.y === 0 && tiny.width === 500 && tiny.height === 400, "minimum size wins over a smaller viewport at origin 0");
    host.setViewport(odoc, 640, 480);
    owin.dispatchEvent(new owin.Event("resize"));

    // same-document call is a no-op that returns the window itself
    check(w.moveToDocument(odoc) === w && w._doc === odoc, "same-document migration is a no-op returning self");

    // ------------------------------------------------------------------
    // 2. identity, input values, custom listeners and callbacks survive
    // ------------------------------------------------------------------

    const domRef = w.dom, bodyRef = w.body;
    const textarea = odoc.createElement("textarea");
    textarea.value = "draft";
    w.body.textContent = "";
    w.body.appendChild(textarea);
    let inputEvents = 0;
    textarea.addEventListener("input", () => inputEvents++);
    let domPresses = 0;
    w.dom.addEventListener("mousedown", () => domPresses++);
    let moveCallbacks = 0;
    w.onmove = () => moveCallbacks++;

    w.moveToDocument(doc);
    check(w.dom === domRef && w.body === bodyRef && w.body.firstChild === textarea, "dom, body and content node identities are preserved");
    check(textarea.ownerDocument === doc && textarea.value === "draft", "content follows the window and keeps its value");

    textarea.value = "edited in main";
    textarea.dispatchEvent(new win.Event("input", { bubbles: true }));
    check(inputEvents === 1, "custom content listeners keep working after migration");
    mouse(win, "mousedown", w.dom, 5, 5);
    check(domPresses === 1, "custom listeners attached to the window dom survive adoption");

    w.moveToDocument(odoc);
    textarea.value = "edited in frame";
    textarea.dispatchEvent(new owin.Event("input", { bubbles: true }));
    check(inputEvents === 2 && textarea.value === "edited in frame", "new-host input and the same listener both work");
    check(moveCallbacks > 0, "production move callbacks still fire across documents");

    // ------------------------------------------------------------------
    // 3. maximized migration keeps state and never writes a normal record
    // ------------------------------------------------------------------

    const mx = new WinBox({ title: "max", x: 20, y: 20, width: 300, height: 200 });
    const normalMx = { x: mx.x, y: mx.y, width: mx.width, height: mx.height };
    mx.maximize();
    check(mx.dom.style.width === "1280px" && mx.dom.style.height === "800px" && mx.max, "maximized in the main document");
    check(mx.x === normalMx.x && mx.width === normalMx.width, "maximize does not overwrite the ordinary rectangle fields");

    mx.moveToDocument(odoc);
    check(mx.max && mx.dom.ownerDocument === odoc, "maximized state is carried across documents");
    check(mx.dom.style.width === "640px" && mx.dom.style.height === "480px", "maximized rectangle follows the target viewport");
    check(mx.x === normalMx.x && mx.width === normalMx.width, "temporary maximized rectangle is not stored as normal");

    mx.restore();
    check(!mx.max && mx.width === 300 && mx.height === 200 && mx.dom.style.width === "300px", "restore returns to the target ordinary rectangle");

    // ------------------------------------------------------------------
    // 4. minimized migration, bar reflow and restore
    // ------------------------------------------------------------------

    const bar1 = new WinBox({ title: "bar1", x: 0, y: 0, width: 200, height: 150, document: odoc });
    const bar2 = new WinBox({ title: "bar2", x: 0, y: 0, width: 200, height: 150, document: odoc });
    bar1.minimize();
    bar2.minimize();
    check(bar1.min && bar2.min && bar1.dom.style.width === "251px" && bar2.dom.style.left === "250px", "target minimize bar splits its own viewport");

    const km = new WinBox({ title: "migrating-min", x: 30, y: 40, width: 220, height: 160 });
    const normalKm = { x: km.x, y: km.y, width: km.width, height: km.height };
    km.minimize();
    check(km.dom.style.top === (800 - km.header) + "px", "source minimize bar uses the source viewport");

    km.moveToDocument(odoc);
    check(km.min && km.dom.ownerDocument === odoc, "minimized state is carried across documents");
    check(km.dom.style.top === (480 - km.header) + "px", "migrating window joins the target minimize bar immediately");
    check(WinBox.stack(odoc).filter(item => item.min).length === 3, "target bar holds three windows");
    check(WinBox.stack(doc).filter(item => item.min).length === 0, "source bar dropped the migrated window");
    check(km.x === normalKm.x && km.width === normalKm.width, "minimize bar geometry never overwrites the normal rectangle");

    // resizing only the target document reflows only the target bar
    host.setViewport(odoc, 400, 300);
    owin.dispatchEvent(new owin.Event("resize"));
    check(bar1.dom.style.top === (300 - bar1.header) + "px" && bar1.dom.style.width === "134px", "target bar reflows on target resize");
    check(bar2.dom.style.left === "133px" && km.dom.style.left === "266px", "the whole target bar is re-laid-out");
    check(km.dom.style.top === (300 - km.header) + "px", "migrated minimized window follows the target bar");
    win.dispatchEvent(new win.Event("resize"));
    check(bar1.dom.style.top === (300 - bar1.header) + "px" && bar1.dom.style.width === "134px", "source resize does not touch the target minimize bar");
    host.setViewport(odoc, 640, 480);
    owin.dispatchEvent(new owin.Event("resize"));

    km.restore();
    check(!km.min && km.width === normalKm.width && km.height === normalKm.height, "restore after migration uses the ordinary rectangle");

    // ------------------------------------------------------------------
    // 5. per-document viewport resize: target-only maximized follow-up
    // ------------------------------------------------------------------

    const mxDock = new WinBox({ title: "dock-max", width: 260, height: 180, document: odoc });
    mxDock.maximize();
    check(mxDock.dom.style.width === "640px", "maximized against the small viewport");
    host.setViewport(odoc, 500, 360);
    owin.dispatchEvent(new owin.Event("resize"));
    check(mxDock.dom.style.width === "500px" && mxDock.dom.style.height === "360px", "maximized window follows its own document resize");
    check(mx.dom.style.width === "300px", "an ordinary window in the other document is untouched");
    host.setViewport(odoc, 640, 480);
    owin.dispatchEvent(new owin.Event("resize"));

    // ------------------------------------------------------------------
    // 6. in-flight gesture cancellation and single-fire new gestures
    // ------------------------------------------------------------------

    const g = new WinBox({ title: "gesture", x: 40, y: 50, width: 300, height: 200 });
    // keep mousedown deterministic: the title bar double-click would otherwise maximize
    g.addClass("no-max");
    const drag = g.dom.querySelector(".wb-drag");

    mouse(win, "mousedown", drag, 10, 10);
    check(g._gestures.length === 1, "mousedown starts one drag gesture on the current host");
    mouse(win, "mousemove", win, 60, 70);
    const frozen = { x: g.x, y: g.y, width: g.width, height: g.height };
    check(g.x === 90 && g.y === 110, "drag updates against the source viewport coordinates");

    g.moveToDocument(odoc);
    check(g._gestures.length === 0 && !odoc.body.classList.contains("wb-lock"), "migration cancels the unfinished gesture");
    check(!doc.body.classList.contains("wb-lock"), "migration removes the drag lock from the old host body");

    mouse(win, "mousemove", win, 500, 500);
    mouse(win, "mouseup", win, 500, 500);
    check(g.x === frozen.x && g.y === frozen.y, "late move/up events from the old host cannot modify the window");

    mouse(owin, "mousedown", drag, 0, 0);
    check(g._gestures.length === 1, "a new gesture can start on the target host");
    mouse(owin, "mousedown", drag, 0, 0);
    check(g._gestures.length === 1, "the new gesture takes effect only once");
    mouse(owin, "mousemove", owin, 50, 60);
    check(g.x === frozen.x + 50 && g.y === frozen.y + 60, "target-host mousemove coordinates drive the same window");
    mouse(owin, "mouseup", owin, 50, 60);
    check(g._gestures.length === 0, "target-host mouseup ends the gesture");
    const afterUp = { x: g.x, y: g.y };
    mouse(owin, "mousemove", owin, 500, 500);
    check(g.x === afterUp.x && g.y === afterUp.y, "move events after mouseup stay inert");

    // migrating back mid-gesture cannot revive the gesture on either side
    mouse(owin, "mousedown", drag, 5, 5);
    g.moveToDocument(doc);
    check(g._gestures.length === 0, "gesture is cancelled when migrating back");
    mouse(owin, "mousemove", owin, 600, 600);
    mouse(owin, "mouseup", owin, 600, 600);
    check(g._gestures.length === 0, "the old host cannot revive a cancelled gesture");

    // resize handles + touch listeners are bound to the current view too
    const se = g.dom.querySelector(".wb-se");
    mouse(win, "mousedown", se, 20, 20);
    check(g._gestures.length === 1, "resize handle starts a gesture");
    g.moveToDocument(odoc);
    check(g._gestures.length === 0, "resize gesture is cancelled by migration");
    mouse(win, "mousemove", win, 500, 500);
    const sizeFrozen = { width: g.width, height: g.height };
    check(g.width === sizeFrozen.width && g.height === sizeFrozen.height, "stale resize events cannot change dimensions");

    touch(owin, "touchstart", drag, [[10, 10]]);
    check(g._gestures.length === 1, "touchstart starts a gesture on the target view");
    touchWindow(owin, "touchmove", [[50, 70]]);
    g.moveToDocument(doc);
    check(g._gestures.length === 0, "touch gesture is cancelled by migration");
    const touchPos = { x: g.x, y: g.y };
    touchWindow(owin, "touchend", [[]]);
    check(g._gestures.length === 0 && g.x === touchPos.x && g.y === touchPos.y, "stale touchend cannot revive or move the window");

    // ------------------------------------------------------------------
    // 7. independent focus candidates across documents
    // ------------------------------------------------------------------

    const fa = new WinBox({ title: "focus-a", x: 0, y: 0, width: 200, height: 150 });
    const fb = new WinBox({ title: "focus-b", x: 0, y: 0, width: 200, height: 150, document: odoc });
    check(fa.focused && fb.focused, "each document can have one focused window");

    mouse(win, "mousedown", doc.body, 1, 1);
    check(!fa.focused && fb.focused, "clicking the main background does not blur the other document");
    mouse(owin, "mousedown", odoc.body, 1, 1);
    check(!fa.focused && !fb.focused, "each background click only blurs its own document");

    fa.focus();
    const fc = new WinBox({ title: "focus-c", x: 0, y: 400, width: 200, height: 150 });
    check(fc.focused && !fa.focused, "the new main window takes focus within its document");
    fc.moveToDocument(odoc);
    const sourceFocus = WinBox.stack(doc).filter(item => item.focused);
    check(fc.focused && fc._doc === odoc, "a focused visible window gains focus in the target document");
    check(sourceFocus.length === 1 && sourceFocus[0]._doc === doc && sourceFocus[0] !== fc, "the source document re-selects its own focus candidate");
    check(fb._doc === odoc && !fb.focused, "the target's previously focused window is blurred by the newcomer");

    // moving a non-focused window disturbs neither side
    mouse(win, "mousedown", doc.body, 1, 1);
    check(WinBox.stack(doc).every(item => !item.focused), "the source document is now without a focused window");
    const blurCount = { fc: 0 };
    fc.onblur = () => blurCount.fc++;
    check(!fa.focused, "the migrating window itself is not focused");
    fa.moveToDocument(odoc);
    check(!fa.focused, "a non-focused window does not steal focus when moved");
    check(fc.focused && blurCount.fc === 0, "the target focus is undisturbed by a non-focused move");
    check(WinBox.stack(doc).every(item => !item.focused), "the source focus state is undisturbed by a non-focused move");
    fa.moveToDocument(doc);

    // hidden windows keep hidden and never steal focus
    fc.focus();
    const hidden = new WinBox({ title: "hidden", x: 10, y: 10, width: 180, height: 120, hidden: true });
    check(hidden.hidden && !hidden.focused, "hidden windows start without focus");
    hidden.moveToDocument(odoc);
    check(hidden.hidden && hidden.dom.classList.contains("hide") && fc.focused, "hidden state survives migration without stealing focus");
    hidden.moveToDocument(doc);

    // ------------------------------------------------------------------
    // 7b. real title bar, resize handle and control buttons in the target
    // ------------------------------------------------------------------

    const ctl = new WinBox({ title: "controls", x: 30, y: 30, width: 300, height: 220, class: "no-max" });
    ctl.moveToDocument(odoc);
    check(ctl.dom.ownerDocument === odoc, "control window lives in the target document");

    // real minimize button of the adopted dom
    ctl.dom.querySelector(".wb-min").click();
    check(ctl.min && ctl.dom.classList.contains("min"), "the target document minimize button works on the same window");
    check(WinBox.stack(odoc).filter(item => item.min).includes(ctl), "the target minimize bar owns the minimized window");

    // clicking the title bar of a minimized window restores it
    mouse(owin, "mousedown", ctl.dom.querySelector(".wb-drag"), 2, 2);
    check(!ctl.min && !ctl.dom.classList.contains("min"), "a real title bar press restores the minimized window in the target");

    // real close button is vetoed first, then allowed
    ctl.onclose = () => true;
    ctl.dom.querySelector(".wb-close").click();
    check(ctl.dom !== null && WinBox.stack(odoc).includes(ctl), "a vetoed close button keeps the adopted window alive");
    ctl.onclose = null;
    ctl.dom.querySelector(".wb-close").click();
    check(ctl.dom === null && !WinBox.stack(odoc).includes(ctl), "the target close button closes the same window");

    // migration must never invoke onclose or unmount the content
    const guardShelf = doc.createElement("section");
    const guardNode = odoc.createElement("div");
    guardShelf.appendChild(guardNode);
    doc.body.appendChild(guardShelf);
    const guard = new WinBox({ title: "guard", width: 240, height: 180, mount: guardNode });
    let closeAttempts = 0;
    guard.onclose = () => { closeAttempts++; return true; };
    guard.moveToDocument(odoc);
    guard.moveToDocument(doc);
    guard.moveToDocument(odoc);
    check(closeAttempts === 0, "migration never triggers onclose");
    check(guard.body.firstChild === guardNode && guardNode.ownerDocument === odoc, "migration never unmounts or copies the content");
    guard.onclose = null;
    guard.close();
    check(guardShelf.firstChild === guardNode, "the borrowed node is returned only on a real close");

    // ------------------------------------------------------------------
    // 8. mount backstore survives migration; only a real close returns it
    // ------------------------------------------------------------------

    const shelf = doc.createElement("section");
    const input = doc.createElement("input");
    input.value = "keep-this";
    shelf.appendChild(input);
    doc.body.appendChild(shelf);
    let changes = 0;
    input.addEventListener("change", () => changes++);

    const mounted = new WinBox({ title: "mounted", mount: input, width: 240, height: 180 });
    check(mounted.body.firstChild === input, "constructor mount places the real node");
    mounted.moveToDocument(odoc);
    check(mounted.body.firstChild === input && input.ownerDocument === odoc, "migration carries the borrowed node without unmounting");
    mounted.moveToDocument(doc);
    check(shelf.firstChild !== input && mounted.body.firstChild === input, "migration never returns the node to its backstore");

    mounted.onclose = () => true;
    check(mounted.close() === true, "vetoed close keeps the window alive");
    check(mounted.body.firstChild === input && WinBox.stack().includes(mounted), "vetoed close keeps the mounted node and registry entry");
    mounted.onclose = null;
    mounted.close();
    check(shelf.firstChild === input && input.value === "keep-this", "real close returns the node to its original backstore with its value");
    input.dispatchEvent(new win.Event("change", { bubbles: true }));
    check(changes === 1, "the returned node still owns its original listener");

    // ------------------------------------------------------------------
    // 9. invalid targets and rejected migrations change nothing
    // ------------------------------------------------------------------

    const victim = new WinBox({ title: "victim", x: 12, y: 34, width: 280, height: 190 });
    const snapshot = {
        x: victim.x, y: victim.y, width: victim.width, height: victim.height,
        doc: victim._doc, focused: victim.focused
    };
    const invalidTargets = [null, undefined, {}, doc.createElement("div"), { nodeType: 9, defaultView: null, body: doc.body }];
    for(const target of invalidTargets){

        let threw = false;
        try{ victim.moveToDocument(target); }
        catch(e){ threw = e instanceof TypeError; }
        check(threw, "invalid document target raises a TypeError");
    }

    // the constructor document option is validated the same way and leaves no trace
    const registrySize = WinBox.stack().length;
    let ctorError = false;
    try{ new WinBox({ title: "bad-doc", document: { nodeType: 9, defaultView: null, body: doc.body } }); }
    catch(e){ ctorError = e instanceof TypeError; }
    check(ctorError, "an invalid constructor document raises a TypeError");
    check(WinBox.stack().length === registrySize, "a rejected constructor never registers a window");
    check(victim._doc === snapshot.doc && doc.body.contains(victim.dom), "failed validation never moves the DOM");
    check(victim.x === snapshot.x && victim.y === snapshot.y && victim.width === snapshot.width && victim.height === snapshot.height, "failed validation never changes geometry");
    check(victim.focused === snapshot.focused, "failed validation never changes focus");
    check(WinBox.stack(doc).includes(victim) && !WinBox.stack(odoc).includes(victim), "failed validation never changes the window stacks");

    const modal = new WinBox({ title: "modal", modal: true, width: 300, height: 200 });
    let modalError = false;
    try{ modal.moveToDocument(odoc); } catch(e){ modalError = e instanceof Error && !(e instanceof TypeError); }
    check(modalError && modal._doc === doc, "modal windows reject migration with an Error and stay put");

    Object.defineProperty(doc, "fullscreenElement", { configurable: true, get(){ return victim.dom; } });
    let fsError = false;
    try{ victim.moveToDocument(odoc); } catch(e){ fsError = e instanceof Error && !(e instanceof TypeError); }
    check(fsError && victim._doc === doc, "browser-fullscreen windows reject migration with an Error");
    delete doc.fullscreenElement;
    check(victim.moveToDocument(odoc) === victim && victim._doc === odoc, "migration is allowed again after exiting fullscreen");

    let closedError = false;
    victim.close();
    try{ victim.moveToDocument(doc); } catch(e){ closedError = e instanceof Error && !(e instanceof TypeError); }
    check(closedError, "a closed window rejects migration with an Error");

    // ------------------------------------------------------------------
    // 10. registry semantics and listener hygiene after repeated churn
    // ------------------------------------------------------------------

    const totalBefore = WinBox.stack().length;
    check(WinBox.stack(doc).every(item => item._doc === doc) && WinBox.stack(odoc).every(item => item._doc === odoc), "per-document stack contents match ownership");
    const arr1 = WinBox.stack(doc);
    const arr2 = WinBox.stack(doc);
    check(arr1 !== arr2 && arr1.length === arr2.length, "stack(doc) returns a fresh array each call");
    check(WinBox.stack().length === totalBefore, "stack() without arguments still lists every live window");

    // repeated migration churn must leave no operable listeners on old hosts
    const churn = new WinBox({ title: "churn", width: 200, height: 150, class: "no-max" });
    for(let i = 0; i < 4; i++){

        churn.moveToDocument(odoc);
        mouse(owin, "mousedown", churn.dom.querySelector(".wb-drag"), 1, 1);
        churn.moveToDocument(doc);
        mouse(owin, "mousemove", owin, 400, 400);
        mouse(owin, "mouseup", owin, 400, 400);
    }
    check(churn._doc === doc && churn._gestures.length === 0, "repeated migrations keep cancelling old-host gestures");
    const churnPos = { x: churn.x, y: churn.y };
    mouse(owin, "mousemove", owin, 600, 600);
    check(churn.x === churnPos.x && churn.y === churnPos.y, "no stale old-host listener survives the churn");
    churn.close();
    check(!WinBox.stack().includes(churn) && !WinBox.stack(doc).includes(churn), "close removes the window from every registry");
    let noThrow = true;
    try{
        win.dispatchEvent(new win.Event("resize"));
        owin.dispatchEvent(new owin.Event("resize"));
        mouse(win, "mousemove", win, 10, 10);
    }
    catch(e){ noThrow = false; }
    check(noThrow, "old document listeners keep firing safely after the window is gone");

    // cleanup every remaining window so the global registry ends empty
    for(const item of WinBox.stack().slice()){

        item.onclose = null;
        item.close();
    }
    check(WinBox.stack().length === 0 && WinBox.stack(doc).length === 0 && WinBox.stack(odoc).length === 0, "all windows are cleaned up across both documents");
    shelf.remove();
}
