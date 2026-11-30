'use strict';
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
module.exports = function load() {
  const context = vm.createContext({console, Uint8Array, Uint8ClampedArray, Uint32Array, Int32Array, Int16Array, ArrayBuffer, Math, Date});
  context.JSMpeg = {Decoder: {}, Now: () => 0, Fill: (array, value) => array.fill(value)};
  for (const file of ['buffer.js','decoder.js','mpeg1.js']) {
    vm.runInContext(fs.readFileSync(path.join(__dirname,'../src',file),'utf8'),context,{filename:file});
  }
  return context.JSMpeg;
};
