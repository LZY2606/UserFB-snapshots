/*
*   Abricotine - Markdown Editor
*   Copyright (c) 2015 Thomas Brouard
*   Licensed under GNU-GPLv3 <http://www.gnu.org/licenses/gpl.html>
*/

// Single stable reference to the live AbrApplication instance.
// index.js wires the OS-level events (open-file / activate / window-all-closed)
// before/around the AbrApplication construction, and the lifecycle test host
// constructs AbrApplication directly, so event handlers must not rely on a
// module-local variable that only the "ready" callback assigns.
var current = null;

module.exports = {
    set: function (abrApp) {
        current = abrApp;
        return abrApp;
    },

    get: function () {
        return current;
    }
};
