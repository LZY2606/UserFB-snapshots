import fs from 'node:fs';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
import {createRequire} from 'node:module';
import {Window} from './vendor/node_modules/happy-dom/lib/index.js';
const require=createRequire(import.meta.url),ts=require(path.resolve('vendor/typescript/typescript.js'));
const make=fs.readFileSync('Makefile','utf8'),vars={};
for(const name of ['BASE_SOURCES','SOURCES_FULL']){
 const raw=make.match(new RegExp('^'+name+' = ([\\s\\S]*?)(?=\\n\\n)','m'))[1].replace(/\\\n/g,' ');
 vars[name]=raw.replace(/\$\(SRC_DIR\)/g,'src').replace(/\$\(BASE_SOURCES\)/g,vars.BASE_SOURCES||'');
}
const files=['src/intro.js',...vars.SOURCES_FULL.trim().split(/\s+/),'src/outro.js'];
const result=ts.transpileModule(files.map(f=>fs.readFileSync(f,'utf8')).join('\n'),{compilerOptions:{target:ts.ScriptTarget.ES2018,module:ts.ModuleKind.None},reportDiagnostics:true});
if(result.diagnostics.some(d=>d.category===ts.DiagnosticCategory.Error))throw Error('TypeScript transpilation failed');
const window=new Window({url:'http://localhost'});window.document.body.innerHTML='<div id="fixture"></div>';
Object.assign(globalThis,{window,document:window.document});
const requested=process.argv[2]||'tests/baseline.mjs', marker=process.argv[3]||'BASELINE_OK';
let checks=0;
try {
 window.eval(result.outputText);
 const {run}=await import(pathToFileURL(path.resolve(requested)));
 if(typeof run!=='function')throw Error('Missing run(check) export');
 await run((condition,message)=>{checks++;if(!condition)throw Error(message);});
 if(checks<(requested==='tests/baseline.mjs'?6:10))throw Error('No substantive checks: '+checks);
 console.log(marker+' checks='+checks+' DOM=model-only layout=not-tested');
} finally {await window.happyDOM.abort();window.close();}
