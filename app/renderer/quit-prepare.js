/*
*   Abricotine - Markdown Editor
*   Copyright (c) 2015 Thomas Brouard
*   Licensed under GNU-GPLv3 <http://www.gnu.org/licenses/gpl.html>
*/

/*
 * Renderer side of the revocable whole-application quit.
 *
 * The main process owns window destruction; this module only drives the
 * document's existing dialogs (close confirmation, Save As, write error) and
 * reports a decision that is scoped to an explicit document revision.
 *
 * Revision rules:
 *   - a clean document is approved for its current revision;
 *   - "Discard" approves exactly the revision captured when the dialog opened;
 *   - "Save" approves only the revision that was actually written: if the
 *     document changes while the write is pending, the window is processed
 *     again for the new revision and the stale approval is never sent;
 *   - Cancel, Save As cancel and write failure report an abort.
 */

var ipc = require("electron").ipcRenderer,
    files = require("../files.js");

var PREPARE_CHANNEL = "quit-prepare";
var PREPARE_REPLY_CHANNEL = "quit-prepare-reply";
var COMMIT_CHECK_CHANNEL = "quit-commit-check";
var COMMIT_REPLY_CHANNEL = "quit-commit-reply";

// Identify the document version a decision applies to. CodeMirror documents
// expose a monotonic change generation; the lifecycle host boundary (and any
// editor without CodeMirror) falls back to the current content.
function revisionOf (doc) {
    try {
        if (doc.cm && doc.cm.doc && typeof doc.cm.doc.changeGeneration === "function") {
            return "cm:" + doc.cm.doc.changeGeneration();
        }
    } catch (err) {
        // fall through to content fingerprint
    }
    var data = typeof doc.getData === "function" ? doc.getData() : "";
    return "content:" + String(data);
}

function reply (doc, channel, payload) {
    // Prefer the document's real IPC client when available, otherwise use the
    // renderer bus captured by this module's electron boundary.
    if (doc.ipcClient && typeof doc.ipcClient.sendQuitChannel === "function") {
        doc.ipcClient.sendQuitChannel(channel, payload);
    } else {
        ipc.send(channel, payload);
    }
}

function prepareReply (doc, payload) {
    reply(doc, PREPARE_REPLY_CHANNEL, payload);
}

function commitReply (doc, payload) {
    reply(doc, COMMIT_REPLY_CHANNEL, payload);
}

function withExtension (path) {
    // Mirror AbrDocument.saveAs extension appending.
    var parsed = require("parse-filepath")(path);
    if (parsed && parsed.basename && parsed.basename.indexOf(".") === -1) {
        return path + ".md";
    }
    return path;
}

// Run one preparation round for the revision currently in the editor.
function runPrepare (doc, sessionId) {
    var revision = revisionOf(doc);

    if (typeof doc.isClean === "function" && doc.isClean()) {
        prepareReply(doc, {
            sessionId: sessionId,
            result: "approved",
            decision: "clean",
            revision: revision
        });
        return;
    }

    var settled = false;

    // Discard: the dialog is modal/synchronous, so `revision` is exactly the
    // version shown to the user when the dialog opened.
    function approveDiscard () {
        if (settled) {
            return;
        }
        settled = true;
        prepareReply(doc, {
            sessionId: sessionId,
            result: "approved",
            decision: "discard",
            revision: revision
        });
    }

    function startSave () {
        if (settled) {
            return;
        }
        settled = true;
        runSaveRound(doc, sessionId, revision);
    }

    // Reuse the existing close confirmation dialog:
    // buttons are [Cancel(0), Discard(1), Save(2)] (see dialogs.askClose).
    var dialogResult = doc.dialogs.askClose(doc.path, startSave, approveDiscard);

    // askClose returns true only for the Cancel choice; the other branches run
    // their callbacks synchronously (or start an asynchronous save round).
    if (dialogResult === true && !settled) {
        settled = true;
        prepareReply(doc, {
            sessionId: sessionId,
            result: "aborted",
            reason: "cancel",
            revision: revision
        });
    }
}

