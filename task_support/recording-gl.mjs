// GL device-boundary recorder. It supplies reflection and link results, not renderer cache logic.
// The reflection is derived from the shader sources actually handed to the device;
// it does not implement any renderer-side behaviour.
import assert from 'node:assert/strict';

const primitiveUniformTypes = {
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
	sampler2DShadow: 'SAMPLER_2D_SHADOW',
	samplerCubeShadow: 'SAMPLER_CUBE_SHADOW',
	sampler3D: 'SAMPLER_3D',
	isampler2D: 'INT_SAMPLER_2D',
	usampler2D: 'UNSIGNED_INT_SAMPLER_2D'
};

const attributeTypes = {
	float: 'FLOAT',
	vec2: 'FLOAT_VEC2',
	vec3: 'FLOAT_VEC3',
	vec4: 'FLOAT_VEC4',
	mat2: 'FLOAT_MAT2',
	mat3: 'FLOAT_MAT3',
	mat4: 'FLOAT_MAT4',
	int: 'INT',
	ivec2: 'INT_VEC2',
	ivec3: 'INT_VEC3',
	ivec4: 'INT_VEC4'
};

const uniformPattern = /\buniform\s+(?:(?:highp|mediump|lowp)\s+)?(\w+)\s+(\w+)\s*(?:\[\s*(\d+)\s*\])?\s*;/g;
const attributePattern = /\b(?:attribute|in)\s+(?:(?:highp|mediump|lowp)\s+)?(\w+)\s+(\w+)\s*;/g;

// A tiny preprocessor evaluator. Real GL only reports uniforms/attributes that
// survive preprocessing, so the recorder must do the same.
function tokenizeExpression(expression) {
	const tokens = [];
	const pattern = /defined\s*\(\s*\w+\s*\)|defined\s+\w+|[A-Za-z_]\w*|\d+(?:\.\d+)?|&&|\|\||==|!=|<=|>=|[!()<>]/g;
	let match;
	while ((match = pattern.exec(expression)) !== null) tokens.push(match[0]);
	return tokens;
}

function evaluateExpression(expression, defines) {
	const tokens = tokenizeExpression(expression);
	let index = 0;

	function primary() {
		const token = tokens[index++];
		if (token === undefined) return 0;

		if (token === '(') {
			const value = orExpression();
			if (tokens[index] === ')') index++;
			return value;
		}

		if (token === '!') return primary() ? 0 : 1;

		if (token === 'defined' || token.startsWith('defined')) {
			let name;
			if (token.startsWith('defined') && token !== 'defined') {
				name = token.replace(/^defined\s*\(?\s*/, '').replace(/\s*\)?$/, '');
			} else if (tokens[index] === '(') {
				index++;
				name = tokens[index++];
				if (tokens[index] === ')') index++;
			} else {
				name = tokens[index++];
			}
			return defines.has(name) ? 1 : 0;
		}

		if (/^\d/.test(token)) return parseFloat(token);

		if (/^[A-Za-z_]/.test(token)) {
			if (!defines.has(token)) return 0;
			const value = parseFloat(defines.get(token));
			return Number.isFinite(value) ? value : 1;
		}

		return 0;
	}

	function unary() {
		while (tokens[index] === '!') {
			index++;
			return primary() ? 0 : 1;
		}
		return primary();
	}

	function relational() {
		let left = unary();
		while (tokens[index] === '<' || tokens[index] === '>' || tokens[index] === '<=' || tokens[index] === '>=') {
			const op = tokens[index++];
			const right = unary();
			if (op === '<') left = left < right ? 1 : 0;
			else if (op === '>') left = left > right ? 1 : 0;
			else if (op === '<=') left = left <= right ? 1 : 0;
			else left = left >= right ? 1 : 0;
		}
		return left;
	}

	function equality() {
		let left = relational();
		while (tokens[index] === '==' || tokens[index] === '!=') {
			const op = tokens[index++];
			const right = relational();
			left = (op === '==' ? left === right : left !== right) ? 1 : 0;
		}
		return left;
	}

	function andExpression() {
		let left = equality();
		while (tokens[index] === '&&') {
			index++;
			const right = equality();
			left = (left && right) ? 1 : 0;
		}
		return left;
	}

	function orExpression() {
		let left = andExpression();
		while (tokens[index] === '||') {
			index++;
			const right = andExpression();
			left = (left || right) ? 1 : 0;
		}
		return left;
	}

	return orExpression() ? 1 : 0;
}

