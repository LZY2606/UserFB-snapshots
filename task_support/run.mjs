import assert from 'node:assert/strict';
import {access} from 'node:fs/promises';
import {host} from './host.mjs';
host();
const {default:MindElixir,E}=await import('../src/index.js');
let assertions=0;
function check(actual,expected,message){assert.deepStrictEqual(actual,expected,message);assertions++}
const mode=process.argv[2];assert.ok(['baseline','target'].includes(mode),'choose baseline or target');
const filename=mode==='baseline'?'./baseline.mjs':'./draft-target.mjs';
await access(new URL(filename,import.meta.url));
const suite=await import(filename);assert.equal(typeof suite.run,'function','suite must export run');
await suite.run({MindElixir,E,document,check});
assert.ok(assertions >= (mode==='target'?18:16),'suite must execute check assertions');
console.log('SUITE_OK mode='+mode+' assertions='+assertions);
