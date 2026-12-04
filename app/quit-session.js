/*
*   Abricotine - Markdown Editor
*   Copyright (c) 2015 Thomas Brouard
*   Licensed under GNU-GPLv3 <http://www.gnu.org/licenses/gpl.html>
*/

/*
 * Whole-application quit coordination.
 *
 * A quit is a single, revocable aggregate close:
 *   1. Every live document renderer is asked to prepare its current version
 *      (clean check, existing close confirmation dialog, save / Save As).
 *   2. Any cancel / Save-As cancel / write failure aborts the whole session;
 *      windows and watchers stay untouched and a later quit starts a new
 *      session.
 *   3. When every member's current revision is approved and verified, the
 *      session becomes irreversible: the main process destroys the windows
 *      itself and calls app.quit() exactly once as the final quit.
 *
 * Window identity is always derived from the IPC sender's real webContents;
 * window numbers carried inside message bodies are never trusted.
 */

var electron = require("electron"),
    app = electron.app,
    BrowserWindow = electron.BrowserWindow,
    ipcMain = electron.ipcMain;

var PREPARE_CHANNEL = "quit-prepare";
var PREPARE_REPLY_CHANNEL = "quit-prepare-reply";
var COMMIT_CHECK_CHANNEL = "quit-commit-check";
var COMMIT_REPLY_CHANNEL = "quit-commit-reply";

var sessionSeq = 0;
var coordinatorSeq = 0;

function QuitCoordinator (abrApp) {
    this.abrApp = abrApp;
    this.id = ++coordinatorSeq;
    // The active preparation session, or null once it has aborted / committed.
    this.session = null;
    this.events = [];
    this.installed = false;
    this.install();
}

QuitCoordinator.prototype = {

    record: function (type, data) {
        var event = { type: type, seq: this.events.length + 1 };
        if (data) {
            Object.keys(data).forEach(function (key) {
                event[key] = data[key];
            });
        }
        this.events.push(event);
        return event;
    },

    install: function () {
        if (this.installed) {
            return;
        }
        this.installed = true;
        var that = this;

        // Single choke point for menu quit (commands-main -> app.quit),
        // renderer quit command (remote.app.quit) and system before-quit.
        app.on("before-quit", function (event) {
            var session = that.session;
            if (session && session.status === "committing") {
                // The approved aggregate quit already owns the final app.quit:
                // let this event proceed instead of restarting preparation.
                return;
            }
            if (event && typeof event.preventDefault === "function") {
                // Hold the native quit until the aggregate preparation settles.
                event.preventDefault();
            }
            that.requestQuit("before-quit");
        });

        ipcMain.on(PREPARE_REPLY_CHANNEL, function (event, payload) {
            that.handlePrepareReply(event, payload || {});
        });

        ipcMain.on(COMMIT_REPLY_CHANNEL, function (event, payload) {
            that.handleCommitReply(event, payload || {});
        });
    },

    // True only while the irreversible commit has started. Open/activate
    // requests arriving then must be dropped.
    isCommitting: function () {
        return !!(this.session && this.session.status === "committing");
    },

    // Entry point for every quit trigger. Repeated triggers while a session is
    // preparing reuse that session and never re-run the dialogs.
    requestQuit: function (source) {
        var current = this.session;
        if (current) {
            return current;
        }
        var session = new QuitSession(this, ++sessionSeq, source || "unknown");
        this.session = session;
        session.start();
        return session;
    },

    // Called by AbrWindow once the BrowserWindow / AbrWindow registration exists.
    onWindowAdded: function (abrWin) {
        var session = this.session;
        if (!session || session.status !== "preparing") {
            return;
        }
        session.addWindow(abrWin);
    },

    // Called by AbrWindow from its real "closed" handler.
    onWindowClosed: function (abrWin) {
        var session = this.session;
        if (!session) {
            return;
        }
        session.removeWindow(abrWin && abrWin.id);
    },

    // Map an IPC event sender to the real AbrWindow through the OS window map.
    windowForSender: function (sender) {
        var browserWin = null;
        try {
            browserWin = BrowserWindow.fromWebContents(sender);
        } catch (err) {
            browserWin = null;
        }
        if (!browserWin) {
            return null;
        }
        var abrWin = this.abrApp.windows ? this.abrApp.windows[browserWin.id] : null;
        return abrWin && abrWin.browserWindow === browserWin ? abrWin : null;
    },

    handlePrepareReply: function (event, payload) {
        var session = this.session;
        if (!session || session.status !== "preparing") {
            // Late reply from an aborted session or a previous session: ignore.
            this.record("stale-reply", { channel: PREPARE_REPLY_CHANNEL, sessionId: payload.sessionId });
            return;
        }
        if (typeof payload.sessionId !== "undefined" && payload.sessionId !== session.id) {
            this.record("foreign-session-reply", { sessionId: payload.sessionId, activeId: session.id });
            return;
        }
        var abrWin = this.windowForSender(event.sender);
        if (!abrWin) {
            this.record("reply-without-window", { sessionId: session.id });
            return;
        }
        var member = session.members.get(abrWin.id);
        if (!member) {
            // A reply from a window that joined outside the tracked set: adopt it
            // only if it is still a live registered window.
            session.addWindow(abrWin, true);
            member = session.members.get(abrWin.id);
        }
        var result = payload.result || payload.status;
        if (result === "aborted" || result === "cancelled" || result === "failed") {
            session.abort(payload.reason || result, member);
            return;
        }
        if (result === "approved") {
            member.status = "approved";
            member.revision = typeof payload.revision !== "undefined" ? payload.revision : null;
            member.decision = payload.decision || null;
            member.reply = payload;
            this.record("member-approved", { sessionId: session.id, windowId: member.id, revision: member.revision, decision: member.decision });
            session.kick();
        }
    },

    handleCommitReply: function (event, payload) {
        var session = this.session;
        if (!session || session.status !== "preparing") {
            return;
        }
        if (typeof payload.sessionId !== "undefined" && payload.sessionId !== session.id) {
            return;
        }
        var abrWin = this.windowForSender(event.sender);
        if (!abrWin) {
            return;
        }
        var member = session.members.get(abrWin.id);
        if (!member) {
            return;
        }
        var result = payload.result || payload.status;
        if (result === "changed") {
            // The document version moved after the approval: the old approval is
            // void and the renderer has started a fresh preparation round.
            member.status = "pending";
            member.revision = typeof payload.revision !== "undefined" ? payload.revision : null;
            this.record("revision-changed", { sessionId: session.id, windowId: member.id, revision: member.revision });
            return;
        }
        if (result === "ready" || result === "approved") {
            member.status = "ready";
            if (typeof payload.revision !== "undefined") {
                member.revision = payload.revision;
            }
            this.record("member-commit-ready", { sessionId: session.id, windowId: member.id });
            session.kick();
        }
    }
};

