import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import {readdirSync,readFileSync,writeFileSync,mkdirSync} from 'node:fs'
const built=spawnSync(process.execPath,['node_modules/typescript/bin/tsc','-p','tsconfig.json'],{stdio:'inherit'})
assert.equal(built.status,0,'TypeScript build failed')
mkdirSync('.task-build',{recursive:true})
for(const file of readdirSync('.task-build',{recursive:true})) {
  if(!file.endsWith('.js')) continue
  const path='.task-build/'+file
  const source=readFileSync(path,'utf8')
  writeFileSync(path,source.replace(/(from\s+["'])(\.\.?\/[^"']+)(["'])/g,(_,prefix,spec,suffix)=>prefix+(/\.[a-z]+$/.test(spec)?spec:spec+'.js')+suffix))
}
writeFileSync('.task-build/package.json','{"type":"module"}\n')
