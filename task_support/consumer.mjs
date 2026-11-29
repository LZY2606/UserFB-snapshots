import {load} from '../src/index.js';import {execute} from './glsl_cpu.mjs';
const code='float shade(float x);vec3 shade(vec3 x);void main(){float a=shade(2.0);vec3 b=shade(vec3(1.0,2.0,3.0));gl_FragColor=vec4(a,b);}';
const sg=load({scalar:'float scalar(float x){return x*2.0;}',vector:'vec3 vector(vec3 x){return x+vec3(1.0,2.0,3.0);}',main:code});
const s=sg.shader().require('scalar').require('vector').pipe('main').link('main');if(!s.code.includes('void main()'))throw Error('MISSING_PRODUCTION_MAIN');execute(s.code,[4,2,4,6],'overloaded-consumer');console.log('OVERLOADED_CALLBACK_CONSUMER_OK values=4,2,4,6');
