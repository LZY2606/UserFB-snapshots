import {readFile,mkdir} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {execFileSync} from 'node:child_process';
const packages=JSON.parse(await readFile('vendor/packages.json','utf8'));
for(const p of packages){
  const file='vendor/'+p.archive,bytes=await readFile(file);
  if(createHash('sha256').update(bytes).digest('hex')!==p.sha256)throw Error('archive hash mismatch '+p.name);
  const dir='node_modules/'+p.name;await mkdir(dir,{recursive:true});
  execFileSync('tar',['-xzf',file,'-C',dir,'--strip-components=1']);
}
console.log('OFFLINE_INSTALL_OK packages='+packages.length);