function stripInactive(source) {
	const lines = source.split('\n');
	const defines = new Map();
	const stack = [];
	const activeLines = [];

	function isActive() {
		return stack.length === 0 || stack[stack.length - 1].active;
	}

	for (let line of lines) {
		const trimmed = line.trim();

		if (trimmed.startsWith('#')) {
			const directiveMatch = /^#\s*(\w+)\s*(.*)$/.exec(trimmed);
			const directive = directiveMatch ? directiveMatch[1] : '';
			const rest = directiveMatch ? directiveMatch[2].trim() : '';

			if (directive === 'ifdef' || directive === 'ifndef' || directive === 'if') {
				const parentActive = isActive();
				let condition = false;
				if (parentActive) {
					if (directive === 'ifdef') condition = defines.has(rest.split(/\s+/)[0]);
					else if (directive === 'ifndef') condition = !defines.has(rest.split(/\s+/)[0]);
					else condition = evaluateExpression(rest, defines) !== 0;
				}
				stack.push({ parentActive, active: parentActive && condition, taken: parentActive && condition });
				continue;
			}

			if (directive === 'elif') {
				const frame = stack[stack.length - 1];
				if (!frame) continue;
				const condition = frame.parentActive && !frame.taken && evaluateExpression(rest, defines) !== 0;
				frame.active = condition;
				frame.taken = frame.taken || condition;
				continue;
			}

			if (directive === 'else') {
				const frame = stack[stack.length - 1];
				if (!frame) continue;
				frame.active = frame.parentActive && !frame.taken;
				frame.taken = true;
				continue;
			}

			if (directive === 'endif') {
				stack.pop();
				continue;
			}

			if (directive === 'define' && isActive()) {
				const defineMatch = /^([A-Za-z_]\w*)(?:\s+(.*))?$/.exec(rest);
				if (defineMatch) defines.set(defineMatch[1], defineMatch[2] !== undefined ? defineMatch[2].trim() : '1');
				continue;
			}

			if (directive === 'undef' && isActive()) {
				defines.delete(rest.split(/\s+/)[0]);
				continue;
			}

			continue;
		}

		if (isActive()) activeLines.push(line);
	}

	return activeLines.join('\n');
}

function parseUniforms(source) {
	const uniforms = [];
	const seen = new Set();
	let match;

	uniformPattern.lastIndex = 0;
	while ((match = uniformPattern.exec(source)) !== null) {
		const typeName = primitiveUniformTypes[match[1]];
		if (!typeName) continue;

		const name = match[2];
		const arrayLength = match[3] !== undefined ? parseInt(match[3], 10) : 0;
		if (match[3] !== undefined && arrayLength <= 0) continue;

		const activeName = match[3] !== undefined ? name + '[0]' : name;
		if (seen.has(activeName)) continue;
		seen.add(activeName);

		uniforms.push({ name: activeName, type: typeName, size: arrayLength || 1 });
	}

	return uniforms;
}

function parseAttributes(source) {
	const attributes = [];
	const seen = new Set();
	let match;

	attributePattern.lastIndex = 0;
	while ((match = attributePattern.exec(source)) !== null) {
		const typeName = attributeTypes[match[1]];
		if (!typeName) continue;

		const name = match[2];
		if (seen.has(name)) continue;
		seen.add(name);

		attributes.push({ name, type: typeName, size: 1 });
	}

	return attributes;
}

function flattenValue(args) {
	const value = args.length === 1 ? args[0] : args;
	if (typeof value === 'number') return [value];
	return Array.from(value);
}

