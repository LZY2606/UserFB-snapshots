const fs=require('node:fs');const path=require('node:path');const vm=require('node:vm');
const {createServices}=require('./host.js');
module.exports=function load() {
 const {RED,$}=createServices();
 const context=vm.createContext({RED,$,console,setTimeout,clearTimeout,setInterval,clearInterval});
 const root=path.join(__dirname,'..','editor');
 for(const name of ['events.js','nodes.js','history.js','subflow-versions.js']) {
  const file=path.join(root,name);if(name==='subflow-versions.js'&&!fs.existsSync(file))continue;
  vm.runInContext(fs.readFileSync(file,'utf8'),context,{filename:'editor/'+name});
 }
 return RED;
};
