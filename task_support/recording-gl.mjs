// GL device-boundary recorder. It supplies reflection and link results, not renderer cache logic.
import assert from 'node:assert/strict';

const UNIFORM_TYPES = {
	float: 'FLOAT',
	int: 'INT',
	bool: 'BOOL',
	vec2: 'FLOAT_VEC2',
	vec3: 'FLOAT_VEC3',
	vec4: 'FLOAT_VEC4',
	ivec2: 'INT_VEC2',
	ivec3: 'INT_VEC3',
	ivec4: 'INT_VEC4',
	bvec2: 'BOOL_VEC2',
	bvec3: 'BOOL_VEC3',
	bvec4: 'BOOL_VEC4',
	mat2: 'FLOAT_MAT2',
	mat3: 'FLOAT_MAT3',
	mat4: 'FLOAT_MAT4',
	sampler2D: 'SAMPLER_2D',
	samplerCube: 'SAMPLER_CUBE',
	sampler3D: 'SAMPLER_3D',
	sampler2DArray: 'SAMPLER_2D_ARRAY',
	sampler2DShadow: 'SAMPLER_2D_SHADOW',
	samplerCubeShadow: 'SAMPLER_CUBE_SHADOW'
};

// Discover the active uniforms declared in a program's shader sources.
// Arrays are reported with a "[0]" name and their size, exactly like a real driver.
// A real GL only enumerates uniforms that survive the preprocessor, so the guarded
// declarations (#ifdef/#if) are evaluated against the shader's own #define lines.
function preprocessActive(source) {
	const defines = new Map();
	// Each frame: { parent, taken } where parent says outer guards are active and
	// taken says some branch of this #if group already matched.
	const frames = [];
	const out = [];

	const currentActive = () => frames.reduce((a, f) => a && f._active, true);

	const evalIf = (expr) => {
		// defined(NAME) -> true/false
		let js = expr.replace(/defined\s*\(\s*(\w+)\s*\)/g, (m, name) => defines.has(name) ? 'true' : 'false');
		// numeric macro substitution; undefined identifiers evaluate to 0 like C
		js = js.replace(/[A-Za-z_]\w*/g, (id) => {
			if (id === 'true' || id === 'false') return id;
			const v = defines.get(id);
			return v !== undefined && /^-?\d+(\.\d+)?$/.test(String(v)) ? v : '0';
		});
		try {
			// The expression is now only booleans/numbers and GL comparison/logic operators.
			// eslint-disable-next-line no-new-func
			return !!Function('"use strict";return (' + js + ');')();
		} catch {
			return false;
		}
	};

	for (const rawLine of source.split('\n')) {
		const line = rawLine.trim();
		let m;
		if ((m = /^#ifdef\s+(\w+)/.exec(line))) {
			const parent = currentActive();
			const cond = parent && defines.has(m[1]);
			frames.push({ parent, _active: cond, taken: cond });
			continue;
		}
		if ((m = /^#ifndef\s+(\w+)/.exec(line))) {
			const parent = currentActive();
			const cond = parent && !defines.has(m[1]);
			frames.push({ parent, _active: cond, taken: cond });
			continue;
		}
		if ((m = /^#if\s+(.+)$/.exec(line))) {
			const parent = currentActive();
			const cond = parent && evalIf(m[1]);
			frames.push({ parent, _active: cond, taken: cond });
			continue;
		}
		if ((m = /^#elif\s+(.+)$/.exec(line))) {
			const frame = frames[frames.length - 1];
			const cond = frame.parent && !frame.taken && evalIf(m[1]);
			frame._active = cond;
			if (cond) frame.taken = true;
			continue;
		}
		if (/^#else\b/.test(line)) {
			const frame = frames[frames.length - 1];
			frame._active = frame.parent && !frame.taken;
			continue;
		}
		if (/^#endif\b/.test(line)) {
			frames.pop();
			continue;
		}
		if ((m = /^#define\s+(\w+)(?:\s+(.+))?$/.exec(line)) && currentActive()) {
			defines.set(m[1], m[2] === undefined ? true : m[2].trim());
			// Keep the define in the output so array sizes such as
			// [LOCAL_REFLECTION_VOLUME_COUNT] can be resolved during discovery.
			out.push(rawLine);
			continue;
		}
		if (currentActive()) out.push(rawLine);
	}

	return out.join('\n');
}

function discoverUniforms(program, gl) {
	if (program._discoveredUniforms) return program._discoveredUniforms;

	const found = [];
	const seen = new Set();
	const pattern = /uniform\s+(\w+)\s+(\w+)\s*(?:\[([^\]]+)\])?\s*;/g;

	for (const shader of program.shaders) {
		const activeSource = preprocessActive(shader.source || '');
		const defineMap = new Map();
		for (const dm of activeSource.matchAll(/^\s*#define\s+(\w+)(?:\s+(.+))?$/gm)) {
			defineMap.set(dm[1], dm[2] === undefined ? true : dm[2].trim());
		}
		let match;
		pattern.lastIndex = 0;
		while ((match = pattern.exec(activeSource)) !== null) {
			const typeName = UNIFORM_TYPES[match[1]];
			if (!typeName) continue;
			let size = 1;
			if (match[3] !== undefined) {
				const token = match[3].trim();
				if (/^\d+$/.test(token)) {
					size = parseInt(token, 10);
				} else if (defineMap.has(token)) {
					size = parseInt(defineMap.get(token), 10);
				} else {
					size = 1;
				}
			}
			const name = match[3] !== undefined ? match[2] + '[0]' : match[2];
			if (seen.has(name)) continue;
			seen.add(name);
			found.push({ name, type: gl[typeName], size });
		}
	}

	program._discoveredUniforms = found;
	return found;
}

export function recordingGL(){
 const records=[];let next=1,constant=100000,current=null,vao=null;
 const api={
  VERSION:0x1F02,VIEWPORT:0x0BA2,ALIASED_LINE_WIDTH_RANGE:0x846E,MAX_VERTEX_ATTRIBS:0x8869,
  VERTEX_SHADER:0x8B31,FRAGMENT_SHADER:0x8B30,LINK_STATUS:0x8B82,VALIDATE_STATUS:0x8B83,COMPILE_STATUS:0x8B81,ACTIVE_UNIFORMS:0x8B86,ACTIVE_ATTRIBUTES:0x8B89,
  FLOAT:0x1406,FLOAT_VEC2:0x8B50,FLOAT_VEC3:0x8B51,FLOAT_VEC4:0x8B52,
  FLOAT_MAT2:0x8B5A,FLOAT_MAT3:0x8B5B,FLOAT_MAT4:0x8B5C,
  INT:0x1404,INT_VEC2:0x8B53,INT_VEC3:0x8B54,INT_VEC4:0x8B55,
  BOOL:0x8B56,BOOL_VEC2:0x8B57,BOOL_VEC3:0x8B58,BOOL_VEC4:0x8B59,
  UNSIGNED_SHORT:0x1403,UNSIGNED_INT:0x1405,ARRAY_BUFFER:0x8892,ELEMENT_ARRAY_BUFFER:0x8893,
  SAMPLER_2D:0x8B5E,SAMPLER_CUBE:0x8B60,SAMPLER_3D:0x8B5F,SAMPLER_2D_ARRAY:0x8DC1,SAMPLER_2D_SHADOW:0x8B62,SAMPLER_CUBE_SHADOW:0x8DCA,
  TEXTURE0:0x84C0,
  failLink:()=>false, attributeLocation:0,
  // When true, ACTIVE_UNIFORMS / getActiveUniform reflect the uniforms declared in the linked sources.
  uniformDiscovery:false,
  getParameter(p){if(p===gl.VERSION)return 'WebGL 2.0 recorder';if(p===gl.VIEWPORT)return [0,0,32,32];if(p===gl.ALIASED_LINE_WIDTH_RANGE)return [1,1];if(p===gl.MAX_VERTEX_ATTRIBS)return 16;if(p===gl.MAX_TEXTURE_IMAGE_UNITS)return 16;if(p===gl.MAX_VERTEX_TEXTURE_IMAGE_UNITS)return 16;if(p===gl.MAX_TEXTURE_SIZE)return 4096;if(p===gl.MAX_CUBE_MAP_TEXTURE_SIZE)return 4096;if(p===gl.MAX_VERTEX_UNIFORM_VECTORS)return 1024;if(p===gl.MAX_SAMPLES)return 4;return 16;},
  getExtension(){return null;},getShaderPrecisionFormat(){return {precision:23};},
  createTexture(){return {id:next++};},createBuffer(){return {id:next++};},createVertexArray(){return {id:next++,attributes:[]};},
  createFramebuffer(){return {id:next++};},createRenderbuffer(){return {id:next++};},
  bindRenderbuffer(){records.push({op:'bindRenderbuffer'});},renderbufferStorage(){records.push({op:'renderbufferStorage'});},renderbufferStorageMultisample(){records.push({op:'renderbufferStorageMultisample'});},
  deleteRenderbuffer(rb){records.push({op:'deleteRenderbuffer',renderbuffer:rb?.id??rb});},
  createShader(type){return {id:next++,type};},shaderSource(s,source){s.source=source;records.push({op:'source',shader:s.id,source});},compileShader(s){records.push({op:'compile',shader:s.id});},
  createProgram(){return {id:next++,shaders:[],deleted:false};},attachShader(p,s){p.shaders.push(s);},
  linkProgram(p){p.failed=api.failLink(p.shaders.map(s=>s.source).join('\n'));p.location=api.attributeLocation;if(p._discoveredUniforms)delete p._discoveredUniforms;api.lastProgram=p;records.push({op:'link',program:p.id,failed:p.failed});},
  getProgramParameter(p,k){if(k===gl.LINK_STATUS||k===gl.VALIDATE_STATUS)return !p.failed;if(k===gl.ACTIVE_ATTRIBUTES)return 1;if(k===gl.ACTIVE_UNIFORMS)return api.uniformDiscovery?discoverUniforms(p,gl).length:1;throw Error('unhandled program parameter '+k);},
  getProgramInfoLog(p){return p.failed?'recorded device link failure':'';},getShaderParameter(){return true;},getShaderInfoLog(){return '';},getShaderSource(s){return s.source;},getError(){return 0;},
  getActiveAttrib(){return {name:'a_Position',type:gl.FLOAT_VEC3,size:1};},getAttribLocation(p){return p.location;},
  getActiveUniform(p,i){if(api.uniformDiscovery){const list=discoverUniforms(p,gl);assert.ok(list[i],'uniform index out of range');return list[i];}return {name:'u_Tint',type:gl.FLOAT_VEC4,size:1};},getUniformLocation(p,name){return {program:p,name};},
  _debugUniforms(p){return discoverUniforms(p||api.lastProgram,gl);},
  useProgram(p){assert(p&&!p.deleted,'use deleted GL program');current=p;records.push({op:'program',program:p.id});},
  _recordUniform(name,value){assert.equal(current!==null,true,'uniform without program');records.push({op:'uniform',program:current.id,name,value:ArrayBuffer.isView(value)?Array.from(value):(Array.isArray(value)?value.slice():value)});},
  uniform1f(l,v){api._recordUniform(l.name,v);},uniform1i(l,v){api._recordUniform(l.name,v);},
  uniform1fv(l,v){api._recordUniform(l.name,v);},uniform1iv(l,v){api._recordUniform(l.name,v);},
  uniform2f(l,a,b){api._recordUniform(l.name,[a,b]);},uniform2fv(l,v){api._recordUniform(l.name,v);},
  uniform3f(l,a,b,c){api._recordUniform(l.name,[a,b,c]);},uniform3fv(l,v){api._recordUniform(l.name,v);},
  uniform4f(l,a,b,c,d){api._recordUniform(l.name,[a,b,c,d]);},uniform4fv(l,v){api._recordUniform(l.name,v);},
  uniformMatrix3fv(l,t,v){api._recordUniform(l.name,v);},uniformMatrix4fv(l,t,v){api._recordUniform(l.name,v);},
  bindVertexArray(v){vao=v;records.push({op:'vao',vao:v?.id??null});},
  vertexAttribPointer(location,size,type,normalized,stride,offset){assert(vao);vao.attributes.push(location);records.push({op:'attribute',vao:vao.id,location,size,type,normalized,stride,offset});},
  enableVertexAttribArray(){},disableVertexAttribArray(){},
  deleteProgram(p){assert(!p.deleted,'double program delete');p.deleted=true;records.push({op:'deleteProgram',program:p.id});},deleteVertexArray(v){assert(!v.deleted,'double VAO delete');v.deleted=true;records.push({op:'deleteVAO',vao:v.id});},deleteShader(s){records.push({op:'deleteShader',shader:s.id});},
  deleteTexture(t){records.push({op:'deleteTexture',texture:t?.id??t});},deleteFramebuffer(fb){records.push({op:'deleteFramebuffer',framebuffer:fb?.id??fb});},
  framebufferTexture2D(){records.push({op:'framebufferTexture2D'});},drawBuffers(){records.push({op:'drawBuffers'});},generateMipmap(){records.push({op:'generateMipmap'});},
  drawArrays(mode,start,count){assert(current&&!current.deleted);records.push({op:'draw',program:current.id,vao:vao?.id,start,count,mode});},
  drawElements(mode,count,type,offset){assert(current&&!current.deleted);records.push({op:'draw',program:current.id,vao:vao?.id,count,type,offset,mode});}
 };
 for(const name of ['activeTexture','bindTexture','texParameteri','texParameterf','texImage2D','pixelStorei','clearColor','clearDepth','clearStencil','enable','disable','colorMask','depthMask','depthFunc','stencilMask','stencilFunc','stencilOp','frontFace','cullFace','blendEquation','blendEquationSeparate','blendFunc','blendFuncSeparate','lineWidth','polygonOffset','scissor','viewport','bindBuffer','bufferData','bufferSubData','deleteBuffer','vertexAttribDivisor','vertexAttribIPointer','bindFramebuffer','framebufferRenderbuffer','checkFramebufferStatus','clear'])api[name]=(...args)=>records.push({op:name,args:args.map(x=>ArrayBuffer.isView(x)?Array.from(x):x?.id??x)});
 const gl=new Proxy(api,{get(t,k){if(k in t)return t[k];if(typeof k==='string'&&/^[A-Z][A-Z0-9_]*$/.test(k))return t[k]=constant++;throw Error('unimplemented device member '+String(k));}});
 return {gl,records};
}
