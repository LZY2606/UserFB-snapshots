export async function production({assert,editor,ContentEdit,ContentSelect,HTMLString}){
  editor.history.stopWatching();
  let region=editor.regions().body;
  const original=region.html();
  const p=region.children[0];
  assert.equal(p.content.text(),'red blue','production text');
  assert.equal(p.content.substring(0,3).html(),'<b>red</b>','HTMLString source formatting');
  const s=new HTMLString.String('A&amp;<b>B</b>');
  assert.equal(s.text(),'A&B','entity decoding');
  assert.equal(s.length(),3,'entity is one character in model');
  p.focus();p.selection(new ContentSelect.Range(4,4));
  editor.history._store();
  p._keyReturn({preventDefault(){},shiftKey:false});
  assert.equal(region.children.length,3,'real Enter created paragraph');
  assert.equal(region.children[0].content.text(),'red','first fragment');
  assert.equal(region.children[1].content.text(),'blue','second fragment');
  assert.equal(region.children[1].content.html(),'<i>blue</i>','format survives split');
  editor.history._store();
  editor.revertToSnapshot(editor.history.undo());
  region=editor.regions().body;
  assert.equal(region.children.length,2,'history restored paragraph tree');
  assert.equal(region.html(),original,'history restored HTML');
  assert.deepEqual(ContentEdit.Root.get().focused().selection().get(),[4,4],'history restored actual selection');
  assert.equal(typeof editor.replaceAcrossParagraphs,'function','cross-paragraph replacement API present');
  console.log('PRODUCTION_SPLIT_HISTORY_OK');
}
