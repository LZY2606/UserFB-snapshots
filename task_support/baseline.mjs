import assert from 'node:assert/strict';
const {deepMap,getKey}=await import('../deep-map/index.js');const s=deepMap({items:[{price:3},{price:8}]});const seen=[];s.listen((v,old,key)=>seen.push(key));s.setKey('items[0].price',7);assert.equal(getKey(s,'items[0].price'),7);assert.equal(s.get().items[1].price,8);assert.equal(seen.length,1);console.log('PRODUCTION_BASELINE_OK');
