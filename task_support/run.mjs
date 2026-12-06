import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import {pathToFileURL} from 'node:url'
const mode=process.argv[2]
assert.ok(['baseline','target'].includes(mode),'mode must be baseline or target')
const built=spawnSync(process.execPath,['task_support/build.mjs'],{stdio:'inherit'})
assert.equal(built.status,0,'production compilation failed')
if(mode==='baseline') await import('./baseline.mjs')
else {
  const tests=await import(pathToFileURL(process.cwd()+'/test/list-items.mjs'))
  for(const name of ['selection','structure','atomic']) {
    assert.equal(typeof tests[name],'function',`missing test group ${name}`)
    let count=0
    const counting=new Proxy(assert,{get(target,key){const f=Reflect.get(target,key);return typeof f==='function'? (...args)=>{count++;return f(...args)}:f},apply(target,self,args){count++;return Reflect.apply(target,self,args)}})
    await tests[name](counting)
    assert.ok(count>=3,`empty test group ${name}`)
  }
  const api=await import('../.task-build/schema-list.js')
  for(const name of ['ListItemSelection','sinkSelectedListItems','liftSelectedListItems']) assert.equal(typeof api[name],'function',`missing ${name}`)
  const {runDemo}=await import(pathToFileURL(process.cwd()+'/examples/list-items.mjs'))
  assert.equal(typeof runDemo,'function')
  const result=await runDemo()
  assert.ok(result?.before&&result?.after)
  assert.notDeepEqual(result.before,result.after)
  assert.deepEqual(result.selectedTexts,['B','D'])
  console.log('LIST_ITEMS_TARGET_OK')
}
