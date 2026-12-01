// GL device-boundary recorder. It supplies reflection and link results, not renderer cache logic.
import assert from 'node:assert/strict';
export function recordingGL(){
 const records=[];let next=1,constant=100000,current=null,vao=null;
 const api={
  VERSION:0x1F02,VIEWPORT:0x0BA2,ALIASED_LINE_WIDTH_RANGE:0x846E,MAX_VERTEX_ATTRIBS:0x8869,
  VERTEX_SHADER:0x8B31,FRAGMENT_SHADER:0x8B30,LINK_STATUS:0x8B82,VALIDATE_STATUS:0x8B83,COMPILE_STATUS:0x8B81,ACTIVE_UNIFORMS:0x8B86,ACTIVE_ATTRIBUTES:0x8B89,
  FLOAT:0x1406,FLOAT_VEC3:0x8B51,FLOAT_VEC4:0x8B52,UNSIGNED_SHORT:0x1403,UNSIGNED_INT:0x1405,INT:0x1404,ARRAY_BUFFER:0x8892,ELEMENT_ARRAY_BUFFER:0x8893,
  failLink:()=>false, attributeLocation:0,
  getParameter(p){if(p===gl.VERSION)return 'WebGL 2.0 recorder';if(p===gl.VIEWPORT)return [0,0,32,32];if(p===gl.ALIASED_LINE_WIDTH_RANGE)return [1,1];if(p===gl.MAX_VERTEX_ATTRIBS)return 16;return 16;},
  getExtension(){return null;},getShaderPrecisionFormat(){return {precision:23};},
  createTexture(){return {id:next++};},createBuffer(){return {id:next++};},createVertexArray(){return {id:next++,attributes:[]};},
  createShader(type){return {id:next++,type};},shaderSource(s,source){s.source=source;records.push({op:'source',shader:s.id,source});},compileShader(s){records.push({op:'compile',shader:s.id});},
  createProgram(){return {id:next++,shaders:[],deleted:false};},attachShader(p,s){p.shaders.push(s);},
  linkProgram(p){p.failed=api.failLink(p.shaders.map(s=>s.source).join('\n'));p.location=api.attributeLocation;records.push({op:'link',program:p.id,failed:p.failed});},
  getProgramParameter(p,k){if(k===gl.LINK_STATUS||k===gl.VALIDATE_STATUS)return !p.failed;if(k===gl.ACTIVE_ATTRIBUTES)return 1;if(k===gl.ACTIVE_UNIFORMS)return 1;throw Error('unhandled program parameter '+k);},
  getProgramInfoLog(p){return p.failed?'recorded device link failure':'';},getShaderParameter(){return true;},getShaderInfoLog(){return '';},getShaderSource(s){return s.source;},getError(){return 0;},
  getActiveAttrib(){return {name:'a_Position',type:gl.FLOAT_VEC3,size:1};},getAttribLocation(p){return p.location;},
  getActiveUniform(){return {name:'u_Tint',type:gl.FLOAT_VEC4,size:1};},getUniformLocation(p,name){return {program:p,name};},
  useProgram(p){assert(p&&!p.deleted,'use deleted GL program');current=p;records.push({op:'program',program:p.id});},
  uniform4fv(location,value){assert.equal(location.program,current,'stale uniform location');records.push({op:'uniform',program:current.id,name:location.name,value:Array.from(value)});},
  bindVertexArray(v){vao=v;records.push({op:'vao',vao:v?.id??null});},
  vertexAttribPointer(location,size,type,normalized,stride,offset){assert(vao);vao.attributes.push(location);records.push({op:'attribute',vao:vao.id,location,size,type,normalized,stride,offset});},
  deleteProgram(p){assert(!p.deleted,'double program delete');p.deleted=true;records.push({op:'deleteProgram',program:p.id});},deleteVertexArray(v){assert(!v.deleted,'double VAO delete');v.deleted=true;records.push({op:'deleteVAO',vao:v.id});},deleteShader(s){records.push({op:'deleteShader',shader:s.id});},
  drawArrays(mode,start,count){assert(current&&!current.deleted);records.push({op:'draw',program:current.id,vao:vao?.id,start,count,mode});},
  drawElements(mode,count,type,offset){assert(current&&!current.deleted);records.push({op:'draw',program:current.id,vao:vao?.id,count,type,offset,mode});}
 };
 for(const name of ['activeTexture','bindTexture','texParameteri','texImage2D','pixelStorei','clearColor','clearDepth','clearStencil','enable','disable','colorMask','depthMask','depthFunc','stencilMask','stencilFunc','stencilOp','frontFace','cullFace','blendEquation','blendEquationSeparate','blendFunc','blendFuncSeparate','lineWidth','polygonOffset','scissor','viewport','bindBuffer','bufferData','bufferSubData','deleteBuffer','enableVertexAttribArray','disableVertexAttribArray','vertexAttribDivisor','vertexAttribIPointer','bindFramebuffer','clear'])api[name]=(...args)=>records.push({op:name,args:args.map(x=>ArrayBuffer.isView(x)?Array.from(x):x?.id??x)});
 const gl=new Proxy(api,{get(t,k){if(k in t)return t[k];if(typeof k==='string'&&/^[A-Z][A-Z0-9_]*$/.test(k))return t[k]=constant++;throw Error('unimplemented device member '+String(k));}});
 return {gl,records};
}
