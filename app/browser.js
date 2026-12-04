import {createAppInstance,rows} from './session.js';
import {createPreview} from './preview.js';

const i18n=await createAppInstance();
const preview=createPreview(i18n,rows);
const out=document.querySelector('#preview');

// Where a call took its message from: the plain fields stay `—` when nothing was found.
const sourceLine=(node)=>[
 node.usedLng===null?'lng —':`lng ${node.usedLng}`,
 node.usedNS===null?'ns —':`ns ${node.usedNS}`,
 node.exactUsedKey===null?'key —':`key ${node.exactUsedKey}`,
 node.count===null?'count —':`count ${node.count}`,
].join(' · ');

function traceNode(node){
 const details=document.createElement('details');
 const summary=document.createElement('summary');
 summary.textContent=`${node.key} — ${sourceLine(node)}`;
 details.append(summary);
 const text=document.createElement('pre');
 text.textContent=node.text;
 details.append(text);
 if(node.children.length){
  const children=document.createElement('div');
  children.className='children';
  node.children.forEach(child=>children.append(traceNode(child)));
  details.append(children);
 }
 return details;
}

function rowView(row,changed){
 const rowEl=document.createElement('article');
 rowEl.dataset.id=row.id;
 if(changed) rowEl.className='changed';
 const title=document.createElement('h3');
 title.textContent=changed?`${row.id} · 重算`:`${row.id}`;
 const text=document.createElement('pre');
 text.className='text';
 text.textContent=row.text;
 rowEl.append(title,text);
 if(row.trace) rowEl.append(traceNode(row.trace));
 return rowEl;
}

function show(changedIds=[]){
 const changed=new Set(changedIds);
 out.replaceChildren(...preview.snapshot().map(row=>rowView(row,changed.has(row.id))));
}

show();
document.querySelector('form').addEventListener('submit',e=>{
 e.preventDefault();
 const x=Object.fromEntries(new FormData(e.target));
 show(preview.edit({lng:x.lng,ns:x.ns,key:x.key,value:x.value}).changed);
});
