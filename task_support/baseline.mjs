import assert from 'node:assert/strict'
export async function baseline(api) {
  const {proxy,snapshot,subscribe,ref}=api
  const shared=proxy({value:1})
  const root=proxy({left:shared,right:shared,stable:{name:'fixed'},ignored:ref({n:0})})
  const old=snapshot(root),same=snapshot(root)
  assert.equal(old,same);assert.equal(old.left,old.right)
  let calls=0
  const stop=subscribe(root,()=>calls++)
  shared.value=2
  root.title='edited'
  assert.equal(calls,0)
  await Promise.resolve()
  const current=snapshot(root)
  assert.equal(calls,1);assert.equal(old.left.value,1);assert.equal(current.left.value,2)
  assert.equal(old.stable,current.stable);assert.equal(current.left,current.right)
  root.left={value:5};root.right={value:6}
  await Promise.resolve()
  const detachedCalls=calls
  shared.value=99
  root.ignored.n=3
  await Promise.resolve()
  assert.equal(calls,detachedCalls);assert.equal(snapshot(root).left.value,5)
  stop()
  console.log('BASELINE_VALTIO_OK',JSON.stringify({old:old.left.value,current:current.left.value,batchedCalls:1,detachedCalls:calls,stableIdentity:old.stable===current.stable}))
}
