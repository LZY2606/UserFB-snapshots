export async function run({api,load,check}) {
  
  const {Schema,Fragment} = load('prosemirror-model');
  const {EditorState} = load('prosemirror-state');
  const {history,undo,redo} = load('prosemirror-history');
  const schema=new Schema({nodes:{doc:{content:'block+'},paragraph:{content:'inline*',group:'block'},text:{group:'inline'},...api.tableNodes({tableGroup:'block',cellContent:'paragraph+',cellAttributes:{tag:{default:null,getFromDOM:()=>null,setDOMAttr:()=>{}}}})}});
  
  const cell = (text,attrs={}) => schema.nodes.table_cell.create(attrs,schema.nodes.paragraph.create(null,text?schema.text(text):null));
  const table=schema.nodes.table.create(null,['ABC','DEF'].map(row=>schema.nodes.table_row.create(null,[...row].map(t=>cell(t)))));
  
  let s=EditorState.create({schema,doc:schema.nodes.doc.create(null,[table]),plugins:[history()]});
  
  let map=api.TableMap.get(s.doc.firstChild);
  check([map.width,map.height],[3,2],'production TableMap dimensions');
  s=s.apply(s.tr.setSelection(new api.CellSelection(s.doc.resolve(1+map.map[0]),s.doc.resolve(1+map.map[1]))));
  check(api.mergeCells(s,tr=>s=s.apply(tr)),true,'public merge command');
  map=api.TableMap.get(s.doc.firstChild);
  check(map.map[0],map.map[1],'merged positions share the production cell');
  check(s.doc.firstChild.firstChild.firstChild.attrs.colspan,2,'merge creates colspan');
  check(s.doc.firstChild.firstChild.firstChild.textContent,'AB','rich paragraphs retained by merge');
  check(api.fixTables(s),undefined,'merged table needs no repair');
  api.__insertCells(s,tr=>s=s.apply(tr),1,{left:1,top:0,right:2,bottom:1},{width:1,height:1,rows:[Fragment.from(cell('P',{colwidth:[77],tag:'paste'}))]});
  map=api.TableMap.get(s.doc.firstChild);
  check([map.width,map.height],[3,2],'overwrite paste keeps grid size');
  check(s.doc.firstChild.firstChild.child(0).textContent,'AB','existing isolation keeps old content at left anchor');
  check(s.doc.firstChild.firstChild.child(1).textContent,'P','target fragment replaced');
  check(s.doc.firstChild.firstChild.child(1).attrs.colwidth,[77],'pasted width retained');
  check(s.doc.firstChild.child(1).textContent,'DEF','other row untouched');
  const repair=api.fixTables(s);check(Boolean(repair),true,'paste width requires existing normalization');
  s=s.apply(repair);check(Boolean(api.fixTables(s)),false,'width normalization reaches clean grid');
  check(typeof api.moveCellArea,'function','overlapping cell-area move command is exported');
  console.log('UPSTREAM_TABLE merge insertCells span_split clean_grid move_api_present');
}
