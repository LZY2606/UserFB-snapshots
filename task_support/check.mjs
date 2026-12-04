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
import {buildRuntime} from './build.mjs'
import {baseline} from './baseline.mjs'
const mode=process.argv[2]
assert.ok(['baseline','target'].includes(mode))
await buildRuntime()
const api=await import('../.task-build/runtime.mjs')
await baseline(api)
if(mode==='target') {
  assert.equal(typeof api.createViewGroup,'function','createViewGroup is not implemented')
  const state=api.proxy({n:1})
  const group=api.createViewGroup([state])
  const view=group.view(([s])=>s.n*2)
  assert.equal(view.getSnapshot(),2)
  const release=group.hold();state.n=3;group.flush()
  assert.equal(view.getSnapshot(),2)
  release();group.flush();assert.equal(view.getSnapshot(),6)
  group.dispose()
  await runCases('../checks/view-cases.mjs',['publication','holding','lifecycle'])
  const {runExample}=await import('../examples/view-group.mjs')
  const result=await runExample()
  assert.ok(result&&Array.isArray(result.before)&&Array.isArray(result.during)&&Array.isArray(result.after))
  assert.deepEqual(result.before,result.during);assert.notDeepEqual(result.before,result.after)
  console.log('EXAMPLE_OK',JSON.stringify(result))
  const {build}=await import('esbuild')
  await build({entryPoints:['examples/property-panel.tsx'],outfile:'.task-build/property-panel.mjs',bundle:true,format:'esm',platform:'node',packages:'external',logLevel:'warning'})
  const {default:Panel}=await import('../.task-build/property-panel.mjs')
  const {createElement}=await import('react')
  const {renderToString}=await import('react-dom/server')
  const g=api.createViewGroup([api.proxy({theme:'light'}),api.proxy({zoom:100})])
  const html=renderToString(createElement(Panel,{group:g}))
  assert.ok(html.includes('light')&&html.includes('100'),'panel must render group values')
  g.dispose()
  console.log('REACT_PANEL_OK',html)
  console.log('TARGET_VIEWS_OK')
}
