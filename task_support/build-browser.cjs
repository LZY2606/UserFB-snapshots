const fs=require('node:fs'),path=require('node:path');
const ts=require('./vendor/typescript/lib/typescript.js');
const root=path.resolve(__dirname,'..'),out=path.join(root,'.task-build');
fs.rmSync(out,{recursive:true,force:true});
let count=0;
function visit(folder){
 for(const entry of fs.readdirSync(path.join(root,folder),{withFileTypes:true})){
  const relative=path.join(folder,entry.name);
  if(entry.isDirectory()){visit(relative);continue;}
  if(!entry.name.endsWith('.ts')||entry.name.endsWith('.d.ts'))continue;
  const result=ts.transpileModule(fs.readFileSync(path.join(root,relative),'utf8'),{
   fileName:relative,compilerOptions:{target:ts.ScriptTarget.ES2022,module:ts.ModuleKind.ES2022}
  });
  const destination=path.join(out,relative.replace(/\.ts$/,'.js'));
  fs.mkdirSync(path.dirname(destination),{recursive:true});fs.writeFileSync(destination,result.outputText);count++;
 }
}
for(const folder of ['core','blocks','generators/javascript'])visit(folder);
const source='generators/javascript.ts',destination=path.join(out,'generators/javascript.js');
fs.writeFileSync(destination,ts.transpileModule(fs.readFileSync(path.join(root,source),'utf8'),{fileName:source,compilerOptions:{target:ts.ScriptTarget.ES2022,module:ts.ModuleKind.ES2022}}).outputText);
const locale=JSON.parse(fs.readFileSync(path.join(root,'msg/json/en.json'),'utf8'));
fs.writeFileSync(path.join(out,'en.js'),'export default '+JSON.stringify(locale)+';\n');

// The per-file transpiler cannot elide type-only names re-exported across
// modules (e.g. `export { BlockChange, BlockChangeJson } from './...'` where
// BlockChangeJson is an interface erased in the target). Native ESM linking
// rejects the missing named export, so strip specifiers that the target module
// does not actually export at runtime. This only affects the browser ESM emit;
// the Node test loader (load-source.cjs) uses CommonJS and is unchanged.
function listJsFiles(dir){
 const files=[];
 for(const entry of fs.readdirSync(dir,{withFileTypes:true})){
  const full=path.join(dir,entry.name);
  if(entry.isDirectory())files.push(...listJsFiles(full));
  else if(entry.name.endsWith('.js'))files.push(full);
 }
 return files;
}
function runtimeExportedNames(file){
 const text=fs.readFileSync(file,'utf8');
 const names=new Set();
 const declRe=/export\s+(?:abstract\s+)?(?:async\s+)?(?:class|function|const|let|var|enum)\s+([A-Za-z_$][\w$]*)/g;
 let m;
 while((m=declRe.exec(text)))names.add(m[1]);
 // `export * as Name from '...'` provides a runtime namespace binding Name.
 const starAsRe=/export\s*\*\s+as\s+([A-Za-z_$][\w$]*)\s+from/g;
 while((m=starAsRe.exec(text)))names.add(m[1]);
 const listRe=/export\s*\{([^}]*)\}/g;
 while((m=listRe.exec(text))){
  for(let spec of m[1].split(',')){
   spec=spec.trim();
   if(!spec)continue;
   const asMatch=spec.split(/\s+as\s+/);
   const exported=asMatch.length===2?asMatch[1].trim():asMatch[0].trim();
   if(/^[A-Za-z_$][\w$]*$/.test(exported))names.add(exported);
  }
 }
 return names;
}

