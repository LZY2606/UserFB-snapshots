import assert from 'node:assert/strict';import m from '../mustache.js';
assert.equal(m.render('{{#rows}}{{>row}}{{/rows}}',{rows:[{name:'<A>'},{name:'B'}]},{row:'{{name}};'}),'&lt;A&gt;;B;');
assert.equal(m.renderTrace,undefined);assert.ok(m.parse('{{x}}')[0][2]===0);console.log('MUSTACHE_SOURCE_BASELINE_OK');
