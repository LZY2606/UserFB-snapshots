import assert from 'node:assert/strict'
async function runCases(file,groups) {
  const {cases}=await import(file)
  assert.ok(Array.isArray(cases)&&cases.length>=4,'provide at least four executed cases')
  const found=new Set()
  for(const c of cases) {
    assert.ok(groups.includes(c.group));assert.equal(typeof c.name,'string');assert.equal(typeof c.run,'function')
    let assertions=0
    const check={
      equal:(...args)=>{assertions++;assert.equal(...args)},
      deepEqual:(...args)=>{assertions++;assert.deepEqual(...args)},
      ok:(...args)=>{assertions++;assert.ok(...args)}
    }
    await c.run(check)
    assert.ok(assertions>=2,`${c.name} needs content assertions`)
    found.add(c.group)
    console.log('CASE_OK',c.group,c.name,assertions)
  }
  assert.deepEqual([...found].sort(),[...groups].sort())
}
import {baseline} from './baseline.mjs'
import * as api from '../index.js'
const mode=process.argv[2]
assert.ok(['baseline','target'].includes(mode))
baseline()
if(mode==='target') {
  assert.equal(typeof api.runAction,'function','runAction is not implemented')
  assert.equal(typeof api.onAction,'function','onAction is not implemented')
  const store=api.atom(0),events=[]
  const stop=api.onAction(e=>events.push(e),{onError:e=>{throw e}})
  assert.equal(api.runAction('set-zoom',()=>{store.set(1);return 7}),7)
  assert.equal(events.length,1);assert.equal(events[0].status,'returned')
  assert.equal(events[0].changes[0].store,store)
  assert.equal(events[0].changes[0].before,0);assert.equal(events[0].changes[0].after,1)
  stop();stop()
  await runCases('../checks/action-cases.mjs',['attribution','queue','lifecycle'])
  const {runExample}=await import('../examples/action-observer.mjs')
  const result=await runExample()
  assert.ok(result&&Array.isArray(result.events)&&result.events.length>0)
  assert.ok(Array.isArray(result.views)&&result.views.length>1)
  console.log('EXAMPLE_OK',JSON.stringify(result,(_key,value)=>typeof value==='bigint'?String(value):value))
  console.log('TARGET_ACTION_OK')
}
