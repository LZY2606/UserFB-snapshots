import assert from 'node:assert/strict';
import {browser,runtime} from './browser.mjs';
const code=await runtime(),b=await browser();
try {
 const page=await b.newPage();
 await page.setContent('<html><body><main></main></body></html>');
 await page.addScriptTag({content:code});
 const got=await page.evaluate(async()=>{
   const html='<h1 id="title">Manual</h1><a class="ref" href="#last">Last</a><table id="table"><thead><tr><th id="heading">Repeated heading</th></tr></thead><tbody>'+Array.from({length:36},(_,i)=>'<tr><td id="row'+i+'">row '+i+' '+('content '.repeat(8))+'</td></tr>').join('')+'</tbody></table><p id="last">End</p>';
   const p=new Paged.Previewer();
   const flow=await p.preview(html,[{'http://local/print.css':'@page {size:300px 320px;margin:20px} body{font:14px Arial} td{height:28px} .ref::after {content:target-counter(attr(href),page)}'}],document.querySelector('main'));
   const pages=[...document.querySelectorAll('.pagedjs_page')];
   const target=document.querySelector('#last');
   return {pages:pages.length,flowPages:flow.total,rows:document.querySelectorAll('tbody tr').length,headers:document.querySelectorAll('thead').length,lastPage:pages.findIndex(x=>x.contains(target))+1,sourceAPI:typeof p.locateSource,reverseAPI:typeof p.sourcePosition,text:target.textContent,referenceMarked:[...document.querySelector('.ref').attributes].some(x=>x.name.startsWith('data-target-counter-'))};
 });
 assert.equal(got.pages,got.flowPages);assert.ok(got.pages>=4);assert.ok(got.rows>=36);assert.ok(got.headers>=2);assert.equal(got.lastPage,got.pages);assert.equal(got.text,'End');assert.equal(got.sourceAPI,'undefined');assert.equal(got.reverseAPI,'undefined');
 console.log('PAGINATION_BASELINE',JSON.stringify(got));
}finally{await b.close();}
