import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import os from 'node:os';
import {spawn} from 'node:child_process';
import {createRequire} from 'node:module';
const root=process.cwd(), test=process.argv[2], marker=process.argv[3];
if(!test || !marker || !fs.existsSync(path.resolve(root,test))) throw new Error('Test module missing: '+test);
if(process.env.DOM_HOST_ONLY==='1') {
 const child=spawn(process.execPath,['task_support/baseline.mjs',test,marker],{stdio:'inherit'});
 const code=await new Promise((resolve,reject)=>{child.on('exit',resolve);child.on('error',reject)});process.exit(code??1);
}
const minimum=test==='tests/baseline.mjs'?6:10;
const require=createRequire(import.meta.url);
let production;
if(fs.existsSync('Makefile')) {
 const make=fs.readFileSync('Makefile','utf8');
 const vars={}; for(const name of ['BASE_SOURCES','SOURCES_FULL']) {
  const raw=make.match(new RegExp('^'+name+' = ([\\s\\S]*?)(?=\\n\\n)','m'))[1].replace(/\\\n/g,' ');
  vars[name]=raw.replace(/\$\(SRC_DIR\)/g,'src').replace(/\$\(BASE_SOURCES\)/g,vars.BASE_SOURCES||'');
 }
 const files=['src/intro.js',...vars.SOURCES_FULL.trim().split(/\s+/),'src/outro.js'];
 const ts=require(path.join(root,'vendor/typescript/typescript.js'));
 const result=ts.transpileModule(files.map(f=>fs.readFileSync(f,'utf8')).join('\n'),{compilerOptions:{target:ts.ScriptTarget.ES2018,module:ts.ModuleKind.None},reportDiagnostics:true});
 const errors=result.diagnostics.filter(d=>d.category===ts.DiagnosticCategory.Error);
 if(errors.length) throw new Error(errors.map(d=>ts.flattenDiagnosticMessageText(d.messageText,'\n')).join('\n'));
 production=result.outputText;
}
const server=http.createServer((req,res)=>{
 const url=new URL(req.url,'http://localhost');
 if(url.pathname==='/'){
  res.setHeader('content-type','text/html');
  res.end(`<!doctype html><meta charset="utf-8"><div id="fixture"></div><pre id="result">RUNNING</pre>
${production?'<script src="/production.js"></script>':''}
<script type="module">
const result=document.getElementById('result'); let count=0;
window.onerror=(message)=>{result.textContent='FAIL '+message};
try { const {run}=await import(${JSON.stringify('/'+test)}); if(typeof run!=='function')throw Error('Missing run(check) export');
await run((condition,message)=>{count++;if(!condition)throw Error(message||'assertion '+count)});
if(count<${minimum})throw Error('Too few checks: '+count);
result.textContent=${JSON.stringify(marker)}+' checks='+count;
} catch(e){result.textContent='FAIL '+e.stack;}
</script>`);return;
 }
 if(url.pathname==='/production.js' && production){res.setHeader('content-type','text/javascript');res.end(production);return;}
 let name=path.resolve(root,'.'+decodeURIComponent(url.pathname));
 if(!name.startsWith(root+path.sep)){res.writeHead(403).end();return;}
 if(!fs.existsSync(name)&&!path.extname(name))name+='.js';
 if(!fs.existsSync(name)||!fs.statSync(name).isFile()){res.writeHead(404).end('Missing file');return;}
 const ext=path.extname(name);res.setHeader('content-type',ext==='.js'||ext==='.mjs'?'text/javascript':ext==='.css'?'text/css':'text/plain');
 res.end(fs.readFileSync(name));
});
await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
const candidates=[process.env.CHROME_BIN,'/Applications/Google Chrome.app/Contents/MacOS/Google Chrome','/usr/bin/chromium','/usr/bin/chromium-browser','/usr/bin/google-chrome'].filter(Boolean);
const chrome=candidates.find(x=>fs.existsSync(x));
if(!chrome){server.close();throw new Error('Set CHROME_BIN to Chrome/Chromium executable');}
const profile=fs.mkdtempSync(path.join(os.tmpdir(),'browser-test-'));
try {
 const proc=spawn(chrome,['--headless','--no-sandbox','--disable-gpu','--disable-background-networking','--no-first-run','--no-default-browser-check','--user-data-dir='+profile,'--dump-dom','--virtual-time-budget=5000','http://127.0.0.1:'+server.address().port+'/'],{stdio:['ignore','pipe','pipe']});
 let out='',err=''; proc.stdout.on('data',d=>out+=d);proc.stderr.on('data',d=>err+=d);
 const timeout=setTimeout(()=>proc.kill('SIGKILL'),30000);
 const code=await new Promise((resolve,reject)=>{proc.on('close',resolve);proc.on('error',reject)});clearTimeout(timeout);
 const result=out.match(/<pre id="result">([\s\S]*?)<\/pre>/)?.[1]||'';
 console.log(result.replace(/&gt;/g,'>').replace(/&lt;/g,'<').replace(/&amp;/g,'&'));
 if(code!==0||!result.startsWith(marker+' checks='))throw Error('Browser check failed '+code+' '+err.slice(-1800));
} finally {server.closeAllConnections();server.close();fs.rmSync(profile,{recursive:true,force:true});}
