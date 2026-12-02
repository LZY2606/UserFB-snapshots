'use strict';
const assert=require('node:assert/strict'), api=require('../index.js');
function area(mesh){let a=0;for(const p of mesh.positions)for(const v of p)assert(Number.isFinite(v));for(const f of mesh.cells){assert(f.length>=3);for(let i=1;i+1<f.length;i++){const p=mesh.positions[f[0]],q=mesh.positions[f[i]],r=mesh.positions[f[i+1]],u=q.map((x,j)=>x-p[j]),v=r.map((x,j)=>x-p[j]);const c=[u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]];a+=Math.hypot(...c)*.5;}}return a;}
for(const [name,expected]of [['surfaceNets',1],['marchingCubes',4],['marchingTetrahedra',4]]){const mesh=api[name]([3,3,3],x=>x-.5,[[0,0,0],[3,3,3]]),a=area(mesh);assert(Number.isFinite(a)&&Math.abs(a-expected)<1e-6);assert(mesh.cells.length>0);console.log(`LEGACY ${name} area=${a} cells=${mesh.cells.length}`);}
console.log('ISOSURFACE_PRODUCTION_BASELINE_OK');
