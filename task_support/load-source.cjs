const fs=require('node:fs'),path=require('node:path'),Module=require('node:module');
const ts=require('./vendor/typescript/lib/typescript.js');
const original=Module._resolveFilename;
Module._resolveFilename=function(request,parent,...rest){
 try{return original.call(this,request,parent,...rest);}
 catch(error){
  if(request.startsWith('.')&&request.endsWith('.js')&&parent){
   const candidate=path.resolve(path.dirname(parent.filename),request.slice(0,-3)+'.ts');
   if(fs.existsSync(candidate))return candidate;
  }
  throw error;
 }
};
require.extensions['.ts']=function(module,filename){
 const result=ts.transpileModule(fs.readFileSync(filename,'utf8'),{fileName:filename,compilerOptions:{module:ts.ModuleKind.CommonJS,target:ts.ScriptTarget.ES2022,esModuleInterop:true}});
 module._compile(result.outputText,filename);
};

const Blockly=require('../core/blockly.ts');
for(const name of ['variables','variables_dynamic','math','logic','loops','lists','text','procedures'])require('../blocks/'+name+'.ts');
const en=require('../msg/json/en.json');Blockly.setLocale(en);
const {javascriptGenerator}=require('../generators/javascript.ts');
module.exports={Blockly,javascriptGenerator};
