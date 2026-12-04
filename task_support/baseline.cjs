'use strict';
const assert=require('node:assert/strict');
const {JSDOM}=require('./node_modules/jsdom');
const {buildSync}=require('./node_modules/esbuild');
const fs=require('node:fs');
const bundle=buildSync({entryPoints:['index.js'],bundle:true,write:false,format:'iife',globalName:'Slideout',platform:'browser'}).outputFiles[0].text;
const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
async function until(fn){for(let i=0;i<100;i++){if(fn())return;await wait(10);}throw new Error('Timed out waiting for normal slideout event');}
async function check(side){
 const dom=new JSDOM('<script></script><nav id="menu">Contents</nav><main id="panel"><input value="read">Article</main>',{runScripts:'outside-only'});
 const w=dom.window;
 try{
  const style=w.document.createElement('style');style.textContent=fs.readFileSync('index.css','utf8');w.document.head.appendChild(style);w.eval(bundle+';window.__Slideout=Slideout;');
  const panel=w.document.querySelector('#panel'),menu=w.document.querySelector('#menu');
  const s=new w.__Slideout({panel,menu,side,duration:20,padding:180,touch:false});const events=[];
  for(const name of ['beforeopen','open','beforeclose','close'])s.on(name,()=>events.push(name));
  assert.equal(w.getComputedStyle(menu).display,'none');assert.equal(s.isOpen(),false);
  assert.equal(s.open(),s);assert.equal(s.isOpen(),true);const offset=side==='left'?180:-180;
  assert.equal(s._currentOffsetX,offset);assert.equal(panel.style.transform,`translateX(${offset}px)`);assert.equal(w.getComputedStyle(menu).display,'block');assert.equal(w.getComputedStyle(w.document.documentElement).overflow,'hidden');
  await until(()=>events.includes('open'));assert.equal(panel.style.transition,'');
  assert.equal(s.close(),s);assert.equal(s.isOpen(),false);await until(()=>events.includes('close'));
  assert.equal(panel.style.transform,'');assert.equal(w.document.documentElement.classList.contains('slideout-open'),false);assert.equal(w.getComputedStyle(menu).display,'none');
  assert.deepEqual(events,['beforeopen','open','beforeclose','close']);s.destroy();
  console.log(`SLIDEOUT_BASELINE side=${side} openOffset=${offset} menu=visible-then-hidden closeTransform=empty events=beforeopen,open,beforeclose,close`);
 }finally{w.close();}
}
(async()=>{for(const side of ['left','right'])await check(side);})().catch(e=>{console.error(e);process.exitCode=1;});
