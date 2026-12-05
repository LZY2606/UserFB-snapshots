/*
 Input Mask plugin extensions
 http://github.com/RobinHerbots/inputmask
 Copyright (c) Robin Herbots
 Licensed under the MIT license
 */
import { aliases } from "../core/inputmask.js";
import $ from "../dependencyLibs/inputmask.dependencyLib.js";

import { definitions, registerDefinitions } from "./definitions.js";

export { mac, registerMac };

function mac(options) {
  return $.extend(
    true,
    {
      mask: "##:##:##:##:##:##"
    },
    definitions,
    options
  );
}

function registerMac() {
  registerDefinitions();
  $.extend(true, aliases, {
    mac: mac()
  });
}
