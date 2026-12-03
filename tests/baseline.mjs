export async function run(check) {
 Object.defineProperty(navigator,'userAgent',{configurable:true,value:'Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X)'});
 const {default:NodeEasyMarker}=await import('../src/node_easy_marker.js');
 const {EventType}=await import('../src/lib/touch_event.js');
 const fixture=document.getElementById('fixture');
 fixture.innerHTML='<div id="scroll" style="height:120px;overflow:auto;width:340px"><div id="body" style="font:20px/30px monospace;padding:10px"><p>abcdefghij</p>'+Array.from({length:20},(_,i)=>'<p>Paragraph '+i+' more readable text.</p>').join('')+'</div></div>';
 const scroll=document.getElementById('scroll'),body=document.getElementById('body'),text=body.firstChild.firstChild;
 const marker=new NodeEasyMarker();marker.create(body,scroll);
 check(marker.container===body && marker.scrollContainer===scroll,'real marker create');
 marker.setSelection({anchorNode:text,anchorOffset:1,focusNode:text,focusOffset:5});
 check(marker.getSelectText()==='bcde','production text selection extraction');
 check(marker.textNode.start.offset===1 && marker.textNode.end.offset===5,'production endpoints');
 const range=document.createRange();range.setStart(text,1);range.setEnd(text,5);
 check(range.toString()==='bcde','real DOM Range text (no layout claim)');
 let moves=0;marker.touchEvent.registerEvent(EventType.TOUCH_MOVE,()=>moves++);
 function fire(points){const touches=points.map(([id,x])=>new Touch({identifier:id,target:body,clientX:x,clientY:45}));body.dispatchEvent(new TouchEvent('touchmove',{bubbles:true,cancelable:true,touches,changedTouches:touches,targetTouches:touches}));}
 fire([[7,30],[9,100]]);check(moves===0,'upstream multi-touch moves are ignored');
 fire([[7,30]]);check(moves===1,'ordinary one-touch routing still dispatches');
 check(body.querySelectorAll('p').length===21,'long text DOM fixture is populated');
 scroll.scrollTop=60;check(scroll.scrollTop===60,'DOM scrollTop state is retained (no layout claim)');
 marker.destroy();check(marker.container===null,'destroy production instance');
}