export function recordingGL() {
	const records = [];
	let next = 1, constant = 100000, current = null, vao = null, activeSlot = null;

	const api = {
		canvas: { width: 32, height: 32 },
		VERSION: 0x1F02, VIEWPORT: 0x0BA2, ALIASED_LINE_WIDTH_RANGE: 0x846E, MAX_VERTEX_ATTRIBS: 0x8869,
		VERTEX_SHADER: 0x8B31, FRAGMENT_SHADER: 0x8B30, LINK_STATUS: 0x8B82, VALIDATE_STATUS: 0x8B83, COMPILE_STATUS: 0x8B81, ACTIVE_UNIFORMS: 0x8B86, ACTIVE_ATTRIBUTES: 0x8B89,
		FLOAT: 0x1406, FLOAT_VEC2: 0x8B50, FLOAT_VEC3: 0x8B51, FLOAT_VEC4: 0x8B52, INT: 0x1404, INT_VEC2: 0x8B53, INT_VEC3: 0x8B54, INT_VEC4: 0x8B55, BOOL: 0x8B56, BOOL_VEC2: 0x8B57, BOOL_VEC3: 0x8B58, BOOL_VEC4: 0x8B59,
		FLOAT_MAT2: 0x8B5A, FLOAT_MAT3: 0x8B5B, FLOAT_MAT4: 0x8B5C,
		SAMPLER_2D: 0x8B5E, SAMPLER_CUBE: 0x8B60, SAMPLER_2D_SHADOW: 0x8B62, SAMPLER_CUBE_SHADOW: 0x8B63, SAMPLER_3D: 0x8B5F, INT_SAMPLER_2D: 0x8B5C + 100, UNSIGNED_INT_SAMPLER_2D: 0x8B5C + 101,
		UNSIGNED_SHORT: 0x1403, UNSIGNED_INT: 0x1405, UNSIGNED_BYTE: 0x1401,
		ARRAY_BUFFER: 0x8892, ELEMENT_ARRAY_BUFFER: 0x8893,
		failLink: () => false, attributeLocation: 0,

		getParameter(p) {
			if (p === gl.VERSION) return 'WebGL 2.0 recorder';
			if (p === gl.VIEWPORT) return [0, 0, 32, 32];
			if (p === gl.ALIASED_LINE_WIDTH_RANGE) return [1, 1];
			if (p === gl.MAX_VERTEX_ATTRIBS) return 16;
			return 16;
		},
		getExtension() { return null; },
		getShaderPrecisionFormat() { return { precision: 23 }; },
		createTexture() { return { id: next++ }; },
		createBuffer() { return { id: next++ }; },
		createVertexArray() { return { id: next++, attributes: [] }; },
		createFramebuffer() { return { id: next++ }; },
		createRenderbuffer() { return { id: next++ }; },
		createShader(type) { return { id: next++, type }; },
		shaderSource(s, source) { s.source = source; records.push({ op: 'source', shader: s.id, source }); },
		compileShader(s) { records.push({ op: 'compile', shader: s.id }); },
		createProgram() { return { id: next++, shaders: [], deleted: false, uniforms: [], attributes: [], attributeLocations: {} }; },
		attachShader(p, s) { p.shaders.push(s); },
		linkProgram(p) {
			p.failed = api.failLink(p.shaders.map(s => s.source).join('\n'));
			const vertexShader = p.shaders.find(s => s.type === gl.VERTEX_SHADER);
			const fragmentShader = p.shaders.find(s => s.type === gl.FRAGMENT_SHADER);
			const vertexSource = vertexShader ? stripInactive(vertexShader.source) : '';
			const fragmentSource = fragmentShader ? stripInactive(fragmentShader.source) : '';
			p.activeSources = vertexSource + '\n' + fragmentSource;
			p.uniforms = parseUniforms(vertexSource + '\n' + fragmentSource);
			p.attributes = parseAttributes(vertexSource);
			let location = api.attributeLocation;
			for (const attribute of p.attributes) {
				p.attributeLocations[attribute.name] = location++;
			}
			p.location = api.attributeLocation;
			records.push({
				op: 'link',
				program: p.id,
				failed: p.failed,
				vertexSource: vertexShader ? vertexShader.source : '',
				fragmentSource: fragmentShader ? fragmentShader.source : '',
				activeVertexSource: vertexSource,
				activeFragmentSource: fragmentSource,
				activeSource: p.activeSources,
				uniforms: p.uniforms
			});
		},
		getProgramParameter(p, k) {
			if (k === gl.LINK_STATUS || k === gl.VALIDATE_STATUS) return !p.failed;
			if (k === gl.ACTIVE_ATTRIBUTES) return p.attributes.length;
			if (k === gl.ACTIVE_UNIFORMS) return p.uniforms.length;
			throw Error('unhandled program parameter ' + k);
		},
		getProgramInfoLog(p) { return p.failed ? 'recorded device link failure' : ''; },
		getShaderParameter() { return true; },
		getShaderInfoLog() { return ''; },
		getShaderSource(s) { return s.source; },
		getError() { return 0; },
		getActiveAttrib(p, i) {
			const attribute = p.attributes[i];
			return { name: attribute.name, type: gl[attribute.type], size: 1 };
		},
		getAttribLocation(p, name) { return p.attributeLocations[name]; },
		getActiveUniform(p, i) {
			const uniform = p.uniforms[i];
			return { name: uniform.name, type: gl[uniform.type], size: uniform.size };
		},
		getUniformLocation(p, name) { return { program: p, name }; },
		useProgram(p) {
			if (p === null || p === undefined) {
				current = null;
				records.push({ op: 'program', program: null });
				return;
			}
			assert(!p.deleted, 'use deleted GL program');
			current = p;
			records.push({ op: 'program', program: p.id });
		},
		bindVertexArray(v) { vao = v; records.push({ op: 'vao', vao: v ? v.id : null }); },
		vertexAttribPointer(location, size, type, normalized, stride, offset) {
			assert(vao);
			vao.attributes.push(location);
			records.push({ op: 'attribute', vao: vao.id, location, size, type, normalized, stride, offset });
		},
		deleteProgram(p) { assert(!p.deleted, 'double program delete'); p.deleted = true; records.push({ op: 'deleteProgram', program: p.id }); },
		deleteVertexArray(v) { assert(!v.deleted, 'double VAO delete'); v.deleted = true; records.push({ op: 'deleteVAO', vao: v.id }); },
		deleteShader(s) { records.push({ op: 'deleteShader', shader: s.id }); },
		deleteTexture(t) { records.push({ op: 'deleteTexture', texture: t && t.id }); },
		deleteFramebuffer(f) { records.push({ op: 'deleteFramebuffer', framebuffer: f && f.id }); },
		deleteRenderbuffer(r) { records.push({ op: 'deleteRenderbuffer', renderbuffer: r && r.id }); },
		generateMipmap(target) { records.push({ op: 'generateMipmap', target }); },
		drawArrays(mode, start, count) {
			assert(current && !current.deleted);
			records.push({ op: 'draw', program: current.id, vao: vao ? vao.id : undefined, start, count, mode });
		},
		drawElements(mode, count, type, offset) {
			assert(current && !current.deleted);
			records.push({ op: 'draw', program: current.id, vao: vao ? vao.id : undefined, count, type, offset, mode });
		},
		drawArraysInstanced(mode, start, count, instanceCount) {
			assert(current && !current.deleted);
			records.push({ op: 'draw', program: current.id, vao: vao ? vao.id : undefined, start, count, instanceCount, mode });
		},
		drawElementsInstanced(mode, count, type, offset, instanceCount) {
			assert(current && !current.deleted);
			records.push({ op: 'draw', program: current.id, vao: vao ? vao.id : undefined, count, type, offset, instanceCount, mode });
		}
	};

	for (const name of ['uniform1f', 'uniform1fv', 'uniform1i', 'uniform1iv', 'uniform2f', 'uniform2fv', 'uniform2i', 'uniform2iv', 'uniform3f', 'uniform3fv', 'uniform3i', 'uniform3iv', 'uniform4f', 'uniform4fv', 'uniform4i', 'uniform4iv']) {
		api[name] = (location, ...args) => {
			assert(location && location.program === current, 'stale uniform location');
			records.push({ op: 'uniform', program: current.id, name: location.name, value: flattenValue(args), setter: name });
		};
	}

	for (const name of ['uniformMatrix2fv', 'uniformMatrix3fv', 'uniformMatrix4fv']) {
		api[name] = (location, transpose, value) => {
			assert(location && location.program === current, 'stale uniform location');
			records.push({ op: 'uniform', program: current.id, name: location.name, value: Array.from(value), setter: name });
		};
	}

	for (const name of ['activeTexture', 'texParameteri', 'texImage2D', 'texSubImage2D', 'texSubImage3D', 'texImage3D', 'compressedTexImage2D', 'pixelStorei', 'clearColor', 'clearDepth', 'clearStencil', 'enable', 'disable', 'colorMask', 'depthMask', 'depthFunc', 'stencilMask', 'stencilFunc', 'stencilFuncSeparate', 'stencilOp', 'stencilOpSeparate', 'frontFace', 'cullFace', 'blendEquation', 'blendEquationSeparate', 'blendFunc', 'blendFuncSeparate', 'lineWidth', 'polygonOffset', 'scissor', 'viewport', 'bindBuffer', 'bufferData', 'bufferSubData', 'deleteBuffer', 'enableVertexAttribArray', 'disableVertexAttribArray', 'vertexAttribDivisor', 'vertexAttribIPointer', 'bindFramebuffer', 'bindRenderbuffer', 'renderbufferStorage', 'renderbufferStorageMultisample', 'framebufferTexture2D', 'framebufferTextureLayer', 'framebufferRenderbuffer', 'drawBuffers', 'readPixels', 'clear', 'flush']) {
		api[name] = (...args) => records.push({ op: name, args: args.map(x => ArrayBuffer.isView(x) ? Array.from(x) : x && x.id !== undefined ? x.id : x) });
	}

	api.bindTexture = (type, texture) => records.push({
		op: 'bindTexture',
		type,
		slot: activeSlot,
		texture: texture && texture.id !== undefined ? texture.id : texture
	});

	api.activeTexture = (slot) => {
		activeSlot = slot;
		records.push({ op: 'activeTexture', slot });
	};

	const gl = new Proxy(api, {
		get(t, k) {
			if (k in t) return t[k];
			if (typeof k === 'string' && /^[A-Z][A-Z0-9_]*$/.test(k)) return t[k] = constant++;
			throw Error('unimplemented device member ' + String(k));
		}
	});

	return { gl, records };
}