// Revision-aware save round. The write boundary is the production files module
// (the test host replaces its writeFile with manually drivable queued writes).
function runSaveRound (doc, sessionId, savedRevision) {
    var path = doc.path;

    if (!path) {
        var chosen = doc.dialogs.askSavePath(null, "");
        if (!chosen) {
            prepareReply(doc, {
                sessionId: sessionId,
                result: "aborted",
                reason: "save-as-cancelled",
                revision: savedRevision
            });
            return;
        }
        path = withExtension(chosen);
    }

    if (typeof doc.pauseWatcher === "function") {
        doc.pauseWatcher();
    }

    var data = typeof doc.getData === "function" ? doc.getData() : "";
    var writeRevision = revisionOf(doc);

    files.writeFile(data, path, function (err) {
        if (err) {
            // Surface the existing permission/error dialog boundary (the host
            // records it as a write-error trace), then end the whole session.
            if (doc.dialogs && typeof doc.dialogs.fileAccessDenied === "function") {
                try {
                    doc.dialogs.fileAccessDenied(path, function () {
                        // Aggregate quit does not retry into Save As: a write
                        // failure already terminates the session.
                    });
                } catch (dialogErr) {
                    // Dialog boundary failure must not hang the session.
                }
            }
            if (typeof doc.startWatcher === "function") {
                doc.startWatcher();
            }
            prepareReply(doc, {
                sessionId: sessionId,
                result: "aborted",
                reason: "write-failed",
                revision: writeRevision
            });
            return;
        }

        // The write succeeded for `writeRevision`. If the editor moved to a new
        // revision while the write was pending, the written version is stale:
        // re-process the current version instead of approving the old one.
        var currentRevision = revisionOf(doc);
        if (currentRevision !== writeRevision) {
            if (typeof doc.startWatcher === "function") {
                doc.startWatcher();
            }
            runPrepare(doc, sessionId);
            return;
        }

        // Bookkeeping identical to AbrDocument.save on success.
        if (typeof doc.setClean === "function") {
            doc.setClean();
        }
        if (typeof doc.setPath === "function") {
            doc.setPath(path);
        } else {
            doc.path = path;
        }
        if (doc.ipcClient && typeof doc.ipcClient.trigger === "function") {
            doc.ipcClient.trigger("setWinPath", path);
        }
        if (typeof doc.updateWindowTitle === "function") {
            doc.updateWindowTitle();
        }
        if (typeof doc.startWatcher === "function") {
            doc.startWatcher();
        }

        prepareReply(doc, {
            sessionId: sessionId,
            result: "approved",
            decision: "save",
            revision: writeRevision
        });
    });
}

// Final revision fence before the main process destroys windows. A matching
// revision releases the document watcher (the only commit-time release); a
// mismatch invalidates the old approval and restarts preparation.
function handleCommitCheck (doc, event, message) {
    message = message || {};
    var current = revisionOf(doc);
    if (message.revision !== current) {
        commitReply(doc, {
            sessionId: message.sessionId,
            result: "changed",
            revision: current
        });
        runPrepare(doc, message.sessionId);
        return;
    }
    if (typeof doc.stopWatcher === "function") {
        doc.stopWatcher();
    } else if (doc.watcher && typeof doc.watcher.close === "function") {
        doc.watcher.close();
    }
    commitReply(doc, {
        sessionId: message.sessionId,
        result: "ready",
        revision: current
    });
}

function install (doc) {
    if (!doc || doc.__quitPrepareInstalled) {
        return;
    }
    doc.__quitPrepareInstalled = true;
    ipc.on(PREPARE_CHANNEL, function (event, message) {
        try {
            runPrepare(doc, message && message.sessionId);
        } catch (err) {
            prepareReply(doc, {
                sessionId: message && message.sessionId,
                result: "aborted",
                reason: "renderer-error:" + (err && err.message ? err.message : String(err)),
                revision: revisionOf(doc)
            });
        }
    });
    ipc.on(COMMIT_CHECK_CHANNEL, function (event, message) {
        try {
            handleCommitCheck(doc, event, message);
        } catch (err) {
            commitReply(doc, {
                sessionId: message && message.sessionId,
                result: "changed",
                revision: revisionOf(doc)
            });
        }
    });
    return module.exports;
}

module.exports = {
    install: install,
    runPrepare: runPrepare,
    revisionOf: revisionOf,
    channels: {
        prepare: PREPARE_CHANNEL,
        prepareReply: PREPARE_REPLY_CHANNEL,
        commitCheck: COMMIT_CHECK_CHANNEL,
        commitReply: COMMIT_REPLY_CHANNEL
    }
};
