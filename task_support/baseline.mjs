import assert from 'node:assert/strict';
import {NullGraphicsDevice} from '../src/platform/graphics/null/null-graphics-device.js';
import {LightTextureAtlas} from '../src/scene/lighting/light-texture-atlas.js';
import {LightingParams} from '../src/scene/lighting/lighting-params.js';
import {Light} from '../src/scene/light.js';
import {GraphNode} from '../src/scene/graph-node.js';
import {LIGHTTYPE_OMNI,LIGHTTYPE_SPOT} from '../src/scene/constants.js';
import {installFeatures} from '../src/scene/features/install-features.js';
import {featureLocalShadowsWebgl,featureLocalShadowsWebgpu} from '../src/scene/features/feature-local-shadows.js';
const device=new NullGraphicsDevice();
const atlas=new LightTextureAtlas(device);
installFeatures({graphicsDevice:device,renderer:{device,lightTextureAtlas:atlas}},[featureLocalShadowsWebgl,featureLocalShadowsWebgpu]);
const params=new LightingParams(true,4096,()=>{});
params.shadowAtlasResolution=128;params.cookiesEnabled=false;
const lights=[LIGHTTYPE_OMNI,LIGHTTYPE_SPOT].map((type,i)=>{
 const l=new Light(device,true);l.type=type;l._node=new GraphNode();l.castShadows=true;l.visibleThisFrame=true;l.maxScreenSize=2-i;return l;
});
atlas.update(lights,params);
for(const l of lights){
 assert.equal(l.atlasViewportAllocated,true);
 for(let f=0;f<l.numShadowFaces;f++){
  const r=l.getRenderData(null,f).shadowViewport;
  for(const n of [r.x,r.y,r.z,r.w])assert.ok(Number.isFinite(n));
  assert.ok(r.z>0&&r.w>0&&r.x>=0&&r.y>=0&&r.x+r.z<=1.000001&&r.y+r.w<=1.000001);
 }
}
const old=lights.map(l=>l.atlasSlotIndex);
for(const l of lights){l.atlasViewportAllocated=false;l.atlasSlotUpdated=false;}
atlas.update([...lights].reverse(),params);
assert.deepEqual(lights.map(l=>l.atlasSlotIndex),old);
assert.ok(lights.every(l=>!l.atlasSlotUpdated));
console.log('BASELINE_OK lights=2 faces=7 stable_slots=2');
atlas.destroy();for(const l of lights)l.destroy();device.destroy();
