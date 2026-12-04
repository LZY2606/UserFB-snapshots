import {createServer} from 'node:http';
import {readFile, mkdtemp, rm} from 'node:fs/promises';
import {resolve, extname} from 'node:path';
import {tmpdir} from 'node:os';
import {spawn} from 'node:child_process';
const root=process.cwd(), test=process.argv[2];
if(!test) throw new Error('Provide browser test module');
const html=`<!doctype html><link rel="stylesheet" href="/src/css/winbox.css"><main id="backstore"></main><script type="module">
const results=[];
function check(value,message){if(!value)throw new Error(message);results.push(message)}
try {const mod=await import(${JSON.stringify('/'+test)});if(typeof mod.run!=='function')throw new Error('run(check) required');await mod.run(check);if(!results.length)throw new Error('No assertions executed');finish({ok:true,assertions:results.length,results})}catch(e){finish({ok:false,assertions:results.length,error:e.stack})}
function finish(result){const meta=document.createElement('meta');meta.name='check-result';meta.content=btoa(unescape(encodeURIComponent(JSON.stringify(result))));document.head.append(meta)}
</script>`;
const server=createServer(async(req,res)=>{try {if(req.url==='/'){res.setHeader('content-type','text/html');res.end(html);return}const file=resolve(root,'.'+decodeURIComponent(req.url.split('?')[0]));if(!file.startsWith(root+'/'))throw Error('path');res.setHeader('content-type',({'.js':'text/javascript','.mjs':'text/javascript','.css':'text/css','.html':'text/html'})[extname(file)]||'application/octet-stream');res.end(await readFile(file))}catch{res.writeHead(404);res.end('missing')}});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
const profile=await mkdtemp(resolve(tmpdir(),'runtime-winbox-'));
const chrome=process.env.CHROME_BIN||(process.platform==='darwin'?'/Applications/Google Chrome.app/Contents/MacOS/Google Chrome':'chromium');
try{
 const child=spawn(chrome,['--headless=new','--no-sandbox','--disable-gpu','--no-first-run','--no-default-browser-check','--disable-crash-reporter','--disable-breakpad',`--user-data-dir=${profile}`,'--dump-dom','--virtual-time-budget=5000',`http://127.0.0.1:${server.address().port}/`]);
 let stdout='',stderr='';child.stdout.on('data',x=>stdout+=x);child.stderr.on('data',x=>stderr+=x);
 const timeout=setTimeout(()=>child.kill('SIGKILL'),25000);
 const exit=await new Promise((res,rej)=>{child.on('error',rej);child.on('exit',res)});clearTimeout(timeout);
 const encoded=stdout.match(/name="check-result" content="([^"]+)"/);
 if(!encoded){process.stderr.write(stderr);throw Error('Browser produced no assertion result; exit='+exit)}
 const result=JSON.parse(Buffer.from(encoded[1],'base64').toString());console.log(JSON.stringify(result,null,2));if(!result.ok)process.exitCode=1;
}finally{server.closeAllConnections();await new Promise(r=>server.close(r));await rm(profile,{recursive:true,force:true,maxRetries:3})}
