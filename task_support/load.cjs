'use strict';
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
module.exports = function load(extra = {}) {
  const context = vm.createContext({ console, performance, setTimeout, clearTimeout, setInterval, clearInterval, ...extra });
  for (const file of ['src/litegraph.js', 'src/nodes/base.js']) {
    vm.runInContext(fs.readFileSync(path.join(__dirname, '..', file), 'utf8'), context, { filename: file });
  }
  context.parseJSON = vm.runInContext("JSON.parse", context);
  return context;
};
