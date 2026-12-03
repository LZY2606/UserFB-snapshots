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
console.log('BROWSER_ESM_EMITTED',count+1);
