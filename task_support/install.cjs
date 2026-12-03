const fs=require('node:fs'),path=require('node:path'),cp=require('node:child_process');
const root=path.resolve(__dirname,'..'), dest=path.join(root,'.task-build/dom-runtime');
fs.mkdirSync(dest,{recursive:true});
cp.execFileSync('tar',['-xzf',path.join(__dirname,'dom-runtime.tgz'),'-C',dest]);
const {JSDOM}=require(path.join(dest,'node_modules/jsdom'));const dom=new JSDOM('<p>ready</p>');
if(dom.window.document.querySelector('p').textContent!=='ready')throw Error('DOM runtime unavailable');dom.window.close();
console.log('DOM_RUNTIME_READY jsdom=26.1.0');
