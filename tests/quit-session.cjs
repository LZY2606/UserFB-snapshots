/*
 * Lifecycle tests for the revocable whole-application quit session.
 *
 * Runs through task_support/run.cjs target against the real production
 * main/window/document/dialog/IPC modules loaded by the VM host. No Electron
 * and no editor UI are started; save callbacks are driven manually.
 */

const path = require("node:path");
const { createHost } = require("../task_support/host.cjs");

const APP_DIR = path.resolve(__dirname, "..", "app");
const QP_PATH = path.join(APP_DIR, "renderer", "quit-prepare.js");
const COMMANDS_MAIN_PATH = path.join(APP_DIR, "commands-main.js");
const RENDERER_COMMANDS_PATH = path.join(APP_DIR, "renderer", "commands.js");

// Let several rounds of setImmediate scheduled by the VM-loaded coordinator
// and the host's synchronous IPC dispatch drain.
const flush = (ms = 25) => new Promise((resolve) => setTimeout(resolve, ms));

function tick () {
    return new Promise((resolve) => setImmediate(resolve));
}

// Replace the host's scriptable dialog boundary with a call-order script.
// script.message(win, options, callIndex) -> choice id (0 cancel, 1 discard, 2 save)
// script.save(win, options, callIndex) -> path string / falsy (Save As cancel)
function scriptDialogs (h, script) {
    const dialog = h.electron.dialog;
    const original = {
        message: dialog.showMessageBoxSync,
        save: dialog.showSaveDialogSync,
        open: dialog.showOpenDialogSync
    };
    const calls = { message: [], save: [], open: [] };
    dialog.showMessageBoxSync = function (win, options) {
        calls.message.push({ winId: win && win.id, buttons: options && options.buttons });
        if (script && typeof script.message === "function") {
            return script.message(win, options, calls.message.length - 1);
        }
        return script && typeof script.defaultChoice === "number" ? script.defaultChoice : 0;
    };
    dialog.showSaveDialogSync = function (win, options) {
        calls.save.push({ winId: win && win.id, defaultPath: options && options.defaultPath });
        if (script && typeof script.save === "function") {
            return script.save(win, options, calls.save.length - 1);
        }
        return script && typeof script.defaultSavePath !== "undefined" ? script.defaultSavePath : undefined;
    };
    dialog.showOpenDialogSync = function (win, options) {
        calls.open.push({ winId: win && win.id });
        return script && typeof script.open === "function" ? script.open(win, options, calls.open.length - 1) : undefined;
    };
    return {
        calls,
        restore () {
            dialog.showMessageBoxSync = original.message;
            dialog.showSaveDialogSync = original.save;
            dialog.showOpenDialogSync = original.open;
        }
    };
}

// Create a host and remove the auto-created initial window so window ids and
// membership sets are fully deterministic.
async function freshHost (options) {
    const h = createHost(options || {});
    const initial = [...h.windows.values()][0];
    if (initial) {
        initial.destroy();
        await tick();
    }
    return h;
}

// Create a real host window + host document and bind the production quit
// preparation module to its renderer IPC bus.
function openDocument (h, opts = {}) {
    const w = h.open();
    const r = h.documentFor(w);
    const QP = r.renderer.load(QP_PATH);
    QP.install(r.doc);
    if (opts.clean) {
        r.doc.setClean();
    } else if (opts.data !== undefined) {
        r.edit(opts.data);
    }
    return { w, r, QP };
}

function emitSystemBeforeQuit (h) {
    const event = {
        defaultPrevented: false,
        preventDefault () { this.defaultPrevented = true; }
    };
    h.app.emit("before-quit", event);
    return event;
}

function triggerMenuQuit (h) {
    const commands = h.main.load(COMMANDS_MAIN_PATH);
    commands.quit(h.abrApp);
}

function triggerRendererQuit (r, w) {
    const commands = r.renderer.load(RENDERER_COMMANDS_PATH);
    commands.quit(w, r.doc, null);
}

