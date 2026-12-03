// Small CommonJS loader for the shipped UI; tests supply their own DOM/CSSOM.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const React=require('../vendor/react/react.js');
exports.load=function(entry='lib/index.js'){
 const root=path.resolve(__dirname,'..'),cache=new Map();
 function load(file){if(file==='react')return React;let p=path.resolve(root,file);if(!path.extname(p))p+='.js';if(cache.has(p))return cache.get(p).exports;let m={exports:{}};cache.set(p,m);const req=name=>name==='react'?React:load(path.relative(root,path.resolve(path.dirname(p),name)));new vm.Script('(function(require,module,exports){'+fs.readFileSync(p,'utf8')+'\n})',{filename:p}).runInThisContext()(req,m,m.exports);return m.exports}
 return load(entry);
};
