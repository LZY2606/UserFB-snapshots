const fs=require('node:fs');
const path=require('node:path');
const ts=require('./vendor/typescript.js');
const out='.task-build';
fs.mkdirSync(out,{recursive:true});
fs.writeFileSync(path.join(out,'package.json'),'{"type":"commonjs"}');
for(const name of fs.readdirSync('src').filter(n=>n.endsWith('.ts'))) {
   const x=ts.transpileModule(fs.readFileSync(path.join('src',name),'utf8'),{
      fileName:name,reportDiagnostics:true,
      compilerOptions:{target:ts.ScriptTarget.ES2022,module:ts.ModuleKind.CommonJS}
   });
   if(x.diagnostics.some(d=>d.category===ts.DiagnosticCategory.Error)) throw Error(ts.formatDiagnosticsWithColorAndContext(x.diagnostics,{
      getCurrentDirectory:process.cwd,getCanonicalFileName:n=>n,getNewLine:()=> '\n'
   }));
   fs.writeFileSync(path.join(out,name.replace(/\.ts$/,'.js')),x.outputText);
}
