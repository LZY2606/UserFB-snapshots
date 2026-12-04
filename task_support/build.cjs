const fs=require('node:fs'),path=require('node:path');
function expand(file) {
 const text=fs.readFileSync(file,'utf8');
 return text.replace(/^\s*\/\/=require\s+(.+)$/gm,(_,p)=>expand(path.resolve(path.dirname(file),p.trim())));
}
module.exports=function build(){
 let code=expand(path.resolve('src/index.js')).replaceAll('__ENV__','development').replaceAll('__VERSION__','0.11.0');
 fs.mkdirSync('.task-build',{recursive:true}); fs.writeFileSync('.task-build/moon.cjs',code+'\nmodule.exports=Moon;\n');
 return require(path.resolve('.task-build/moon.cjs'));
};
