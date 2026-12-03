const fs=require('node:fs'),path=require('node:path'),assert=require('node:assert/strict');
const {build,root}=require('./build.cjs');const M=build();require('./baseline.cjs')(M);
const mode=process.argv[2];assert(['baseline','target'].includes(mode),'baseline or target required');
if(mode==='target'){
 const file=path.join(root,'tests/segments.target.cjs');assert(fs.existsSync(file),'missing tests/segments.target.cjs');
 require(file);require('./check.cjs').finish(['ripple','snap','history','interaction']);
 const t=new M.Timeline(),groups=['A','B','C','D'].map(id=>({style:{},segment:{id}}));
 const ranges=[[0,8],[12,15],[20,24],[25,30]];
 t._model={rows:[{keyframes:ranges.flatMap((r,i)=>r.map(val=>({val,group:groups[i]})))}]};
 t.enableSegmentEditing({snapPixels:0});t.setSegmentSelection(['A','B']);t.beginSegmentDrag('A');
 assert.equal(t.previewSegmentDrag(15).blocked,false);t.endSegmentDrag();
 assert.deepEqual(t.segmentSnapshot().segments.map(x=>[x.id,x.start,x.end]),[['A',15,23],['B',27,30],['C',23,27],['D',30,35]]);
 assert.equal(t.undoSegmentEdit(),true);assert.deepEqual(t.segmentSnapshot().segments.map(x=>[x.start,x.end]),ranges);
 const html=fs.readFileSync(path.join(root,'examples/segments.html'),'utf8');assert(html.includes('enableSegmentEditing')&&html.includes('undoSegmentEdit')&&html.includes('timeline.js'),'example must use component');
 console.log('TARGET_OK ripple snap history interaction');
}
