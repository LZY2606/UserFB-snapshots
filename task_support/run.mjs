import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import {createRequire} from 'node:module';
import {spawnSync} from 'node:child_process';
const root=path.resolve(import.meta.dirname??path.dirname(new URL(import.meta.url).pathname),'..');
process.chdir(root);
const mode=process.argv[2]??'baseline';
if(!['baseline','target'].includes(mode)) throw Error('Expected baseline or target');
if(process.argv[3]!=='--worker'){
 const r=spawnSync(process.execPath,[new URL(import.meta.url).pathname,mode,'--worker'],{cwd:root,encoding:'utf8',timeout:60000,maxBuffer:8*1024*1024});
 process.stdout.write(r.stdout??'');process.stderr.write(r.stderr??'');
 let ok=r.status===0&&/^BASELINE_COMPLETE checks=[1-9][0-9]*$/m.test(r.stdout??'');
 if(mode==='target')for(const group of ['inheritance','reflection','lifecycle'])ok&&=new RegExp('^GROUP '+group+' cases=[1-9][0-9]* COMPLETE$','m').test(r.stdout??'');
 if(mode==='target')ok&&=/^TARGET_COMPLETE$/m.test(r.stdout??'');
 if(r.error)console.error(r.error.message);process.exit(ok?0:1);
}

if(mode==='target'&&!fs.existsSync('task_support/portal.test.js')) throw Error('Missing task_support/portal.test.js');
const require=createRequire(import.meta.url);
const ts=require('./vendor/typescript.cjs');
fs.rmSync('.task-build',{recursive:true,force:true});
fs.mkdirSync('.task-build',{recursive:true});
const files=[];
function collect(dir){for(const e of fs.readdirSync(dir,{withFileTypes:true})){const p=path.join(dir,e.name);if(e.isDirectory())collect(p);else if(p.endsWith('.ts'))files.push(p);}}
collect('packages');files.push('task_support/legacy-dom.d.ts');
const options={target:ts.ScriptTarget.ES2020,module:ts.ModuleKind.ES2020,moduleResolution:ts.ModuleResolutionKind.NodeJs,experimentalDecorators:true,useDefineForClassFields:false,strictNullChecks:true,noImplicitAny:false,strictPropertyInitialization:false,skipLibCheck:true,outDir:'.task-build/packages',rootDir:'packages',baseUrl:'.',paths:{'@microsoft/fast-element':['packages/fast-element/src/index.ts']}};
const program=ts.createProgram(files,options);const result=program.emit();
const diagnostics=ts.getPreEmitDiagnostics(program).concat(result.diagnostics);
if(diagnostics.length){console.error(ts.formatDiagnosticsWithColorAndContext(diagnostics,{getCanonicalFileName:x=>x,getCurrentDirectory:()=>root,getNewLine:()=>"\n"}));throw Error('TypeScript build diagnostics');}
fs.cpSync('task_support/baseline.js','.task-build/baseline.js');
if(mode==='target')fs.cpSync('task_support/portal.test.js','.task-build/portal.test.js');

const {parseHTML}=await import('linkedom');
const {window}=parseHTML('<!doctype html><html><head></head><body></body></html>');
for(const name of ['window','document','HTMLElement','Element','Node','Document','DocumentFragment','ShadowRoot','MutationObserver','customElements','CustomEvent','Event','HTMLStyleElement'])globalThis[name]=name==='window'?window:window[name];
globalThis.requestAnimationFrame=cb=>setTimeout(cb,0);
const imports=path.resolve('.task-build/packages/fast-element');
fs.mkdirSync(path.join('.task-build/node_modules/@microsoft'),{recursive:true});
fs.symlinkSync(imports,path.join('.task-build/node_modules/@microsoft/fast-element'),'dir');
fs.writeFileSync(path.join(imports,'package.json'),JSON.stringify({type:'module',exports:'./src/index.js'}));
const element=await import('../.task-build/packages/fast-element/src/index.js');
const {DesignToken}=await import('../.task-build/packages/fast-foundation/src/design-token/design-token.js');
let count=0;const check=(v,m)=>{count++;if(!v)throw Error(m)};
const api={DesignToken,...element,check,window,document};
await (await import('../.task-build/baseline.js')).run(api);
if(mode==='target'){
 const target=await import('../.task-build/portal.test.js');
 if(typeof target.register!=='function')throw Error('Missing register');
 const tests=[];target.register((group,name,run)=>tests.push({group,name,run}));
 for(const group of ['inheritance','reflection','lifecycle']){
  const cases=tests.filter(t=>t.group===group);if(!cases.length)throw Error('Empty group '+group);
  for(const t of cases){const before=count;await t.run(api);if(count===before)throw Error('No assertions '+t.name);}
  console.log('GROUP '+group+' cases='+cases.length+' COMPLETE');
 }
 console.log('TARGET_COMPLETE');
}
console.log('BASELINE_COMPLETE checks='+count);
