'use strict';
const fs=require('node:fs');
const {fileURLToPath}=require('node:url');
const {registerHooks,stripTypeScriptTypes}=require('node:module');
if(Number(process.versions.node.split('.')[0])<24)throw Error('Node 24+ required');
registerHooks({
 resolve(specifier,context,next){
  if(specifier.startsWith('.')&&context.parentURL&&!/\.[a-z]+$/i.test(specifier)){
   const url=new URL(specifier+'.ts',context.parentURL);
   if(fs.existsSync(fileURLToPath(url)))return {url:url.href,shortCircuit:true};
  }
  return next(specifier,context);
 },
 load(url,context,next){
  if(url.startsWith('file:')&&url.endsWith('.ts'))return {format:'module',source:stripTypeScriptTypes(fs.readFileSync(fileURLToPath(url),'utf8'),{mode:'strip'}),shortCircuit:true};
  return next(url,context);
 }
});
