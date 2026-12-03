const {spawnSync}=require('node:child_process');
const path=require('node:path');
const fs=require('node:fs');
const root=path.resolve(__dirname,'..');
fs.rmSync(path.join(root,'.task-build'),{recursive:true,force:true});
const p=spawnSync(process.execPath,[path.join(root,'node_modules/typescript/bin/tsc'),'-p','tsconfig.task.json'],{cwd:root,stdio:'inherit'});
if(p.error)throw p.error;
if(p.status!==0)process.exit(p.status||1);
