'use strict';
const fs=require('node:fs'),path=require('node:path'),http=require('node:http');
const root=path.resolve(__dirname,'..');
function bundle(){
 let code='const modules=Object.create(null),cache=Object.create(null);\n';
 function walk(dir){for(const name of fs.readdirSync(dir)){const p=path.join(dir,name);if(fs.statSync(p).isDirectory())walk(p);else if(p.endsWith('.js')){const id=path.relative(root,p).split(path.sep).join('/');code+='modules['+JSON.stringify(id)+']=function(require,module,exports,__filename){\n'+fs.readFileSync(p,'utf8')+'\n};\n';}}}
 walk(path.join(root,'src'));
 code+=`function load(id,from=''){if(id.startsWith('ace/'))id='src/'+id.slice(4);else if(id.startsWith('.')){const a=from.split('/');a.pop();for(const p of id.split('/')){if(p==='..')a.pop();else if(p!=='.')a.push(p);}id=a.join('/');}if(!id.endsWith('.js'))id+='.js';if(cache[id])return cache[id].exports;if(!modules[id])throw Error('module '+id);const m=cache[id]={exports:{}};const req=x=>load(x,id);req.resolve=x=>x;modules[id](req,m,m.exports,id);return m.exports;}window.ace=load('src/ace');window.ace.config.setLoader(function(moduleName,cb){try{var id=moduleName;if(id.startsWith('ace/'))id='src/'+id.slice(4);if(!id.endsWith('.js'))id+='.js';cb(null,load(id));}catch(e){cb(e);}});window.acePrompt=load('src/ext/prompt');`;
 return code;
}
const server=http.createServer((req,res)=>{
 try{if(req.url==='/bundle.js'){res.setHeader('Content-Type','text/javascript');res.end(bundle());return;}
 const pathname=decodeURIComponent(new URL(req.url,'http://localhost').pathname);
 const p=path.resolve(root,'.'+(pathname==='/'?'/demo/index.html':pathname));
 if(!p.startsWith(root+path.sep))throw Error('outside root');
 res.setHeader('Content-Type',p.endsWith('.html')?'text/html; charset=utf-8':p.endsWith('.js')?'text/javascript':'text/plain');res.end(fs.readFileSync(p));
 }catch(e){res.statusCode=404;res.end(e.message);}
});
server.listen(Number(process.env.PORT||8080),'127.0.0.1',()=>console.log('editor http://127.0.0.1:'+server.address().port));
