import assert from 'node:assert/strict'
import {installDOM} from './dom.mjs'
const window = installDOM()
const {MergeView,diff} = await import('../.task-build/index.js')
const base='abcdef\n', a='aXXdef\n', b='abYYeZ\n'
let view
try {
  assert.deepEqual(diff(base,a).map(x=>[x.fromA,x.toA,x.fromB,x.toB]),[[1,3,1,3]])
  assert.deepEqual(diff(base,b).map(x=>[x.fromA,x.toA,x.fromB,x.toB]),[[2,4,2,4],[5,6,5,6]])
  view = new MergeView({a:{doc:a},b:{doc:b},parent:document.body,revertControls:'a-to-b'})
  assert.equal(view.a.state.doc.toString(),a)
  assert.equal(view.b.state.doc.toString(),b)
  assert.equal(view.chunks.length,1)
  view.b.dispatch({changes:{from:0,insert:'>'}})
  assert.equal(view.b.state.doc.toString(),'>'+b)
  assert.equal(view.chunks.length,1)
  view.b.dispatch({changes:{from:0,to:1}})
  // Actual production button generation and click, using a real DOM/EditorView.
  view.updateRevertButtons()
  const button=view.dom.querySelector('[data-chunk="0"]')
  assert.ok(button)
  button.dispatchEvent(new window.MouseEvent('mousedown',{bubbles:true,cancelable:true}))
  assert.equal(view.b.state.doc.toString(),a)
  assert.equal(view.chunks.length,0)
  console.log('WHOLE_CHUNK_COPY chunks=1 loses_adjacent_Z=true')
  for (const name of ['conflicts','conflictsPrecise','acceptConflict','goToConflict']) assert.equal(name in view,false)
  console.log('MISSING_BASE_CONFLICT_API count=4')
  console.log('CM_BASELINE_OK')
} finally {
  view?.destroy()
  await window.happyDOM.close()
}
