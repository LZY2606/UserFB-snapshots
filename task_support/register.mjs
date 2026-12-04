import {registerHooks,createRequire} from 'node:module';
import {readFileSync,existsSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
const require=createRequire(import.meta.url),ts=require('../vendor/typescript/lib/typescript.js');
const deps={'@thednp/shorty':'thednp-shorty-2.0.14','@thednp/event-listener':'thednp-event-listener-2.0.15','@thednp/position-observer':'thednp-position-observer-1.1.3'};
registerHooks({
 resolve(spec,context,next){
  if(spec==='happy-dom')return {url:new URL('../testdata/dom-runtime/packages/happy-dom/lib/index.js',import.meta.url).href,shortCircuit:true};
  if(spec==='ws')return {url:new URL('../testdata/dom-runtime/packages/ws/wrapper.mjs',import.meta.url).href,shortCircuit:true};
  if(spec==='entities'||spec.startsWith('entities/'))return {url:new URL('../testdata/dom-runtime/packages/entities/dist/esm/'+(spec==='entities'?'index':spec.slice(9))+'.js',import.meta.url).href,shortCircuit:true};
  if(spec==='whatwg-mimetype')return {url:new URL('../testdata/dom-runtime/packages/whatwg-mimetype/lib/mime-type.js',import.meta.url).href,shortCircuit:true};
  if(deps[spec])return {url:new URL('../vendor/'+deps[spec]+'/dist/index.js',import.meta.url).href,shortCircuit:true};
  if(spec.startsWith('~/'))spec=new URL('../src/'+spec.slice(2)+'.ts',import.meta.url).href;
  if(spec.startsWith('.')&&context.parentURL?.includes('/src/')){
   const u=new URL(spec,context.parentURL);if(existsSync(fileURLToPath(u)+'.ts'))spec=u.href+'.ts';
  }
  return next(spec,context);
 },
 load(url,context,next){if(url.endsWith('.ts'))return {format:'module',source:ts.transpileModule(readFileSync(new URL(url),'utf8'),{compilerOptions:{target:ts.ScriptTarget.ES2022,module:ts.ModuleKind.ES2022}}).outputText,shortCircuit:true};return next(url,context)}
});
