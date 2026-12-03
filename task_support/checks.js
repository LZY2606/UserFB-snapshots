import AutoComplete from '../src/autoComplete.js';
const report=document.querySelector('#report');
let count=0; const lines=[];
function assert(ok,message){if(!ok)throw Error(message);count++;}
const tick=()=>new Promise(r=>setTimeout(r,10));
const make=(options={})=>{const input=document.createElement('input');document.querySelector('main').append(input);return new AutoComplete({selector:()=>input,data:{src:['Red','Green','Blue']},resultItem:{selected:'active'},...options});};
async function baseline(){
 const ctx=make();ctx.input.focus();ctx.input.value='re';ctx.input.dispatchEvent(new InputEvent('input',{bubbles:true}));await tick();
 assert(ctx.feedback.results.length===2,'production search must return Red and Green');
 assert(ctx.list.children.length===2&&ctx.isOpen,'production render must show two rows');
 ctx.input.dispatchEvent(new KeyboardEvent('keydown',{key:'ArrowDown',keyCode:40,bubbles:true}));
 assert(ctx.cursor===0,'ArrowDown must choose first result');
 assert(document.getElementById(ctx.input.getAttribute('aria-activedescendant'))===ctx.list.children[0],'active descendant must be rendered option');
 let selected;ctx.input.addEventListener('selection',e=>selected=e.detail.selection.value);
 ctx.input.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',keyCode:13,bubbles:true,cancelable:true}));
 assert(selected==='Red'&&!ctx.isOpen,'Enter must confirm Red and close');
 ctx.start('bl');await tick();ctx.list.children[0].dispatchEvent(new MouseEvent('click',{bubbles:true}));
 assert(selected==='Blue','mouse click must use real selection event');
 ctx.unInit();assert(!ctx.input.closest('.autoComplete_wrapper'),'unInit must unwrap input');
 const pending=[];const asyncCtx=make({data:{cache:false,src:q=>new Promise(r=>pending.push({q,r}))}});
 asyncCtx.start('old');asyncCtx.start('new');await tick();
 pending[1].r(['new-result']);await tick();assert(asyncCtx.feedback.query==='new','newer promise resolves first');
 pending[0].r(['old-result']);await tick();
 assert(asyncCtx.feedback.query==='old'&&asyncCtx.list.textContent.includes('old-result'),'upstream gap witness: late old response is published');
 assert(!('currentGroup' in asyncCtx)&&typeof asyncCtx.leaveGroup==='undefined','group scope API is absent upstream');
 asyncCtx.unInit();lines.push('BASELINE production search=2 keyboard=Red mouse=Blue async-gap=old scope-api=absent');
}
async function consumer(){
 const calls=[],groups=[{kind:'group',id:'h',label:'Hardware'},{kind:'group',id:'s',label:'Hardware'}];
 const ctx=make({grouping:true,threshold:0,data:{cache:false,keys:['label'],src:(q,scope)=>{calls.push({q,scope});return scope?.groupId?[{kind:'item',id:'keyboard',label:'Keyboard'}]:groups;}}});
 let selections=0;ctx.input.addEventListener('selection',()=>selections++);
 ctx.start('');await tick();assert(ctx.list.children.length===2,'consumer root groups');
 ctx.select(1);await tick();assert(ctx.currentGroup==='s','consumer duplicate-label group identity');
 assert(selections===0,'consumer group does not emit selection');
 assert(calls.at(-1).scope.groupId==='s'&&calls.at(-1).q==='','consumer source receives selected scope');
 assert(ctx.list.textContent.includes('Keyboard'),'consumer group leaf rendered');
 ctx.leaveGroup();await tick();assert(ctx.currentGroup===null,'consumer return to root');
 assert(ctx.cursor===1,'consumer focus restores by group id');ctx.unInit();
 lines.push('CONSUMER grouped scope enter/leave passed');
}
try{
 if(new URL(location.href).searchParams.get('mode')==='baseline')await baseline();
 else {
  const tests=await import('../tests/grouped.test.js');if(typeof tests.run!=='function')throw Error('export async run is required');
  const before=count;await tests.run({AutoComplete,assert,document});if(count-before<12)throw Error('at least twelve assertions are required');
  await consumer();lines.push('TARGET assertions='+count);
 }
 report.dataset.state='pass';report.textContent=lines.join('\n');
}catch(e){report.dataset.state='fail';report.textContent=String(e.stack||e);}
