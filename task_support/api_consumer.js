'use strict';
const assert=require('node:assert/strict');
const api=require('../index.js'),impl=require('../lib/contour-index.js');
assert.equal(typeof api.createContourIndex,'function','API_CONSUMER_MISSING_EXPORT');
assert.equal(api.createContourIndex,impl.createContourIndex,'API_CONSUMER_PRODUCTION_BINDING');
function finite(x,label){assert(Number.isFinite(x),'API_CONSUMER_NONFINITE '+label);return x;}
const values=new Float64Array([0,1,2,3,4,5,6,7]);const index=api.createContourIndex([2,2,2],values,[[0,0,0],[2,2,2]]);
for(const m of ['tree','slice','stats'])assert.equal(typeof index[m],'function','API_CONSUMER_METHOD '+m);
const tree=index.tree();assert.equal(tree.nodes.length,2);assert.equal(tree.arcs.length,1);
for(const node of tree.nodes){for(const f of ['id','vertex','value'])finite(node[f],'node.'+f);}
assert.deepEqual(tree.nodes.map(n=>[n.id,n.vertex,n.value]),[[0,0,0],[7,7,7]]);
assert.deepEqual(tree.arcs,[{id:0,low:0,high:7}]);
function checkMesh(mesh){
 assert(mesh.positions.length>0&&mesh.cells.length>0);assert.equal(mesh.positionEdges.length,mesh.positions.length);assert.equal(mesh.cellArcs.length,mesh.cells.length);assert.equal(mesh.cellTetrahedra.length,mesh.cells.length);
 const keys=new Set();for(let k=0;k<mesh.positions.length;k++){let p=mesh.positions[k];assert.equal(p.length,3);p.forEach((x,i)=>finite(x,'position.'+i));const e=mesh.positionEdges[k];assert.equal(e.length,2);e.forEach(x=>finite(x,'edge'));assert(Number.isInteger(e[0])&&Number.isInteger(e[1])&&e[0]>=0&&e[0]<e[1]&&e[1]<8);assert(!keys.has(e.join(':')));keys.add(e.join(':'));const t=(3.5-values[e[0]])/(values[e[1]]-values[e[0]]);assert(t>0&&t<1);for(let j=0;j<3;j++){const a=(e[0]>>j)&1,b=(e[1]>>j)&1;assert(Math.abs(p[j]-(a+t*(b-a)))<1e-9);}assert(Math.abs(p[0]+2*p[1]+4*p[2]-3.5)<1e-9);}
 for(let i=0;i<mesh.cells.length;i++){const c=mesh.cells[i];assert(c.length===3||c.length===4);assert.equal(mesh.cellArcs[i],0);finite(mesh.cellTetrahedra[i],'tetrahedron');assert(Number.isInteger(mesh.cellTetrahedra[i])&&mesh.cellTetrahedra[i]>=0&&mesh.cellTetrahedra[i]<6);for(const v of c)assert(Number.isInteger(v)&&v>=0&&v<mesh.positions.length);const p=mesh.positions[c[0]],q=mesh.positions[c[1]],r=mesh.positions[c[2]],u=q.map((x,j)=>x-p[j]),v=r.map((x,j)=>x-p[j]);assert(Math.hypot(u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0])>0);}
}
function checkStats(s,cells){for(const f of ['sampleCount','tetrahedronCount','queryTetrahedra','emittedCells']){finite(s[f],'stats.'+f);assert(Number.isInteger(s[f])&&s[f]>=0);}assert.equal(s.sampleCount,8);assert.equal(s.tetrahedronCount,6);assert.equal(s.emittedCells,cells);assert(Array.isArray(s.queryTetrahedronIds));assert.equal(s.queryTetrahedronIds.length,s.queryTetrahedra);let prev=-1;for(const id of s.queryTetrahedronIds){finite(id,'stats.queryTetrahedronIds');assert(Number.isInteger(id)&&id>prev&&id<6);prev=id;}}
let mesh=index.slice(3.5);checkMesh(mesh);let s=index.stats();checkStats(s,mesh.cells.length);assert(s.queryTetrahedra>0&&s.queryTetrahedra<=6);assert.deepEqual(index.stats(),s);
checkMesh(index.slice(3.5,[0]));let empty=index.slice(3.5,[]);assert.equal(empty.cells.length,0);assert.equal(empty.positions.length,0);s=index.stats();checkStats(s,0);assert.equal(s.queryTetrahedra,0);
console.log('CONTOUR_API_CONSUMER_OK');
