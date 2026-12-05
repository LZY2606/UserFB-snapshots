import assert from 'node:assert/strict';
const {createDateParser,createDateFormatter}=await import('../src/utils/dates.ts');const date=createDateParser({})('2026-12-01','Y-m-d');assert.equal(date.getFullYear(),2026);assert.equal(date.getMonth(),11);assert.equal(createDateFormatter({})(date,'Y-m-d'),'2026-12-01');
console.log('PRODUCTION_BASELINE_OK');
