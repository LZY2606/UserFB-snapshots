import assert from 'node:assert/strict';
const {LRUCache}=await import('../src/core/lru_cache.js');const c=new LRUCache(2,x=>x);c.put('a',{v:1});c.put('b',{v:2});assert.equal(c.get('a').v,1);c.put('c',{v:3});assert.equal(c.get('b'),undefined);assert.equal(c.get('a').v,1);
console.log('PRODUCTION_BASELINE_OK');
