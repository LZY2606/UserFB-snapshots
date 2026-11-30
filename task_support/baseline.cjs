const assert=require('node:assert/strict');
const Cea708Stream=require('../lib/m2ts/caption-stream').Cea708Stream;
function pkt(s,pts,cmd){
  const rest=[0x20|cmd.length,...cmd];
  if((1+rest.length)%2) rest.push(0);
  const data=[(1+rest.length)/2,...rest];
  for(let i=0;i<data.length;i+=2) s.push({type:i?2:3,pts,ccData:data[i]*256+data[i+1]});
}
const s=new Cea708Stream();
const list=[];
s.on('data',c=>list.push(c));

pkt(s,9000,[0x98,0x20,0,0,0,18,0,65]);
pkt(s,18000,[0x8a,1]);
pkt(s,27000,[]);
assert.equal(list.length,1);
assert.equal(list[0].text,'A');
assert.equal(list[0].endPts,18000);
console.log('CEA708_BASELINE cues='+list.length+' text='+list[0].text+' end='+list[0].endPts);