function QuitSession (coordinator, id, source) {
    this.coordinator = coordinator;
    this.abrApp = coordinator.abrApp;
    this.id = id;
    this.source = source;
    // preparing -> (fencing stays within preparing) -> committing | aborted
    this.status = "preparing";
    // Map<windowId, member>
    this.members = new Map();
}

QuitSession.prototype = {

    start: function () {
        var that = this;
        this.coordinator.record("session-start", { id: this.id, source: this.source });
        this.liveWindows().forEach(function (abrWin) {
            that.addWindow(abrWin);
        });
        this.kick();
    },

    // Coalesce state-machine advancement onto one tick. The lifecycle host
    // dispatches IPC replies synchronously inside webContents.send, so a reply
    // handler must not re-enter the fence/commit transitions inline.
    kick: function () {
        if (this.kickScheduled || this.status !== "preparing") {
            return;
        }
        this.kickScheduled = true;
        var that = this;
        setImmediate(function () {
            that.kickScheduled = false;
            that.proceed();
        });
    },

    // Current alive AbrWindow set (registry entries are null after "closed").
    liveWindows: function () {
        var out = [];
        var windows = this.abrApp.windows || [];
        for (var i = 0; i < windows.length; i++) {
            var abrWin = windows[i];
            if (abrWin && abrWin.browserWindow && !abrWin.browserWindow.isDestroyed()) {
                out.push(abrWin);
            }
        }
        return out;
    },

    addWindow: function (abrWin, silent) {
        if (!abrWin || !abrWin.browserWindow) {
            return null;
        }
        var id = abrWin.id;
        var existing = this.members.get(id);
        if (existing) {
            return existing;
        }
        var member = {
            id: id,
            abrWin: abrWin,
            webContents: abrWin.browserWindow.webContents,
            status: "pending", // pending | approved | fencing | ready
            revision: null,
            decision: null
        };
        this.members.set(id, member);
        if (!silent) {
            this.coordinator.record("member-added", { sessionId: this.id, windowId: id });
        }
        this.schedulePrepare(member);
        return member;
    },

    removeWindow: function (id) {
        var member = this.members.get(id);
        if (!member) {
            return;
        }
        this.members.delete(id);
        this.coordinator.record("member-removed", { sessionId: this.id, windowId: id, hadStatus: member.status });
        // A window that closed naturally no longer needs an approval.
        if (this.status === "preparing") {
            this.kick();
        }
    },

    // Defer the IPC dispatch one tick so a window created mid-session has its
    // renderer bus/listeners ready (mirrors asynchronous renderer IPC).
    schedulePrepare: function (member) {
        var that = this;
        setImmediate(function () {
            if (that.status !== "preparing") {
                return;
            }
            var current = that.members.get(member.id);
            if (!current || current.status === "ready") {
                return;
            }
            that.send(member.webContents, PREPARE_CHANNEL, { sessionId: that.id });
            that.coordinator.record("prepare-sent", { sessionId: that.id, windowId: member.id });
        });
    },

    send: function (webContents, channel, payload) {
        if (webContents && typeof webContents.send === "function" && !webContents.isDestroyed()) {
            webContents.send(channel, payload);
        }
    },

    // Reconcile the tracked set with the real live windows, then advance the
    // state machine: ask for revision fences once all approvals are in, and
    // commit once every member is ready.
    proceed: function () {
        if (this.status !== "preparing") {
            return;
        }
        var that = this;

        // Drop members whose window was destroyed outside the session.
        this.members.forEach(function (member) {
            if (member.abrWin.browserWindow && member.abrWin.browserWindow.isDestroyed()) {
                that.members.delete(member.id);
                that.coordinator.record("member-gone", { sessionId: that.id, windowId: member.id });
            }
        });

        var hasPending = false;
        var approved = [];
        var readyCount = 0;
        this.members.forEach(function (member) {
            if (member.status === "pending") {
                hasPending = true;
            } else if (member.status === "approved") {
                approved.push(member);
            } else if (member.status === "ready") {
                readyCount++;
            }
        });

        if (hasPending) {
            return;
        }

        if (approved.length > 0) {
            // All current members approved for their reported revision: run the
            // commit revision fence (also releases each document watcher).
            approved.forEach(function (member) {
                member.status = "fencing";
                that.send(member.webContents, COMMIT_CHECK_CHANNEL, {
                    sessionId: that.id,
                    revision: member.revision
                });
                that.coordinator.record("commit-check-sent", { sessionId: that.id, windowId: member.id, revision: member.revision });
            });
            return;
        }

        if (this.members.size === 0 || readyCount === this.members.size) {
            this.commit();
        }
    },

    abort: function (reason, member) {
        if (this.status !== "preparing") {
            return;
        }
        this.status = "aborted";
        this.abortReason = reason || "cancel";
        if (member) {
            member.status = "aborted";
        }
        this.coordinator.record("session-aborted", { id: this.id, reason: this.abortReason, windowId: member ? member.id : null });
        // Release the active session: the next quit starts a brand new session
        // and stale replies from this one are rejected by session id.
        if (this.coordinator.session === this) {
            this.coordinator.session = null;
        }
    },

    // Irreversible commit: main process destroys every live window itself,
    // then issues the single final app.quit.
    commit: function () {
        if (this.status === "committing") {
            return;
        }
        this.status = "committing";
        this.coordinator.record("session-commit", { id: this.id });

        var windows = this.liveWindows();
        var that = this;
        windows.forEach(function (abrWin) {
            var win = abrWin.browserWindow;
            if (win && !win.isDestroyed()) {
                that.coordinator.record("destroy-window", { sessionId: that.id, windowId: abrWin.id });
                // Main keeps final control: renderer never destroys itself in
                // the preparation flow. The real "closed" handler clears the
                // registry and notifies the coordinator.
                win.destroy();
            }
        });

        // One final, non-prevented quit. The before-quit listener sees the
        // committing status and does not restart preparation; index.js's
        // window-all-closed handler also defers while committing.
        this.coordinator.record("final-app-quit", { id: this.id });
        app.quit();
    }
};

module.exports = QuitCoordinator;
