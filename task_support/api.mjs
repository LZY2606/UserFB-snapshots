import assert from 'node:assert/strict';
import {Project,PreviewRenderer,CompositionClip} from '../src/index.js';
const child=new Project({fps:25,width:2,height:1}),ct=child.addTrack('video');
const leaf=ct.addVideo('memory',{startTime:0,inPoint:2,outPoint:5});
const p=new Project({fps:24,width:2,height:1});
const group=p.addTrack('video').addComposition(child.timeline,{startTime:1,inPoint:.5,outPoint:2.5,playbackRate:2,opacity:.5});
assert(group instanceof CompositionClip,'API_CLASS_REQUIRED');
assert(Number.isFinite(group.duration)&&Math.abs(group.duration-1)<1e-12,'API_DURATION_FINITE');
for(const x of [group.startTime,group.inPoint,group.outPoint,group.playbackRate,group.opacity])assert(Number.isFinite(x),'API_STATE_FINITE');
const copy=group.copy();assert(copy instanceof CompositionClip&&copy.childTimeline===child.timeline&&copy.id!==group.id,'API_COPY');
assert(Number.isFinite(copy.duration)&&Math.abs(copy.duration-1)<1e-12,'API_COPY_DURATION_FINITE');
const {head,tail}=group.split(1.5);
assert(Number.isFinite(head.duration)&&Number.isFinite(tail.duration)&&Math.abs(head.duration-.5)<1e-12&&Math.abs(tail.duration-.5)<1e-12,'API_SPLIT_FINITE');
const calls=[];const input=new Uint8ClampedArray([30,90,150,255,60,120,180,255]);
const r=new PreviewRenderer(p.timeline,{cpu:{width:2,height:1,readFrame(clip,time){calls.push([clip,time]);return {width:2,height:1,data:input}}}});
for(const [time,source]of [[1.25,3],[1.75,4]]){
 const frame=await r.getFrame(time);assert(Number.isFinite(frame.width)&&frame.width===2&&Number.isFinite(frame.height)&&frame.height===1,'API_DIMENSIONS_FINITE');
 assert(frame.data instanceof Uint8ClampedArray&&frame.data.length===8,'API_FRAME_STORAGE');
 assert.deepEqual([...frame.data],[30,90,150,128,60,120,180,128],'API_PIXELS');
 const call=calls.at(-1);assert(call[0]===leaf&&Number.isFinite(call[1])&&Math.abs(call[1]-source)<1e-12,'API_SOURCE_CLOCK_FINITE');
}
assert.equal(calls.length,2);assert.deepEqual([...input],[30,90,150,255,60,120,180,255]);
console.log('COMPOSITION_API_NORMAL finite=1 clock=1 pixels=1 split=1');
