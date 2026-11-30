import assert from 'node:assert/strict';
import {WebGLRenderer,ScreenRenderTarget,Scene,Camera,Mesh,Geometry,Buffer,Attribute,ShaderMaterial} from '../src/main.js';
import {recordingGL} from './recording-gl.mjs';
const {gl,records}=recordingGL(),r=new WebGLRenderer(gl);
const g=new Geometry();g.addAttribute('a_Position',new Attribute(new Buffer(new Float32Array([0,0,0,1,0,0,0,1,0]),3),3));
const m=new ShaderMaterial({name:'ordinary-post',uniforms:{u_Tint:[1,0.5,0.25,1]},vertexShader:'attribute vec3 a_Position; void main(){gl_Position=vec4(a_Position,1.0);}',fragmentShader:'uniform vec4 u_Tint; void main(){gl_FragColor=u_Tint;}'});
const mesh=new Mesh(g,m),s=new Scene(),c=new Camera();s.add(mesh);s.updateMatrix();c.updateMatrix();s.updateRenderStates(c);s.updateRenderQueue(c);
const states=s.getRenderStates(c),item={object:mesh,geometry:g,material:m,group:null};
r.beginRender(new ScreenRenderTarget({width:32,height:32}));r.renderRenderableItem(item,states,{});r.renderRenderableItem(item,states,{});r.endRender();
assert.equal(records.filter(x=>x.op==='link').length,1);assert.equal(records.filter(x=>x.op==='draw').length,2);assert.equal(records.filter(x=>x.op==='attribute').length,1);assert(records.some(x=>x.op==='uniform'&&x.value[0]===1));
console.log('PRODUCTION_DRAW_OK draws=2 links=1 vao_attribute_setups=1 uniform_tint=1');

m.dispose();assert.equal(records.filter(x=>x.op==='deleteProgram').length,1);console.log('PRODUCTION_RELEASE_OK programs=1');

console.log('BASELINE_OK draws=2 links=1 programs_released=1');
