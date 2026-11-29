import { AsyncLocalStorage } from 'node:async_hooks';
import assert from 'node:assert/strict';
const context=new AsyncLocalStorage();const rows=[];
export async function group(name,fn){
  if(typeof name!=='string'||typeof fn!=='function'||rows.some(x=>x.name===name))throw Error('invalid/duplicate test group');
  const row={name,checks:0,complete:false};rows.push(row);
  await context.run(row,async()=>{await fn()});
  assert(row.checks>0,`group ${name} contains no checks`);row.complete=true;
  console.log(`GROUP ${name} checks=${row.checks} COMPLETE`);
}
export function check(value,message='check failed'){
  const row=context.getStore();assert(row,'check outside group');row.checks++;
  assert(value,message);
}
export function report(){
  const wanted=['instances','isolation','async_snapshot'];
  assert(rows.length===wanted.length&&wanted.every(n=>rows.some(r=>r.name===n&&r.complete&&r.checks>0)),'missing or incomplete required groups');
  console.log('TARGET_COMPLETE groups=3');
}
