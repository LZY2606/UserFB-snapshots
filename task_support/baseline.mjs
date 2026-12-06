import assert from 'node:assert/strict'
const {Schema}=await import('prosemirror-model')
const {EditorState,TextSelection}=await import('prosemirror-state')
const list=await import('../.task-build/schema-list.js')
const schema = new Schema({nodes:{
  doc:{content:'block+'}, paragraph:{content:'inline*',group:'block'}, text:{group:'inline'},
  ordered_list:{...list.orderedList,content:'list_item+',group:'block'},
  bullet_list:{...list.bulletList,content:'list_item+',group:'block'},
  list_item:{...list.listItem,content:'paragraph block*'}
}})
const p = text => schema.nodes.paragraph.create(null,schema.text(text))
const li = (text,children) => schema.nodes.list_item.create(null,[p(text),...(children?[children]:[])])
const ul = (...items) => schema.nodes.bullet_list.create(null,items)
const doc = (...blocks) => schema.nodes.doc.create(null,blocks)
function pos(d,text) {let found;d.descendants((n,p)=>{if(n.type.name==='list_item'&&n.firstChild.textContent===text)found=p});assert.notEqual(found,undefined);return found}
function selected(d,a,b=a) {return EditorState.create({doc:d,selection:TextSelection.create(d,pos(d,a)+2,pos(d,b)+3)})}
let state = selected(doc(ul(...['A','B','C','D','E'].map(t=>li(t)))),'B','D')
let count=0
assert.equal(list.sinkListItem(schema.nodes.list_item)(state,tr=>{count++;state=state.apply(tr)}),true)
assert.equal(count,1)
assert.equal(state.doc.firstChild.childCount,2)
assert.deepEqual(state.doc.firstChild.firstChild.lastChild.content.content.map(n=>n.firstChild.textContent),['B','C','D'])
console.log('CONTIGUOUS_SINK count=3 outer=2')
state=selected(doc(ul(li('A',ul(li('B'),li('C'),li('D'))),li('E'))),'C')
assert.equal(list.liftListItem(schema.nodes.list_item)(state,tr=>{state=state.apply(tr)}),true)
assert.deepEqual(state.doc.firstChild.content.content.map(n=>n.firstChild.textContent),['A','C','E'])
assert.equal(state.doc.firstChild.child(1).lastChild.firstChild.firstChild.textContent,'D')
console.log('NESTED_LIFT tail=D outer=3')
state=selected(doc(ul(li('A'),li('B'))),'A')
assert.equal(list.sinkListItem(schema.nodes.list_item)(state),false)
for (const name of ['ListItemSelection','sinkSelectedListItems','liftSelectedListItems']) assert.equal(name in list,false)
console.log('MISSING_LIST_ITEMS_API count=3')
console.log('PM_BASELINE_OK')
