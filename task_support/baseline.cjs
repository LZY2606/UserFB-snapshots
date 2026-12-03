const assert=require('node:assert/strict');
module.exports=function baseline(M){
 const t=new M.Timeline();t._options={...t._options,min:0,max:100,snapEnabled:true,snapStep:5};
 assert.equal(t.snapVal(12),10);assert.equal(t.snapVal(14),15);
 const group={style:{}};const row={min:0,max:100,keyframes:[{val:10,group},{val:18,group},{val:30,group:{style:{}}}]};
 t._model={rows:[row]};let events=0;t.on(M.TimelineEvents.KeyframeChanged,()=>events++);
 const elements=row.keyframes.slice(0,2).map(k=>({keyframe:k,row,val:k.val,startedVal:k.val,prevVal:k.val,type:M.TimelineElementType.Keyframe}));
 assert.equal(t._moveElements(15,elements),15);assert.deepEqual(row.keyframes.map(k=>k.val),[25,33,30]);assert.equal(events,2);
 assert.equal(t._moveElements(100,elements),67);assert.deepEqual(row.keyframes.map(k=>k.val),[92,100,30]);
 t._preventDrag({elements,prevPoint:null},{val:100,prevVal:0},true);assert.deepEqual(row.keyframes.map(k=>k.val),[10,18,30]);
 console.log('BASELINE_OK grid=10,15 move=25,33 bound=92,100 rollback=10,18');
 console.log('SOURCE_GAP interval collision/ripple and segment history are absent from original sources');
};
