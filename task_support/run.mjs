import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import {pathToFileURL} from 'node:url'
const mode=process.argv[2]
assert.ok(['baseline','target'].includes(mode),'mode must be baseline or target')
const built=spawnSync(process.execPath,['task_support/build.mjs'],{stdio:'inherit'})
assert.equal(built.status,0,'production compilation failed')
if(mode==='baseline') await import('./baseline.mjs')
else {
  const tests=await import(pathToFileURL(process.cwd()+'/test/base-conflicts.mjs'))
  for(const name of ['projection','interaction','precision']) {
    assert.equal(typeof tests[name],'function',`missing test group ${name}`)
    let count=0
    const counting=new Proxy(assert,{get(target,key){const f=Reflect.get(target,key);return typeof f==='function'? (...args)=>{count++;return f(...args)}:f},apply(target,self,args){count++;return Reflect.apply(target,self,args)}})
    await tests[name](counting)
    assert.ok(count>=3,`empty test group ${name}`)
  }
  const api=await import('../.task-build/index.js')
  for(const name of ['MergeView']) assert.equal(typeof api[name],'function',`missing ${name}`)
  const {runDemo}=await import(pathToFileURL(process.cwd()+'/examples/base-conflicts.mjs'))
  assert.equal(typeof runDemo,'function')
  const result=await runDemo()
  assert.equal(result?.beforeA,'aXXdef\n')
  assert.equal(result?.beforeB,'abYYeZ\n')
  assert.equal(result?.afterA,'aXXdef\n')
  assert.equal(result?.afterB,'aXXeZ\n')
  assert.equal(result?.remaining,0)
  console.log('BASE_CONFLICTS_TARGET_OK')
}
