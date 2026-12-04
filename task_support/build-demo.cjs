'use strict';
const fs=require('node:fs');const path=require('node:path');
const files=[];function scan(dir){for(const f of fs.readdirSync(dir)){const p=path.join(dir,f);if(fs.statSync(p).isDirectory())scan(p);else if(p.endsWith('.js'))files.push(p)}}scan('lib');
const modules=files.map(p=>JSON.stringify(p.replaceAll('\\','/'))+':function(require,module,exports){\n'+fs.readFileSync(p,'utf8')+'\n}');
const loader=`(function(){const modules={${modules.join(',\n')}};const cache={};function load(id){if(id==='react')return window.React;if(cache[id])return cache[id].exports;let m=cache[id]={exports:{}};let base=id.split('/').slice(0,-1);modules[id](function(name){if(name==='react')return window.React;let parts=base.concat(name.split('/')),out=[];for(let p of parts){if(p==='..')out.pop();else if(p!=='.')out.push(p)}let key=out.join('/');if(!key.endsWith('.js'))key+='.js';return load(key)},m,m.exports);return m.exports}window.StyleWorkbench=load('lib/index.js')})();`;
fs.writeFileSync('examples/editor.js',loader);console.log('DEMO_BUILD_OK modules='+files.length);
