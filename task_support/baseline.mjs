import assert from 'node:assert/strict';
import {browser} from './browser.mjs';
import {manual} from './fixture.mjs';
const b=await browser();
try{
  await b.open(new URL('../index.html',import.meta.url).href);
  const encoded=manual().toString('base64');
  const info=await b.evaluate(`(async()=>{
    const bytes=Uint8Array.from(atob(${JSON.stringify(encoded)}),c=>c.charCodeAt(0));
    await importFiles([new File([bytes],'manual.epub',{type:'application/epub+zip'})]);
    const rows=await DB.all(),rec=rows.find(x=>x.title==='Offline Manual');
    if(!rec)throw Error('import did not persist book');
    await openBook(rec.id);
    return {title:R.book.meta.title,spine:R.book.spine.map(x=>x.href),toc:R.book.toc.length,
      index:R.spineIndex,text:$('#page').contentDocument.body.textContent,
      cross:$('#page').contentDocument.querySelector('#cross').getAttribute('data-jump'),
      local:$('#page').contentDocument.querySelector('#local').getAttribute('data-jump'),
      image:$('#page').contentDocument.querySelector('img').getAttribute('src'),
      editor:typeof getChapterPlan};
  })()`);
  assert.equal(info.title,'Offline Manual');assert.deepEqual(info.spine,['OPS/text/a.xhtml','OPS/text/b.xhtml']);
  assert.equal(info.toc,3);assert.equal(info.index,0);assert.match(info.text,/Installation warning/);
  assert.equal(info.cross,'OPS/text/b.xhtml');assert.equal(info.local,null);assert.match(info.image,/^data:image\/svg\+xml/);
  assert.equal(info.editor,'undefined');
  await b.evaluate(`$('#page').contentDocument.querySelector('#plain').click()`);
  let current;
  for(let n=0;n<100;n++){
    current=await b.evaluate(`({index:R.spineIndex,text:$('#page').contentDocument.body.textContent})`);
    if(current.index===1&&current.text.includes('Operation warning'))break;
    await new Promise(r=>setTimeout(r,50));
  }
  assert.equal(current.index,1);assert.match(current.text,/Operation warning/);
  console.log('BASELINE_OK import=1 spine=2 toc=3 rendered=2 plain-link=1 image=data-url');
  console.log('CAPABILITY_GAP fragment-dropped=true local-fragment-unrouted=true chapter-editor=absent');
}finally{await b.close()}
