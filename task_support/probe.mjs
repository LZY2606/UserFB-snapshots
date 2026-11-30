import assert from 'node:assert/strict';
import { makeRig } from './fixture.mjs';
import { GraphNode } from '../src/scene/graph-node.js';
import { MeshInstance } from '../src/scene/mesh-instance.js';
const r=makeRig();
r.evaluator.update(.25);
const secondRoot=new GraphNode('second-draw'); secondRoot.setLocalPosition(100,0,0);
const second=new MeshInstance(r.mesh,r.material,secondRoot); second.skinInstance=r.si;
r.renderer.updateCpuSkinMatrices([r.mi,second]);
r.renderer.updateGpuSkinMatrices([r.mi,second]);
r.renderer.setSkinning(r.device,second);
const local=r.si.matrixPalette[3];
const oldFirstWorld=10+local, oldSecondWorld=100+local;
assert.ok(Math.abs(oldFirstWorld-10.5)<1e-6 && Math.abs(oldSecondWorld-100.5)<1e-6);
console.log(`STARTING_EXCLUSIVE_PALETTE first_world=${oldFirstWorld} second_world=${oldSecondWorld} shared_world_target=10.5`);
// This deliberately demonstrates the limit of an exclusive API, not an upstream incident.
second.skinInstance=null; second.destroy(); r.dispose();