/** Collects every local binding introduced by import statements in text. */
function importedLocalNames(text){
 const names=new Set();
 for(const m of text.matchAll(/import\s+(?:([A-Za-z_$][\w$]*)\s*,?\s*)?(?:\*\s+as\s+([A-Za-z_$][\w$]*))?\s*\{([^}]*)\}\s*from/g)){
  if(m[1])names.add(m[1]); // default import
  if(m[2])names.add(m[2]); // namespace import
  for(let specifier of m[3].split(',')){
   specifier=specifier.trim().replace(/^type\s+/,'');
   if(!specifier)continue;
   const parts=specifier.split(/\s+as\s+/);
   names.add((parts.length===2?parts[1]:parts[0]).trim());
  }
 }
 // `import * as Name from '...'` without a named clause.
 for(const m of text.matchAll(/import\s*\*\s+as\s+([A-Za-z_$][\w$]*)\s+from/g))names.add(m[1]);
 // `import Default from '...'`.
 for(const m of text.matchAll(/import\s+([A-Za-z_$][\w$]*)\s+from/g))names.add(m[1]);
 return names;
}
let stripped=0;
function pruneNamedSpecifiers(body,target){
 const exported=runtimeExportedNames(target);
 const kept=[];
 let removed=0;
 for(let specifier of body.split(',')){
  let raw=specifier.trim();
  if(!raw)continue;
  raw=raw.replace(/^type\s+/,'');
  const parts=raw.split(/\s+as\s+/);
  const original=parts[0].trim();
  if(exported.has(original))kept.push(raw);
  else removed++;
 }
 return {kept,removed};
}
for(const file of listJsFiles(out)){
 let text=fs.readFileSync(file,'utf8');
 let changed=false;
 text=text.replace(/export\s*\{([^}]*)\}\s*from\s*(['"])([^'"]+)\2\s*;?/g,(whole,body,quote,spec)=>{
  const target=path.resolve(path.dirname(file),spec);
  if(!fs.existsSync(target))return whole;
  const {kept,removed}=pruneNamedSpecifiers(body,target);
  const total=body.split(',').map(s=>s.trim()).filter(Boolean).length;
  if(!removed)return whole;
  changed=true;stripped++;
  return kept.length?`export { ${kept.join(', ')} } from ${quote}${spec}${quote};`:'';
 });
 // Prune type-only names from named imports so native ESM linking succeeds.
 text=text.replace(/import\s*\{([^}]*)\}\s*from\s*(['"])([^'"]+)\2\s*;?/g,(whole,body,quote,spec)=>{
  const target=path.resolve(path.dirname(file),spec);
  if(!fs.existsSync(target))return whole;
  const {kept,removed}=pruneNamedSpecifiers(body,target);
  if(!removed)return whole;
  changed=true;stripped++;
  if(kept.length)return `import { ${kept.join(', ')} } from ${quote}${spec}${quote};`;
  // No runtime bindings left: keep the module's side effects.
  return `import ${quote}${spec}${quote};`;
 });
 // Prune bare local export lists (e.g. a barrel's `export { Foo, FooState }`)
 // whose type-only specifiers were removed from the corresponding import or
 // whose declaration was erased by transpilation.
 const localNames=importedLocalNames(text);
 for(const m of text.matchAll(/export\s+(?:abstract\s+)?(?:async\s+)?(?:class|function|const|let|var|enum)\s+([A-Za-z_$][\w$]*)/g))localNames.add(m[1]);
 text=text.replace(/export\s*\{([^}]*)\}\s*;/g,(whole,body)=>{
  const specs=body.split(',').map(s=>s.trim()).filter(Boolean);
  const kept=[];
  for(const raw of specs){
   const parts=raw.split(/\s+as\s+/);
   const local=parts[0].trim();
   if(localNames.has(local))kept.push(raw);
  }
  if(kept.length===specs.length)return whole;
  changed=true;stripped++;
  return kept.length?`export { ${kept.join(', ')} };`:'';
 });
 if(changed)fs.writeFileSync(file,text);
}
console.log('BROWSER_ESM_EMITTED',count+1,'TYPE_REEXPORT_STATEMENTS_CLEANED',stripped);
