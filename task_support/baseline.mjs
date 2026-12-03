export async function run({api,load,check}) {
  const {EditorState,TextSelection} = load('prosemirror-state');
  const {schema} = load('prosemirror-schema-basic');
  const {collab,sendableSteps,receiveTransaction} = load('prosemirror-collab');
  let s = EditorState.create({schema,plugins:[api.history()],doc:schema.node('doc',null,[schema.node('paragraph')])});
  s = s.apply(api.closeHistory(s.tr).insertText('abc',1));
  s = s.apply(api.closeHistory(s.tr).insertText('X',4));
  s = s.apply(s.tr.insertText('R',1).setMeta('addToHistory',false));
  check(s.doc.textContent,'RabcX','real document after independent remote edit');
  check(api.undoDepth(s),2,'two local history events');
  check(api.undo(s,tr=>s=s.apply(tr)),true,'ordinary undo dispatches');
  check(s.doc.textContent,'Rabc','latest event removed, non-history edit retained');
  api.undo(s,tr=>s=s.apply(tr)); check(s.doc.textContent,'R','older local event removed');
  api.redo(s,tr=>s=s.apply(tr)); check(s.doc.textContent,'Rabc','redo remains usable');
  check(typeof api.undoEvent,'undefined','selective event command is absent upstream');
  const create = id => EditorState.create({schema,plugins:[api.history(),collab({clientID:id})],doc:schema.node('doc',null,[schema.node('paragraph',null,[schema.text('abcd')])])});
  let a=create('a'), b=create('b');
  a=a.apply(a.tr.insertText('L',2)); b=b.apply(b.tr.insertText('R',4));
  const remote=sendableSteps(b);
  a=a.apply(receiveTransaction(a,remote.steps,remote.steps.map(()=>remote.clientID)));
  check(a.doc.textContent,'aLbcRd','local step rebased over actual collab receive');
  check(sendableSteps(a).steps.length,1,'rebased local step remains sendable');
  api.undo(a,tr=>a=a.apply(tr));check(a.doc.textContent,'abcRd','history undo after collab rebase');
  check(sendableSteps(a).steps.length,2,'undo remains an outgoing collaborative edit');
  console.log('UPSTREAM_HISTORY normal_undo remote_mapping collab_rebase selective_api_absent');
}
