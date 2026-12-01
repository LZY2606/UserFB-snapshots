import assert from 'node:assert/strict';
import iso from '../index.js';
const field=iso.marchingTetrahedra([3,3,3], (x)=>x-0.5, [[0,0,0],[3,3,3]]);
assert(field.positions.length>0 && field.cells.length>0);
for (const position of field.positions) assert(Math.abs(position[0]-0.5)<1e-8);
const xs=new Set(field.positions.map((p)=>p[0]));
console.log('BASELINE Isosurface triangles='+field.cells.length+' x='+[...xs][0]);