function quitTrace (h) {
    return h.trace.filter((entry) => entry[0] === "app.quit").map((entry) => entry[1]);
}

function destroyTrace (h) {
    return h.trace.filter((entry) => entry[0] === "destroy").map((entry) => entry[1]);
}

// Destroy traces for the windows created by a scenario (freshHost already
// destroyed the host's auto-created initial window).
function destroysFor (h, ...ids) {
    const set = new Set(ids);
    return destroyTrace(h).filter((id) => set.has(id));
}

function prepareSends (h, winId) {
    return h.trace.filter((entry) => entry[0] === "send" && entry[1] === winId && entry[2] === "quit-prepare").length;
}

exports.run = async function run (check) {

    /* ------------------------------------------------------------------ */
    /* Group 1: prepare-cancel                                             */
    /* ------------------------------------------------------------------ */
    await check.group("prepare-cancel", async () => {

        // 1a. System before-quit, single dirty window, user cancels: the whole
        //     session aborts; the editor and watcher survive untouched.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 0 });
            const { w, r } = openDocument(h);

            const event = emitSystemBeforeQuit(h);
            check.ok(event.defaultPrevented, "before-quit is held while preparing");
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.equal(coord.session, null, "cancel releases the active session");
            check.ok(coord.events.some((e) => e.type === "session-aborted" && e.reason === "cancel"),
                "session-aborted(cancel) recorded");
            check.ok(!w.destroyed, "cancel keeps the window alive");
            check.equal(h.windows.size, 1, "no window destroyed after cancel");
            check.equal(r.state().data, "first", "editor content preserved after cancel");
            check.equal(r.state().dirty, true, "document still dirty/editable after cancel");
            check.equal(r.state().watchClosed, 0, "cancel does not close the watcher");
            check.equal(r.state().watchRunning, true, "watcher keeps running after cancel");
            check.equal(destroysFor(h, w.id).length, 0, "no destroy trace for the cancelled window");
            check.equal(quitTrace(h).length, 0, "direct before-quit trigger issues no app.quit call");
            check.equal(script.calls.message.length, 1, "exactly one close dialog shown");

            // Opening documents works again after a cancelled preparation.
            const reopened = h.open();
            check.equal(h.windows.size, 2, "open works after cancel");
            check.ok(!reopened.destroyed, "post-cancel open creates a live window");
            check.equal(h.abrApp.quitCoordinator.session, null, "no session resurrected by open");
            script.restore();
        }

        // 1b. "Approve first, then cancel": window A chooses Discard (its
        //     approval is recorded), window B cancels -> the entire quit ends;
        //     both windows stay editable and neither watcher is closed.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: (_win, _opts, i) => [1, 0][i] });
            const a = openDocument(h);
            const b = openDocument(h);

            emitSystemBeforeQuit(h);
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.equal(coord.session, null, "one cancel aborts the aggregate session");
            check.ok(coord.events.some((e) => e.type === "session-aborted" && e.reason === "cancel"),
                "abort reason is cancel");
            check.ok(coord.events.some((e) => e.type === "member-approved" && e.windowId === a.w.id && e.decision === "discard"),
                "first window's discard approval was recorded before the cancel");
            check.ok(!a.w.destroyed && !b.w.destroyed, "both windows survive the aggregate cancel");
            check.equal(h.windows.size, 2, "both windows still registered");
            check.equal(a.r.state().data, "first", "approved-by-discard window content not cleared");
            check.equal(b.r.state().data, "first", "cancelling window content preserved");
            check.equal(a.r.state().watchClosed, 0, "discard approval in a failed session does not release watcher");
            check.equal(b.r.state().watchClosed, 0, "cancel window watcher untouched");
            check.equal(destroysFor(h, a.w.id, b.w.id).length, 0, "nothing destroyed when the aggregate quits");
            check.equal(script.calls.message.length, 2, "each live window got its close dialog");
            script.restore();
        }

        // 1c. A cancelled session is revocable: a later quit starts a brand new
        //     session id and can complete successfully.
        {
            const h = await freshHost();
            // Session 1: window a cancels (b's deferred dispatch is skipped by
            // the abort). Session 2: a and b both choose Discard.
            const script = scriptDialogs(h, { message: (_win, _opts, i) => [0, 1, 1][i] ?? 1 });
            const a = openDocument(h);
            const b = openDocument(h);

            emitSystemBeforeQuit(h);
            await flush();
            check.equal(h.abrApp.quitCoordinator.session, null, "first session cancelled");

            const second = emitSystemBeforeQuit(h);
            check.ok(second.defaultPrevented, "new quit is held by the new session");
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.ok(coord.session && coord.session.status === "committing", "second session reaches commit");
            check.equal(coord.events.filter((e) => e.type === "session-start").length, 2,
                "cancel then quit starts a fresh session (two starts)");
            check.ok(a.w.destroyed && b.w.destroyed, "new session destroys both windows after approval");
            check.equal(quitTrace(h).filter((prevented) => prevented === false).length, 1,
                "exactly one final non-prevented app.quit");
            script.restore();
        }
    });

    /* ------------------------------------------------------------------ */
    /* Group 2: revision-save                                              */
    /* ------------------------------------------------------------------ */
    await check.group("revision-save", async () => {

        // 2a. Save approves exactly the written revision; success commits and
        //     releases the watcher; the renderer quit command path is used.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 2 });
            const { w, r } = openDocument(h);

            triggerRendererQuit(r, w);
            check.equal(h.quitCalls, 1, "renderer quit command delegates to app.quit");
            check.equal(quitTrace(h)[0], true, "the triggering app.quit is held (prevented)");
            await flush();

            check.equal(h.writes.length, 1, "production save queues one write");
            check.equal(h.writes[0].data, "first", "the written payload is the captured revision");
            check.equal(h.writes[0].file, "document.md", "write targets the document path");
            check.equal(r.state().watchRunning, false, "watcher paused while the write is pending");
            check.ok(!w.destroyed, "window waits for the save callback");

            h.writes[0].callback(null);
            await flush();

            check.ok(w.destroyed, "successful save + fence destroys the window via main");
            check.equal(h.windows.size, 0, "no windows remain");
            check.equal(r.state().watchClosed, 1, "commit releases the document watcher");
            check.equal(r.state().dirty, false, "saved revision marked clean");
            check.equal(quitTrace(h).filter((prevented) => prevented === false).length, 1,
                "exactly one final app.quit after approval");
            check.equal(h.quitCalls, 2, "one held trigger quit plus one final quit");
            check.equal(script.calls.message.length, 1, "one close dialog for the save decision");
            script.restore();
        }

        // 2b. Edit lands while the save write is pending: the written version
        //     ('first') must not be approved; the window is re-processed for
        //     the new revision ('second-version') and discard is chosen there.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: (_win, _opts, i) => [2, 1][i] });
            const { w, r } = openDocument(h);

            emitSystemBeforeQuit(h);
            await flush();
            check.equal(h.writes.length, 1, "first round queued its write");
            check.equal(h.writes[0].data, "first", "write captured the pre-edit revision");

            // New edit during the asynchronous save wait.
            r.edit("second-version");
            h.writes[0].callback(null); // write of 'first' succeeds
            await flush();

            const coord = h.abrApp.quitCoordinator;
            const approvals = coord.events.filter((e) => e.type === "member-approved");
            check.equal(script.calls.message.length, 2, "version change re-opens the close dialog");
            check.equal(approvals.length, 1, "only the re-processed revision produces an approval");
            check.equal(approvals[0].revision, "content:second-version",
                "approval corresponds to the current edited version, not the written one");
            check.equal(approvals[0].decision, "discard", "second dialog choice is discard");
            check.ok(!coord.events.some((e) => e.type === "member-approved" && e.revision === "content:first"),
                "stale written revision was never approved");
            check.equal(h.writes.length, 1, "discard of the new version triggers no second write");
            check.ok(w.destroyed, "commit proceeds for the current revision");
            check.equal(r.state().data, "second-version", "editor content is not cleared by discard approval");
            check.equal(r.state().watchClosed, 1, "watcher released at commit");
            check.equal(quitTrace(h).filter((p) => p === false).length, 1, "single final quit");
            script.restore();
        }

        // 2c. A second edit-during-save where the re-process chooses Save:
        //     the new revision is written through a second manually driven
        //     callback and only then approved.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: (_win, _opts, i) => [2, 2][i] });
            const { w, r } = openDocument(h);

            emitSystemBeforeQuit(h);
            await flush();
            r.edit("third-version");
            h.writes[0].callback(null); // first write completes (stale revision)
            await tick();
            check.equal(script.calls.message.length, 2, "re-processing asks again");
            check.equal(h.writes.length, 2, "re-processed save queues a fresh write");
            check.equal(h.writes[1].data, "third-version", "second write carries the current revision");

            h.writes[1].callback(null);
            await flush();

            const approvals = h.abrApp.quitCoordinator.events.filter((e) => e.type === "member-approved");
            check.equal(approvals.length, 1, "one final approval");
            check.equal(approvals[0].revision, "content:third-version", "final approval matches the actually written revision");
            check.equal(approvals[0].decision, "save", "re-processed decision is save");
            check.ok(w.destroyed, "window destroyed after the current revision was saved");
            check.equal(r.state().watchClosed, 1, "watcher released");
            script.restore();
        }

        // 2d. Write failure ends the aggregate quit: the error boundary trace
        //     is recorded, the session aborts, window stays editable and the
        //     watcher is resumed (never closed).
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 2 });
            const { w, r } = openDocument(h);

            emitSystemBeforeQuit(h);
            await flush();
            check.equal(h.writes.length, 1, "write was queued");
            h.writes[0].callback(new Error("EIO: disk on fire"));
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.equal(coord.session, null, "write failure aborts the session");
            check.ok(coord.events.some((e) => e.type === "session-aborted" && e.reason === "write-failed"),
                "abort reason write-failed");
            check.ok(h.trace.some((t) => t[0] === "write-error" && t[1] === w.id),
                "existing fileAccessDenied boundary was invoked");
            check.ok(!w.destroyed, "failed write keeps the window open");
            check.equal(h.windows.size, 1, "window set unchanged");
            check.equal(r.state().data, "first", "document still editable after write failure");
            check.equal(r.state().watchClosed, 0, "watcher not closed on write failure");
            check.equal(r.state().watchRunning, true, "watcher resumed after the failed write");
            check.equal(destroysFor(h, w.id).length, 0, "no destruction after write failure");
            script.restore();
        }

        // 2e. Save As cancelled for a pathless document aborts the session and
        //     queues no write.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, {
                message: () => 2,
                save: () => undefined // user cancels the Save As dialog
            });
            const { w, r } = openDocument(h);
            r.doc.path = "";

            emitSystemBeforeQuit(h);
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.equal(coord.session, null, "Save As cancel aborts the session");
            check.ok(coord.events.some((e) => e.type === "session-aborted" && e.reason === "save-as-cancelled"),
                "abort reason save-as-cancelled");
            check.equal(script.calls.save.length, 1, "Save As dialog was opened once");
            check.equal(h.writes.length, 0, "no write queued after Save As cancel");
            check.ok(!w.destroyed, "window survives Save As cancel");
            check.equal(r.state().data, "first", "content preserved");
            check.equal(r.state().watchClosed, 0, "watcher untouched");
            script.restore();
        }

        // 2f. A version change caught at the final commit fence invalidates the
        //     prior approval: the window is re-processed for the new revision
        //     and only then committed.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: (_win, _opts, i) => [1, 1][i] });
            const { w, r } = openDocument(h);

            // Mutate the document on the revision read performed by the fence.
            const originalGetData = r.doc.getData.bind(r.doc);
            let getDataCalls = 0;
            r.doc.getData = function () {
                getDataCalls++;
                if (getDataCalls === 2) {
                    r.edit("fence-edit-version");
                }
                return originalGetData();
            };

            emitSystemBeforeQuit(h);
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.ok(w.destroyed, "fence mismatch reprocessing still reaches commit");
            check.equal(script.calls.message.length, 2, "fence change re-opens the close dialog");
            check.ok(coord.events.some((e) => e.type === "revision-changed"),
                "revision-changed barrier event recorded");
            const approvals = coord.events.filter((e) => e.type === "member-approved").map((e) => e.revision);
            check.equal(approvals[approvals.length - 1], "content:fence-edit-version",
                "commit uses the post-change revision, not the stale approval");
            check.equal(quitTrace(h).filter((p) => p === false).length, 1, "single final quit");
            check.equal(r.state().watchClosed, 1, "watcher released only at commit");
            script.restore();
        }

        // 2g. A pathless document chooses Save -> Save As returns a new path
        //     (extension appended); the write targets that path and the session
        //     commits the newly saved revision.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, {
                message: () => 2,
                save: () => "new-document"
            });
            const { w, r } = openDocument(h);
            r.doc.path = "";

            emitSystemBeforeQuit(h);
            await flush();
            check.equal(script.calls.save.length, 1, "Save As dialog opened");
            check.equal(h.writes.length, 1, "one write to the chosen path");
            check.equal(h.writes[0].file, "new-document.md", "extension appended like AbrDocument.saveAs");
            check.equal(h.writes[0].data, "first", "written payload is the current revision");

            h.writes[0].callback(null);
            await flush();

            const approvals = h.abrApp.quitCoordinator.events.filter((e) => e.type === "member-approved");
            check.equal(approvals[approvals.length - 1].decision, "save", "Save As round approves a save");
            check.ok(w.destroyed, "Save As success commits the quit");
            check.equal(r.state().watchClosed, 1, "watcher released at commit");
            script.restore();
        }
    });

    /* ------------------------------------------------------------------ */
    /* Group 3: membership-lifecycle                                       */
    /* ------------------------------------------------------------------ */
    await check.group("membership-lifecycle", async () => {

        // 3a. A window opened while preparation is underway joins the SAME
        //     session and is prepared as a member of the current set.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 2 }); // w1 always chooses Save
            const first = openDocument(h);
            emitSystemBeforeQuit(h);
            await flush();
            check.equal(h.writes.length, 1, "first window reached its pending save");

            // New window joins mid-session; bind its renderer immediately.
            const joined = openDocument(h, { clean: true });
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.ok(coord.session, "session still active while first save is pending");
            check.ok(coord.events.some((e) => e.type === "member-added" && e.windowId === joined.w.id),
                "new window registered into the active session");
            check.equal(prepareSends(h, joined.w.id), 1, "prepare request sent to the joined window");
            check.ok(coord.session.members.has(joined.w.id), "joined window is a session member");

            h.writes[0].callback(null); // first window save completes
            await flush();

            check.ok(first.w.destroyed && joined.w.destroyed, "both original and joined windows commit");
            check.equal(h.windows.size, 0, "all windows closed by the one session");
            check.equal(first.r.state().watchClosed, 1, "first watcher released at commit");
            check.equal(joined.r.state().watchClosed, 1, "joined watcher released at commit");
            check.equal(quitTrace(h).filter((p) => p === false).length, 1, "single final app.quit for the joined session");
            script.restore();
        }

        // 3b. A window that closes through its own single-window flow during
        //     preparation is removed from the session set; the session commits
        //     only the remaining live member.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 2 });
            const waiting = openDocument(h);       // dirty -> save pending
            const natural = openDocument(h, { clean: true }); // clean -> auto-approved

            emitSystemBeforeQuit(h);
            await flush();
            check.equal(h.writes.length, 1, "waiting window has a pending save");
            const coord = h.abrApp.quitCoordinator;
            check.ok(coord.session.members.has(natural.w.id), "natural-close window is a member first");

            // User closes the second window with the normal local close flow.
            natural.r.doc.close(false, true);
            check.ok(natural.w.destroyed, "normal single-window close destroys its window");
            await tick();

            check.ok(!coord.session.members.has(natural.w.id), "naturally closed window removed from session set");
            check.ok(coord.events.some((e) => e.type === "member-removed" && e.windowId === natural.w.id),
                "member-removed recorded");
            check.equal(natural.r.state().watchClosed, 1, "normal close releases that document watcher");

            h.writes[0].callback(null);
            await flush();

            check.ok(waiting.w.destroyed, "remaining window commits with the session");
            check.equal(h.windows.size, 0, "set is empty after commit");
            const destroys = destroyTrace(h);
            check.equal(destroys.filter((id) => id === natural.w.id).length, 1,
                "natural window destroyed exactly once (local flow)");
            check.equal(destroys.filter((id) => id === waiting.w.id).length, 1,
                "waiting window destroyed exactly once (commit)");
            check.equal(waiting.r.state().watchClosed, 1, "committed window watcher released");
            script.restore();
        }

        // 3c. Repeated quit triggers reuse the current session: one session,
        //     one dialog round per window, no duplicated prepare fan-out.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 2 });
            const { w, r } = openDocument(h);

            const firstEvent = emitSystemBeforeQuit(h);
            check.ok(firstEvent.defaultPrevented, "first trigger held");
            triggerMenuQuit(h);   // real commands-main quit -> app.quit -> before-quit
            triggerRendererQuit(r, w); // real renderer quit command -> remote.app.quit
            await flush();

            const coord = h.abrApp.quitCoordinator;
            check.equal(coord.events.filter((e) => e.type === "session-start").length, 1,
                "repeated triggers reuse one session");
            check.equal(script.calls.message.length, 1, "dialog shown only once despite repeated triggers");
            check.equal(h.writes.length, 1, "only one save round");
            check.equal(prepareSends(h, w.id), 1, "single prepare fan-out");
            check.equal(quitTrace(h).filter((p) => p === true).length, 2,
                "the two app.quit triggers are both held by before-quit");

            h.writes[0].callback(null);
            await flush();

            check.ok(w.destroyed, "session completes after the shared save");
            check.equal(quitTrace(h).filter((p) => p === false).length, 1, "one final quit");
            check.equal(coord.session.status, "committing", "session reached irreversible commit");
            script.restore();
        }

        // 3d. After a cancellation a new session starts; a late save completion
        //     and a stale IPC reply from the old session cannot touch the new
        //     session's windows.
        {
            const h = await freshHost();
            // call order: A session1 Save; B session1 Cancel;
            // B session2 Discard (A is clean after its old save flushed).
            const script = scriptDialogs(h, { message: (_win, _opts, i) => [2, 0, 1][i] });
            const a = openDocument(h);
            const b = openDocument(h);

            emitSystemBeforeQuit(h); // session 1
            await flush();
            check.equal(h.abrApp.quitCoordinator.session, null, "session 1 cancelled by B");
            check.equal(h.writes.length, 1, "A's session-1 save is still queued");

            // Late completion of the old session's write.
            h.writes[0].callback(null);
            await flush();
            check.equal(a.r.state().watchClosed, 0, "old save success does not close the watcher");
            check.ok(!a.w.destroyed && !b.w.destroyed, "old save completion closes nothing");

            // Raw stale IPC reply tagged with the dead session id.
            h.emitIpc(a.w, "quit-prepare-reply", { sessionId: 1, result: "approved", revision: "stale" });
            await tick();
            check.equal(h.windows.size, 2, "stale reply leaves windows alive");

            emitSystemBeforeQuit(h); // session 2
            const coord = h.abrApp.quitCoordinator;
            check.equal(coord.events.filter((e) => e.type === "session-start").length, 2,
                "cancellation opened the way for a brand new session");
            check.equal(coord.session.id, 2, "active session is the new one (id 2)");
            await flush();

            check.ok(a.w.destroyed && b.w.destroyed, "new session commits its own approvals");
            check.equal(h.windows.size, 0, "new session closed both windows");
            check.equal(quitTrace(h).filter((p) => p === false).length, 1, "one final quit from session 2");

            // Another late reply after commit must be ignored safely.
            h.emitIpc(a.w, "quit-prepare-reply", { sessionId: 1, result: "approved", revision: "stale" });
            await tick();
            check.equal(destroysFor(h, a.w.id, b.w.id).length, 2, "stale post-commit reply causes no extra destruction");
            script.restore();
        }

        // 3e. IPC window identity is the sender's real webContents; a forged
        //     window number in the payload is ignored and attributed to the
        //     actual sender window.
        {
            const h = await freshHost();
            const script = scriptDialogs(h, { message: () => 0 });
            const w1 = openDocument(h, { clean: true });
            const w2 = openDocument(h, { clean: true });

            emitSystemBeforeQuit(h);
            const coord = h.abrApp.quitCoordinator;
            const sessionId = coord.session.id;

            // Forge body window ids pointing at the other window / a bogus id,
            // while the real sender is w1's webContents.
            h.emitIpc(w1.w, "quit-prepare-reply", {
                sessionId: sessionId,
                result: "approved",
                revision: "content:first",
                windowId: w2.w.id,
                winId: 999,
                id: 42
            });

            check.equal(coord.session.members.get(w1.w.id).status, "approved",
                "forged reply is attributed to the sender's real window w1");
            check.equal(coord.session.members.get(w2.w.id).status, "pending",
                "the payload windowId (w2) is not trusted for attribution");
            check.ok(!coord.session.members.has(999), "bogus window id creates no member");
            check.equal(h.abrApp.windows[999], undefined, "no registry entry for forged id");

            await flush(); // real clean renderer replies + fence + commit
            check.ok(w1.w.destroyed && w2.w.destroyed, "both real sender windows commit");
            check.equal(destroysFor(h, w1.w.id, w2.w.id).sort(), [w1.w.id, w2.w.id].sort(),
                "destruction follows the real window set");
            check.equal(quitTrace(h).filter((p) => p === false).length, 1, "single final quit");
            script.restore();
        }

        // 3f. macOS: closing the last normal window keeps the application menu;
        //     activate reopens a window. An explicit aggregate quit commits
        //     with exactly one final app.quit and drops later activate opens.
        {
            const hm = createHost({ platform: "darwin" });
            hm.loadIndex(); // real app/index.js wiring (open-file/activate/window-all-closed)
            const script = scriptDialogs(hm, { message: () => 1 }); // discard

            const last = [...hm.windows.values()][0];
            const lastDoc = hm.documentFor(last);
            lastDoc.doc.close(false, true); // normal single-window close of the last window

            check.ok(last.destroyed, "last normal window closed by its local flow");
            check.equal(hm.windows.size, 0, "no windows remain");
            check.ok(hm.trace.some((entry) => entry[0] === "menu"),
                "macOS window-all-closed retains the application menu (showMenu -> attach)");
            check.equal(hm.abrApp.windows[last.id], null, "registry cleared on closed");

            hm.app.emit("activate");
            await tick();
            check.equal(hm.windows.size, 1, "activate reopens a window on macOS");
            const reopened = [...hm.windows.values()][0];
            check.ok(hm.trace.some((entry) => entry[0] === "show" && entry[1] === reopened.id),
                "reopened window is shown");

            script.restore();

            // Explicit whole-app quit on macOS.
            const hq = createHost({ platform: "darwin" });
            hq.loadIndex();
            const qw = [...hq.windows.values()][0];
            const qr = hq.documentFor(qw);
            qr.renderer.load(QP_PATH).install(qr.doc);
            qr.doc.setClean();

            const event = emitSystemBeforeQuit(hq);
            check.ok(event.defaultPrevented, "macOS explicit quit is held for preparation");
            await flush();

            check.ok(qw.destroyed, "approved macOS quit destroys the window");
            check.equal(hq.windows.size, 0, "all macOS windows gone");
            check.equal(quitTrace(hq), [false],
                "exactly one final non-prevented app.quit (no before-quit/window-all-closed recursion)");
            check.equal(hq.quitCalls, 1, "host app.quit invoked exactly once for the final commit");
            check.equal(hq.abrApp.quitCoordinator.events.filter((e) => e.type === "session-start").length, 1,
                "preparation started exactly once");
            check.ok(hq.trace.some((entry) => entry[0] === "menu"),
                "macOS window-all-closed path ran (menu boundary) without triggering another quit");

            // Requests arriving after commit starts are discarded.
            hq.app.emit("activate");
            hq.abrApp.open("/tmp/should-not-open.md");
            await tick();
            check.equal(hq.windows.size, 0, "activate/open during commit do not create windows");
        }
    });

    /* ------------------------------------------------------------------ */
    /* Group 4: ordinary single-window close regression (local operation)  */
    /* ------------------------------------------------------------------ */
    await check.group("single-window-regression", async () => {

        // The window close event still prevents default and routes closeWindow
        // to the renderer (main keeps final control).
        {
            const h = createHost();
            const first = [...h.windows.values()][0];
            const second = h.open();
            first.close();
            check.ok(!first.destroyed, "real AbrWindow close handler prevents immediate close");
            check.ok(h.trace.some((entry) => entry[0] === "send" && entry[1] === first.id && entry[3] === "closeWindow"),
                "close is sent to the renderer as closeWindow");
            second.destroy();
            check.equal(h.abrApp.windows[second.id], null, "closed callback clears registry");
        }

        // Local cancel preserves the window (and keeps the upstream close()
        // watcher release behavior for the single-window path).
        {
            const h = createHost();
            const script = scriptDialogs(h, { message: () => 0 });
            const w = h.open();
            const r = h.documentFor(w);
            r.doc.close(false, true);
            check.ok(!w.destroyed, "single-window cancel preserves the window");
            check.equal(r.state().data, "first", "single-window cancel preserves document");
            check.equal(r.state().watchClosed, 1, "upstream single-window close releases its watcher");
            script.restore();
        }

        // Local discard destroys the window and releases the watcher.
        {
            const h = createHost();
            const script = scriptDialogs(h, { message: () => 1 });
            const w = h.open();
            const r = h.documentFor(w);
            r.doc.close(false, true);
            check.ok(w.destroyed, "single-window discard destroys the window");
            check.equal(r.state().watchClosed, 1, "discard releases watcher");
            script.restore();
        }

        // Local save remains asynchronous: queued write, callback completes the
        // close exactly as in the original flow.
        {
            const h = createHost();
            const script = scriptDialogs(h, { message: () => 2 });
            const w = h.open();
            const r = h.documentFor(w);
            r.doc.close(false, true);
            check.ok(!w.destroyed, "single-window save stays pending until write callback");
            check.equal(h.writes.length, 1, "production save queues one write");
            check.equal(h.writes[0].data, "first", "production getData reaches the write boundary");
            h.writes[0].callback(null);
            check.ok(w.destroyed, "successful local save callback closes the window");
            script.restore();
        }
    });
};
