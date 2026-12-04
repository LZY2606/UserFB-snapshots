'use strict';
const fs=require('node:fs'),path=require('node:path'),http=require('node:http');
const {stripTypeScriptTypes}=require('node:module');
const root=path.resolve(__dirname,'..');
http.createServer((req,res)=>{
 try{
  const pathname=decodeURIComponent(new URL(req.url,'http://localhost').pathname);
  let p=path.resolve(root,'.'+(pathname==='/'?'/demo/linear.html':pathname));
  if(!p.startsWith(root+path.sep))throw Error('outside root');
  if(p.includes(path.sep+'src'+path.sep)&&p.endsWith('.js'))p=p.slice(0,-3)+'.ts';
  if(p.endsWith('.ts')){
   const source=stripTypeScriptTypes(fs.readFileSync(p,'utf8'),{mode:'strip'}).replace(/(from\s+["'])(\.[^"']+)(["'])/g,(_,a,b,c)=>a+b+(b.endsWith('.js')?'':'.js')+c);
   res.setHeader('Content-Type','text/javascript');res.end(source);return;
  }
  res.setHeader('Content-Type',p.endsWith('.html')?'text/html; charset=utf-8':p.endsWith('.css')?'text/css':'text/plain');res.end(fs.readFileSync(p));
 }catch(e){res.statusCode=404;res.end(e.message);}
}).listen(Number(process.env.PORT||8080),'127.0.0.1',function(){console.log('wizard http://127.0.0.1:'+this.address().port);});
