import assert from 'node:assert/strict';
const {default:autoAnimate}=await import('../src/index.ts');const el={children:[]};const c=autoAnimate(el);assert.equal(c.parent,el);assert.equal(c.isEnabled(),false);c.enable();assert.equal(c.isEnabled(),true);c.disable();assert.equal(c.isEnabled(),false);c.destroy();
console.log('PRODUCTION_BASELINE_OK');
