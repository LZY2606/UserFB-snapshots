import assert from 'node:assert/strict';
const {createMask}=await import('../packages/imask/src/index.ts');const m=createMask({mask:Number,scale:2,radix:'.',thousandsSeparator:','});m.resolve('1234.5');assert.equal(m.typedValue,1234.5);assert.equal(m.value,'1,234.5');m.typedValue=12;assert.equal(m.unmaskedValue,'12');
console.log('PRODUCTION_BASELINE_OK');
