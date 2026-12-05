import assert from 'node:assert/strict';
const {find}=await import('../packages/linkifyjs/src/linkify.mjs');const links=find('See https://example.org/a and person@example.org.');assert.equal(links.length,2);assert.equal(links[0].href,'https://example.org/a');assert.equal(links[1].type,'email');
console.log('PRODUCTION_BASELINE_OK');
