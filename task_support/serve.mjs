import {createServer} from 'node:http';
import {readFile} from 'node:fs/promises';
import {resolve,extname} from 'node:path';
const root=resolve('.');
const server=createServer(async(req,res)=>{try{const p=resolve(root,'.'+decodeURIComponent(new URL(req.url,'http://localhost').pathname));if(!p.startsWith(root+'/')&&p!==root)throw Error('path');const file=p===root?resolve(root,'index.html'):p;res.setHeader('Content-Type',({'.js':'text/javascript','.mjs':'text/javascript','.html':'text/html'})[extname(file)]||'text/plain');res.end(await readFile(file));}catch{res.statusCode=404;res.end('Not found');}});
server.listen(4173,'127.0.0.1',()=>console.log('http://127.0.0.1:4173'));
