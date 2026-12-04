/*
*   Abricotine - Markdown Editor
*   Copyright (c) 2015 Thomas Brouard
*   Licensed under GNU-GPLv3 <http://www.gnu.org/licenses/gpl.html>
*/

var electron = require("electron"),
    app = electron.app,
    creator = require.main.require("./creator.js"),
    dialog = electron.dialog,
    session = electron.session,
    appInstance = require("./app-instance.js");

// Remote module
require('@electron/remote/main').initialize();

var abrApp = null,
    osxOpenFilePaths = [];

// Check app is single instance
app.requestSingleInstanceLock() || app.quit();
app.on("second-instance", (event, argv, cwd) => {
    process.chdir(cwd);
    var instance = appInstance.get() || abrApp;
    if (instance == null) {
        console.error("Error when trying to reach primary Abricotine instance");
        app.quit();
        return false;
    }
    instance.run(argv);
    return true;
});

// OSX open-file
app.on("open-file", function(event, path) {
    event.preventDefault();
    var instance = appInstance.get() || abrApp;
    if (instance) {
        instance.open(path);
    } else {
        osxOpenFilePaths.push(path);
    }
});

// OSX dock / app activation: reopen a window when the last normal window was
// closed. AbrApplication.open drops the request while an approved quit is
// committing, so an activation racing the final exit never resurrects windows.
app.on("activate", function () {
    var instance = appInstance.get() || abrApp;
    if (instance) {
        instance.open();
    }
});

// Quit app when all windows are closed
app.on("window-all-closed", function() {
    var instance = appInstance.get() || abrApp;
    // The coordinated quit session destroys windows itself and issues the
    // final app.quit; do not restart preparation or quit a second time here.
    if (instance && instance.quitCoordinator && instance.quitCoordinator.isCommitting()) {
        return;
    }
    if (process.platform != "darwin") {
        app.releaseSingleInstanceLock();
        app.quit();
    } else {
        if (instance) {
            instance.showMenu();
        }
    }
});

app.on("will-quit", function() {
    abrApp.emptyTmpHTML();
});

app.on("ready", function () {
    // Install confirmation
    if (process.argv.indexOf("--squirrel-firstrun") !== -1) {
        var userChoice = dialog.showMessageBoxSync({
            title: "Abricotine setup",
            message: "Abricotine has been successfully installed.",
            type: "info",
            buttons: ["Exit", "Run Abricotine"],
            defaultId: 1
        });
        if (userChoice === 0) {
            app.exit(0);
        }
    }

    // Forbid unexpected Content-Types in received headers in default session (= editor) to protect against stegosploit (#254). Content types which don't start with "image/" will be deleted from header.
    var filter = {
        // Allow devtool:// protocol
        urls: ["http://*/*", "https://*/*", "ws://*/*", "wss://*/*", "ftp://*/*"]
    }
    session.defaultSession.webRequest.onHeadersReceived(filter, (details, callback) => {
        var responseHeaders = details.responseHeaders;
        var key = Object.keys(responseHeaders).find(k => k.toLowerCase() === "content-type");
        var contentType = responseHeaders[key] || [];

        var newContentType = contentType.filter(function (type) {
            return /^image\//.test(type);
        });

        responseHeaders[key] = newContentType;
        callback({ cancel: false, responseHeaders: responseHeaders });
    });

    // Load AbrApplication once app is ready
    var AbrApplication = require.main.require("./abr-application.js");

    // Reset config when --reset argument is used, otherwise ensure the config files exist
    var creatorFunc = process.argv.indexOf("--reset") !== -1 ? creator.reset : creator.create;
    creatorFunc()
        .then(creator.check)
        .then(function () {
            abrApp = new AbrApplication(osxOpenFilePaths);
        });
});
