import {load} from '../src/index.js';import {execute} from './glsl_cpu.mjs';
const sg=load({twice:'float twice(float x){return x*2.0;}',main:'float shade(float x);void main(){gl_FragColor=vec4(shade(2.0));}'});
const s=sg.shader().require('twice').pipe('main').link('main');if(!s.code.includes('void main()')||!s.code.includes('twice'))throw Error('missing production shader');
execute(s.code,[4,4,4,4],'baseline');console.log('SHADERGRAPH_BASELINE linked=1 callback=scalar values=4,4,4,4');
