import assert from 'node:assert/strict';
import api from '../index.js';

const dims=[3,3,3], bounds=[[0,0,0],[3,3,3]], eps=1e-8;
function useMesh(result) {
  assert(result.vertices.length>3 && result.faces.length>1);
  const used=new Set();
  const uniq=new Set();
  for(const v of result.vertices) {
    assert.equal(v.length,3);
    const key=v.map(c=>Math.round(c/eps)).join(',');
    assert(!uniq.has(key));
    uniq.add(key);
  }
  const faces=[];
  for(const f of result.faces) {
    assert(f.indices.length===3 && new Set(f.indices).size===3);
    const [p,q,r]=f.indices.map(i=>{assert(Number.isInteger(i) && i>=0 && i<result.vertices.length);used.add(i);return result.vertices[i]});
    const u=q.map((v,i)=>v-p[i]), v=r.map((v,i)=>v-p[i]);
    const n=[u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]];
    assert(Math.hypot(...n)>eps);
    assert(f.materials.length===2 && f.materials[0]<f.materials[1]);
    faces.push({n,f});
  }
  assert.equal(used.size,result.vertices.length);
  return faces;
}
const tied=api.materialInterfaces(dims,x=>[x-.7,0,.7-x],bounds);
for(const {n,f} of useMesh(tied)){
  assert.deepEqual(f.materials,[0,2]);
  assert(n[0]<0 && Math.abs(n[1])+Math.abs(n[2])<eps);
}
assert(tied.vertices.every(v=>Math.abs(v[0]-.7)<eps));
const area=useMesh(tied).reduce((a,{n})=>a+Math.hypot(...n)/2,0);
assert(Math.abs(area-4)<eps);

const junction=api.materialInterfaces(dims,(x,y)=>[x-.5,y-.5,0],bounds);
const jointFaces=useMesh(junction);
const pairKeys=new Set(jointFaces.map(({f})=>f.materials.join(',')));
assert.deepEqual(pairKeys,new Set(['0,1','0,2','1,2']));
const joint=new Map();
for (const {f} of jointFaces) for (const i of f.indices){
  const p=junction.vertices[i];
  if(Math.abs(p[0]-.5)>eps || Math.abs(p[1]-.5)>eps) continue;
  if(!joint.has(i)) joint.set(i,new Set());
  joint.get(i).add(f.materials.join(','));
}
assert([...joint.values()].filter(pairs=>pairs.size===3).length>=2);
assert.equal(api.materialInterfaces(dims,()=>[1,1,0],bounds).faces.length,0);
console.log('FIXED_CONSUMER tetra interfaces nondegenerate, exact side labels and shared junction');
