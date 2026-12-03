"use strict";

// This source export inlines most extension styles as JS strings, but
// src/ext/menu_tools/overlay_page.js still requires the build-time CSS module
// "./settings_menu.css". Provide the module as a JS string so both the Node
// test harness and the dependency-free browser bundle can load the prompt
// extension without a build step. The overlay itself is styled inline.
module.exports = [
    ".ace_prompt_container { position: relative; z-index: 100000; }",
    ".ace_settings_menu { font-family: inherit; font-size: 13px; }"
].join("\n");
