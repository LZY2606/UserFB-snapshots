export async function run({model,check}){
 const {Schema,Slice,Fragment,ReplaceError}=model;
 const schema=new Schema({nodes:{doc:{content:'block+'},paragraph:{content:'text*',group:'block'},callout:{content:'title paragraph+',group:'block'},title:{content:'text*'},text:{}},marks:{strong:{}}});
 const t=s=>schema.text(s), p=s=>schema.nodes.paragraph.create(null,s?t(s):null);
 const doc=schema.nodes.doc.create(null,[p('甲丙')]);
 check(doc.replace(2,2,new Slice(Fragment.from(t('乙')),0,0)).textContent,'甲乙丙','strict normal replace');
 const raw=schema.nodes.callout.create(null,[p('乙')]);
 const slice=new Slice(Fragment.from(raw),1,1);
 check(slice.size,3,'open size excludes shell tokens');
 let error;try{doc.replace(0,0,slice)}catch(e){error=e}
 check(error instanceof ReplaceError,true,'strict replacement does not close open shell');
 check(error.message,'Inserted content deeper than insertion position','real failure witness');
 const fill=schema.nodes.callout.contentMatch.fillBefore(raw.content,true);
 check(fill.toJSON(),[{type:'title'}],'local automaton supplies title');
 const closed=schema.nodes.callout.createAndFill(null,raw.content);
 check(closed.toJSON(),{type:'callout',content:[{type:'title'},{type:'paragraph',content:[{type:'text',text:'乙'}]}]},'single closed shell baseline');
 const repaired=doc.replace(0,0,new Slice(Fragment.from(closed),0,0));repaired.check();
 check(repaired.childCount,2,'manually closed slice can be replaced');
 check(doc.textContent,'甲丙','original document immutable');
 check(slice.openStart,1,'original slice immutable');
 const cut=doc.slice(1,2,true);check(cut.openStart,1,'real extraction records open parent');
 check(cut.content.textBetween(0,cut.content.size),'甲','source text retained');
 check(typeof doc.planPaste,'function','integrated planning API is available while strict replace stays unchanged');
 console.log('BASELINE_PASTE_OK assertions=12; existing local fill is not target planning');
}
