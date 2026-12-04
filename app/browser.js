import {createAppInstance,rows} from './session.js';
import {renderRows,editResource} from './preview.js';
const i18n=await createAppInstance();
const out=document.querySelector('#preview');
function show(result){out.replaceChildren(...result.map(r=>{const pre=document.createElement('pre');pre.textContent=JSON.stringify(r,null,2);return pre;}));}
show(renderRows(i18n,rows));
document.querySelector('form').addEventListener('submit',e=>{e.preventDefault();const x=Object.fromEntries(new FormData(e.target));show(editResource(i18n,rows,x));});
