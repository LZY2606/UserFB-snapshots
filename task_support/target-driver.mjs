import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const cases=(await import(pathToFileURL(process.argv[2]).href)).default;
assert.ok(Array.isArray(cases)&&cases.length>=6,'Export >=6 named cases as default array');
const names=new Set();let total=0;
for(const c of cases){assert.ok(c&&typeof c.name==='string'&&!names.has(c.name)&&typeof c.run==='function');names.add(c.name);let checks=0;
 const check=(actual,expected)=>{assert.deepStrictEqual(actual,expected);checks++;};
 await c.run(check);assert.ok(checks>=3,c.name+': at least 3 executed comparisons');total+=checks;console.log('PASS',c.name,checks);
}
console.log('TARGET_OK',cases.length,total);
