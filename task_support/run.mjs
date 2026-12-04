import fs from 'node:fs/promises';
import assertBase from 'node:assert/strict';
import {Window} from '../node_modules/happy-dom/lib/index.js';
const mode=process.argv[2]||'target';
if(!['baseline','target'].includes(mode))throw Error('mode must be baseline or target');
const window=new Window({url:'http://localhost/',settings:{disableJavaScriptEvaluation:false}});
let assertions=0;
const assert=(ok,message)=>{assertions++;assertBase.ok(ok,message)};
assert.equal=(a,b,m)=>{assertions++;assertBase.equal(a,b,m)};
assert.deepEqual=(a,b,m)=>{assertions++;assertBase.deepEqual(JSON.parse(JSON.stringify(a)),JSON.parse(JSON.stringify(b)),m)};
try{
  window.document.body.innerHTML='<div data-editable data-name="body"><p><b>red</b> <i>blue</i></p><p><a href="/x">green</a></p></div><div data-editable data-name="summary"><p>Other region.</p></div>';
  window.eval(await fs.readFile(new URL('../build/content-tools.js',import.meta.url),'utf8'));
  const {ContentTools,ContentEdit,ContentSelect,HTMLString}=window;
  const editor=ContentTools.EditorApp.get();editor.init('[data-editable]','data-name');editor.start();editor.history.stopWatching();
  const suite=await import(mode==='baseline'?'./baseline.mjs':'./target.test.mjs');
  const names=mode==='baseline'?['production']:['captures','paragraphs','history','panel'];
  const checks=[];
  for(const name of names){
    assertBase.equal(typeof suite[name],'function','missing check '+name);
    const before=assertions;
    await suite[name]({assert,window,document:window.document,editor,ContentTools,ContentEdit,ContentSelect,HTMLString});
    assertBase.ok(assertions-before>=3,'empty check '+name);
    checks.push({name,assertions:assertions-before});
  }
  console.log(JSON.stringify({status:'ok',environment:'happy-dom',checks}));
  console.log(mode==='baseline'?'PRODUCTION_SPLIT_HISTORY_OK':'DOCUMENT_REPLACE_OK');
}finally{await window.happyDOM.abort();await window.close();}
