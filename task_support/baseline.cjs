const assert=require('node:assert/strict');
const {load}=require('./platform.cjs');
const tick=()=>new Promise(r=>setImmediate(r));
async function main(){
 const c=load(),p=c.pskl,M=p.model;
 const f=new M.Frame(2,2);f.setPixel(0,0,0xff0000ff);
 const l=M.Layer.fromFrames('Ink',[f,new M.Frame(2,2)]),b=M.Layer.fromFrames('BG',[new M.Frame(2,2),new M.Frame(2,2)]);
 const doc=M.Piskel.fromLayers([l,b],12,new M.piskel.Descriptor('Sprite',''));
 const raw=new p.controller.piskel.PiskelController(doc),pub=new p.controller.piskel.PublicPiskelController(raw);p.app.piskelController=pub;pub.init();
 const h=new p.service.HistoryService(pub);h.init();
 pub.duplicateFrameAt(0);assert.equal(raw.getFrameCount(),3);assert.equal(b.size(),3);assert.equal(raw.currentFrameIndex,1);
 const copy=l.getFrameAt(0);assert.notEqual(f,copy);copy.setPixel(0,0,0xffff0000);assert.equal(f.getPixel(0,0),0xff0000ff);
 const cache=new M.frame.CachedFrameProcessor();let count=0;cache.setFrameProcessor(frame=>{count++;return frame.getPixel(0,0);});assert.equal(cache.get(copy),0xffff0000);copy.setPixel(0,0,0xff00ff00);assert.equal(cache.get(copy),0xff00ff00);assert.equal(count,2);
 const pen=new p.tools.drawing.SimplePen();pen.replay(copy,{pixels:[{col:1,row:1,color:0xff112233}]});assert.equal(copy.getPixel(1,1),0xff112233);
 const S=p.utils.serialization;const serialized=S.Serializer.serialize(doc);
 const decoded=await new Promise((res,rej)=>S.Deserializer.deserialize(JSON.parse(serialized),res,rej));assert.equal(decoded.getLayerAt(0).getFrameAt(0).getPixel(1,1),0xff112233);assert.equal(decoded.getLayerAt(0).getFrameAt(1).getPixel(0,0),0xff0000ff);
 const packed=S.arraybuffer.ArrayBufferSerializer.serialize(doc);const unpacked=await new Promise(res=>S.arraybuffer.ArrayBufferDeserializer.deserialize(packed,res));assert.equal(unpacked.getLayerAt(0).getFrameAt(0).getPixel(1,1),0xff112233);
 // Actual default snapshot + actual public-controller command replay.
 h.lastLoadState=-1;h.undo();await tick();assert.equal(raw.getFrameCount(),2);h.lastLoadState=-1;h.redo();await tick();assert.equal(raw.getFrameCount(),3);assert.equal(raw.currentFrameIndex,1);assert.equal(raw.getLayerAt(0).getFrameAt(1).getPixel(0,0),0xff0000ff);
 console.log('BASELINE_OK independent-copy=3 png-roundtrip=4279312947 history-replay=3');
}
if(require.main===module)main().catch(e=>{console.error(e);process.exitCode=1;});module.exports=main;
