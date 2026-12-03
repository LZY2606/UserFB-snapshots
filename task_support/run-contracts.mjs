import baseAssert from 'node:assert/strict';
const file = new URL('./contracts.mjs', import.meta.url);
const mod = await import(file.href);
if (typeof mod.default !== 'function') throw new Error('contracts.mjs must default-export a test function');
let calls = 0;
const methods = new Set(['ok','equal','notEqual','strictEqual','notStrictEqual','deepEqual','notDeepEqual','deepStrictEqual','notDeepStrictEqual','throws','doesNotThrow','rejects','doesNotReject','match','doesNotMatch','ifError','fail']);
const assert = new Proxy(baseAssert, {
 apply(fn, receiver, args) { calls++; return Reflect.apply(fn, receiver, args); },
 get(fn, key) { const value=Reflect.get(fn,key); return methods.has(key) ? (...args)=>{calls++;return Reflect.apply(value,fn,args)} : value; }
});
await mod.default({assert,check:(condition,message)=>assert.ok(condition,message)});
if (calls === 0) throw new Error('No assertions executed; empty or all-skipped contracts are not a successful run');
console.log(`CONTRACT_OK assertions=${calls}`);
