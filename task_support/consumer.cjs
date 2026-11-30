const assert=require('node:assert/strict');
const Cea708Stream=require('../lib/m2ts/caption-stream').Cea708Stream;
function pkt(s,pts,cmd,service=1){
  const rest=[(service<<5)|cmd.length,...cmd];
  if((1+rest.length)%2) rest.push(0);
  const data=[(1+rest.length)/2,...rest];
  for(let i=0;i<data.length;i+=2) s.push({type:i?2:3,pts,ccData:data[i]*256+data[i+1]});
}
const define=c=>[0x98,0x20,0,0,0,18,0,c.charCodeAt(0)];
function collect(){
  const s=new Cea708Stream(), list=[];
  s.on('data',c=>list.push(c));
  return {s,list};
}
{
  const {s,list}=collect();
  pkt(s,9000,define('A'));
  pkt(s,10000,define('B'),2);
  pkt(s,17000,[0x8d,2,0x8a,1]);
  pkt(s,18000,[0x8a,1],2);
  pkt(s,19000,[]);
  s.advanceTo(34999);
  assert.deepEqual(list.map(x=>[x.stream,x.text,x.endPts]),[['cc708_2','B',18000]]);
  s.advanceTo(35000);
  assert.deepEqual(list.map(x=>[x.stream,x.text,x.endPts]),[['cc708_2','B',18000],['cc708_1','A',35000]]);
}
{
  const {s,list}=collect();
  pkt(s,9000,define('C'));
  // 0x8e is pen attributes data here, not a delay-cancel opcode.
  pkt(s,10000,[0x8d,5,0x90,0x8e,0x02,0x8a,1]);
  pkt(s,11000,[]);
  s.advanceTo(13000);
  assert.equal(list.length,0);
  pkt(s,20000,[0x8e]);
  pkt(s,21000,[]);
  s.advanceTo(22000);
  assert.deepEqual(list.map(x=>[x.text,x.endPts]),[['C',20000]]);
  s.advanceTo(80000);
  assert.equal(list.length,1);
}
{
  const {s,list}=collect();
  pkt(s,1000,define('D'));
  pkt(s,9000,[0x8d,1,0x8d,2,0x8a,1]);
  pkt(s,10000,[]);
  s.advanceTo(35999);
  assert.equal(list.length,0);
  s.advanceTo(36000);
  assert.deepEqual(list.map(x=>[x.text,x.endPts]),[['D',36000]]);
}
console.log('CEA_DELAY_OK pts=1 two_services=1 real_dlc=1 nested=1');
