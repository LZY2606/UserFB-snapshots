'use strict';
const vm = require('node:vm');
const {bundle} = require('./build.cjs');
const {createDOM} = require('./dom.cjs');
exports.load = function () {
 const env=createDOM();
 const context = vm.createContext({...env,console,setTimeout,clearTimeout});
 vm.runInContext(bundle(),context,{filename:'dockspawn.js'});
 return {...env,dockspawn:context.dockspawn};
};
