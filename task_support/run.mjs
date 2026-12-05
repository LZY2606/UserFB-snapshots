import http from 'node:http';
import {readFile, mkdtemp, rm, stat} from 'node:fs/promises';
import {spawn} from 'node:child_process';
import {tmpdir} from 'node:os';
import path from 'node:path';
const mode=process.argv[2];
if (!['baseline','target'].includes(mode)) throw Error('Use baseline or target');
const contract=JSON.parse(await readFile(new URL('./contract.json',import.meta.url)));
const root=process.cwd();
const profile=await mkdtemp(path.join(tmpdir(),'runtime-style-'));
let browser, ws, server, stderr='';
const page=`<!doctype html><meta charset="utf-8"><body><main id="example"></main><script type="module">
let assertions=0;
const check={
 equal(a,b,label='equal'){assertions++;if(!Object.is(a,b))throw Error(label+': '+String(a)+' != '+String(b));},
 ok(value,label='ok'){assertions++;if(!value)throw Error(label);},
 deepEqual(a,b,label='deepEqual'){assertions++;if(JSON.stringify(a)!==JSON.stringify(b))throw Error(label+': '+JSON.stringify(a)+' != '+JSON.stringify(b));}
};
window.__taskResult=(async()=>{try{
 const tests=await import(${JSON.stringify(mode==='baseline'?'/task_support/baseline.js':'/'+contract.test)});
 if(typeof tests.run!=='function')throw Error('Test module must export run(check)');
 await tests.run(check);
 if(!assertions)throw Error('No assertions executed');
 if(${mode==='target'}){
   const example=await import(${JSON.stringify('/'+contract.example)});
   if(typeof example.mount!=='function')throw Error('Example must export mount(container)');
   const container=document.querySelector('#example');
   const cleanup=await example.mount(container);
   if(typeof cleanup!=='function'||!container.children.length)throw Error('Example must mount UI and return cleanup');
   await new Promise(resolve=>requestAnimationFrame(()=>requestAnimationFrame(resolve)));
   await cleanup();
 }
 return {ok:true,mode:${JSON.stringify(mode)},assertions};
}catch(e){return {ok:false,mode:${JSON.stringify(mode)},assertions,error:e.stack};}})();
</script>`;
try{
 server=http.createServer(async(req,res)=>{
  try{
   const url=new URL(req.url,'http://localhost');
   if(url.pathname==='/__task'){res.setHeader('Content-Type','text/html');res.end(page);return;}
   let file=path.resolve(root,'.'+decodeURIComponent(url.pathname));
   if(!file.startsWith(root+path.sep)){res.writeHead(403).end();return;}
   try{await stat(file);}catch{if(!path.extname(file))file+='.js';else throw Error('missing');}
   const data=await readFile(file);
   res.setHeader('Content-Type',file.endsWith('.css')?'text/css':file.endsWith('.html')?'text/html':'text/javascript');
   res.end(data);
  }catch{res.writeHead(404).end();}
 });
 await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
 const chrome=process.env.CHROME_BIN||(process.platform==='darwin'?'/Applications/Google Chrome.app/Contents/MacOS/Google Chrome':'chromium');
 browser=spawn(chrome,['--headless=new','--no-sandbox','--disable-dev-shm-usage','--disable-background-networking','--no-first-run','--no-default-browser-check','--remote-debugging-port=0','--user-data-dir='+profile,'about:blank'],{stdio:['ignore','ignore','pipe']});
 const endpoint=await new Promise((resolve,reject)=>{
  const timer=setTimeout(()=>reject(Error('Chrome startup timeout: '+stderr.slice(-2000))),15000);
  browser.once('error',e=>{clearTimeout(timer);reject(e);});
  browser.once('exit',code=>{clearTimeout(timer);reject(Error('Chrome exited '+code+': '+stderr.slice(-2000)));});
  browser.stderr.on('data',data=>{stderr+=data;const m=stderr.match(/DevTools listening on (ws:\/\/\S+)/);if(m){clearTimeout(timer);resolve(m[1]);}});
 });
 ws=new WebSocket(endpoint);
 await new Promise((resolve,reject)=>{ws.addEventListener('open',resolve,{once:true});ws.addEventListener('error',reject,{once:true});});
 let nextId=0;const pending=new Map();
 ws.addEventListener('message',event=>{const m=JSON.parse(event.data);if(m.id){const p=pending.get(m.id);if(p){pending.delete(m.id);clearTimeout(p.timer);m.error?p.reject(Error(JSON.stringify(m.error))):p.resolve(m.result);}}});
 const send=(method,params={},sessionId)=>new Promise((resolve,reject)=>{const id=++nextId;const timer=setTimeout(()=>{pending.delete(id);reject(Error('CDP timeout '+method));},20000);pending.set(id,{resolve,reject,timer});ws.send(JSON.stringify({id,method,params,...(sessionId?{sessionId}:{})}));});
 const {targetId}=await send('Target.createTarget',{url:`http://127.0.0.1:${server.address().port}/__task`});
 const {sessionId}=await send('Target.attachToTarget',{targetId,flatten:true});
 let result;
 for(let attempt=0;attempt<150;attempt++){
  const evaluation=await send('Runtime.evaluate',{expression:'window.__taskResult',awaitPromise:true,returnByValue:true},sessionId);
  if(evaluation.exceptionDetails)throw Error(JSON.stringify(evaluation.exceptionDetails));
  if(evaluation.result.value){result=evaluation.result.value;break;}
  await new Promise(resolve=>setTimeout(resolve,100));
 }
 if(!result)throw Error('Browser module did not settle');
 console.log(JSON.stringify(result,null,2));
 if(!result.ok)process.exitCode=1;
 await send('Browser.close').catch(()=>{});
}catch(e){console.error(e.stack);process.exitCode=1;}
finally{
 ws?.close();browser?.kill('SIGTERM');
 if(browser&&browser.exitCode===null)await new Promise(resolve=>{const timer=setTimeout(()=>{browser.kill('SIGKILL');resolve();},3000);browser.once('exit',()=>{clearTimeout(timer);resolve();});});
 if(server)await new Promise(resolve=>server.close(resolve));
 await rm(profile,{recursive:true,force:true,maxRetries:5,retryDelay:100});
}
