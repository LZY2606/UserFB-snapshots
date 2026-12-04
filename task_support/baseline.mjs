import assert from 'node:assert/strict'
import {atom, map, deepMap, computed, batch, onSet, onNotify, cleanStores} from '../index.js'
export function baseline() {
  const a=atom(1), b=atom(2)
  const combined=computed([a,b],(x,y)=>x+y)
  const log=[]
  const stop=combined.subscribe(v=>log.push(v))
  let calls=0
  const listener=()=>{calls++}
  const stopA=a.listen(listener),stopB=b.listen(listener)
  batch(()=>{a.set(4);b.set(5);assert.equal(log.length,1)})
  assert.deepEqual(log,[3,9]);assert.equal(calls,1)
  const m=map({level:1})
  const undoSet=onSet(m,({newValue,abort})=>{if(newValue.level<0)abort()})
  m.setKey('level',-1);assert.equal(m.get().level,1)
  let notified=0
  const unlisten=m.listen(()=>notified++)
  const undoNotify=onNotify(m,({abort})=>abort())
  m.setKey('level',2)
  assert.equal(m.get().level,2);assert.equal(notified,0)
  const d=deepMap({panel:{zoom:1},stable:{enabled:true}})
  const stable=d.get().stable
  d.setKey('panel.zoom',2)
  assert.equal(d.get().panel.zoom,2);assert.equal(d.get().stable,stable)
  stop();stopA();stopB();unlisten();undoSet();undoNotify()
  cleanStores(combined,a,b,m,d)
  assert.equal(a.lc,0);assert.equal(b.lc,0)
  console.log('BASELINE_NANOSTORES_OK',JSON.stringify({sum:log.at(-1),sharedCalls:calls,mapValue:m.get().level,notifyCalls:notified,deepValue:d.get().panel.zoom}))
}
