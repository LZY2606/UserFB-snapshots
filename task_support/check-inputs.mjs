import fs from 'node:fs';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
const data=JSON.parse(fs.readFileSync('materials/cases.json','utf8'));
assert.equal(data.schema,1);assert.ok(data.cases.length>=3);
assert.equal(new Set(data.cases.map(x=>x.name)).size,data.cases.length);
for(const c of data.cases){assert.equal(typeof c.input,'object');assert.ok(c.expected.length>0);}
assert.ok(fs.readFileSync('materials/requirements.md','utf8').length>120);
const inputs=JSON.parse(fs.readFileSync('materials/manifest.json','utf8'));
for(const entry of inputs){
 const bytes=fs.readFileSync(entry.path);
 assert.equal(createHash('sha256').update(bytes).digest('hex'),entry.sha256,entry.path);
 if(entry.path.endsWith('.json'))JSON.parse(bytes.toString('utf8'));
}
console.log(`INPUT_MATERIALS_OK cases=${data.cases.length} files=${inputs.length}`);
