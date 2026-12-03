/*!
 * JsRender CSP bytecode entry (offline precompile + CSP-safe runtime)
 * ===================================================================
 *
 * This module adds a second, CSP-friendly compilation path to the same
 * JsRender runtime that ships in jsrender-node.js / jsrender.js:
 *
 *   - Offline entry:   JsRenderCsp.precompile(markup, options)
 *                      JsRenderCsp.precompileBundle({ name: markup, ... })
 *     Compiles the restricted template/expression grammar into a versioned,
 *     JSON-round-trippable bytecode artifact. No Function/eval is used by the
 *     compiler either; unsupported syntax is rejected with a template position.
 *
 *   - Page runtime:    const rt = JsRenderCsp.loadArtifact(jsonOrObject);
 *                      rt.render('templateName', data, helpersOrContext);
 *     Validates version/opcodes/operands and executes the bytecode with a small
 *     stack interpreter. It never calls eval, the Function constructor, or
 *     inserts <script> nodes. Tag/for/if/include/converter/helper semantics are
 *     provided by JsRender's own view/tag runtime (jsr.views.sub._tag etc.), so
 *     this is a new frontend for the same engine, not a second template engine.
 *
 * Isomorphic entry:
 *   Node:   const csp = require('./csp/jsrender-csp.js'); // wires jsrender-node.js
 *   Browser: load jsrender.js then this file via <script>; window.JsRenderCsp
 *            is created against window.jsrender. The exact same file is used in
 *            both environments and exports the same API.
 *
 * Artifact shape (version 1):
 *   {
 *     format: 'jsrender-csp-bytecode', version: 1, entry: 'p0',
 *     programs: [ { id, publicName, markup, uv, childIds, code: [ ...ops ] } ]
 *   }
 */

(function (root, factory) {
	'use strict';
	if (typeof module === 'object' && module.exports) {
		// Node / CommonJS entry. The Node build of JsRender is the same runtime
		// object used by the legacy compile path (module cache makes it shared).
		module.exports = factory(require('../jsrender-node.js'));
	} else if (typeof define === 'function' && typeof define.amd === 'object' && define.amd) {
		define(['jsrender'], function (jsr) {
			return factory(jsr);
		});
	} else {
		// Browser plain-script entry: jsrender.js must define window.jsrender first.
		root.JsRenderCsp = factory(root.jsrender);
	}
})(typeof globalThis !== 'undefined' ? globalThis : (typeof self !== 'undefined' ? self : this), function (jsr) {
	'use strict';

	var FORMAT = 'jsrender-csp-bytecode';
	var VERSION = 1;
	var COMPILER_NAME = 'jsrender-csp-precompile';

	// Opcodes are part of the on-disk/JSON contract. The runtime dispatch table
	// and the validator share these sets; an unknown opcode is a validation error.
	var STMT_OPS = {
		text: 1,      // ["text", string]                                  raw markup text
		val: 1,       // ["val", exprCode]                                 {{:expr}} (null/undefined -> "")
		html: 1,      // ["html", exprCode]                                {{>expr}} HTML-escaped
		cvt: 2,       // ["cvt", converterName, exprCode]                 {{converter:expr}}
		tag: 1        // ["tag", tagName, ctxDescriptors[]]                {{tag ...}} / if/for/include
	};

	var EXPR_OPS = {
		lit: 1,               // ["lit", jsonValue]
		rootData: 0,          // push current data argument
		rootView: 0,          // push current View
		helper: 1,             // ["helper", name] -> view.ctxPrm(name) (registry/context only)
		get: 1,               // ["get", key(string|number)] plain member access
		getk: 0,              // pop key, pop object, push object[key]
		pop: 0,
		jmpf: 1,              // ["jmpf", targetPc] branch if top is falsy (value kept)
		jmpt: 1,              // ["jmpt", targetPc] branch if top is truthy (value kept)
		jmp: 1,               // ["jmp", targetPc]
		bin: 1,               // ["bin", op]
		un: 1,                // ["un", op]
		callHelper: 2,        // ["callHelper", name, argCodes[]] registry-bound helper call
		callHelperMethod: 3   // ["callHelperMethod", root, segments[], argCodes[]]
	};

	var BIN_OPS = {
		'+': 1, '-': 1, '*': 1, '/': 1, '%': 1,
		'===': 1, '!==': 1, '==': 1, '!=': 1,
		'<': 1, '>': 1, '<=': 1, '>=': 1
	};
	var UN_OPS = { '!': 1, '-': 1, '+': 1 };

	// Property segments that could escape the data/helper object graph. The legacy
	// engine blocks `constructor` in path tokens (sub._sq / parsePath); the CSP
	// compiler/validator reject these segments outright. Lookups must use
	// hasOwnProperty: a plain object's inherited `toString`/`hasOwnProperty`
	// would otherwise read as a truthy "forbidden" entry.
	var FORBIDDEN_SEGMENTS = { constructor: 1, __proto__: 1, prototype: 1 };
	function isForbiddenSegment(key) {
		return typeof key === 'string' && Object.prototype.hasOwnProperty.call(FORBIDDEN_SEGMENTS, key);
	}
	var NAME_RE = /^[A-Za-z_$][\w$]*$/;

	// ------------------------------------------------------------------
	// Errors
	// ------------------------------------------------------------------

	function CspError(message) {
		var e = new Error(message);
		e.name = 'JsRender CSP Error';
		return e;
	}

	function CspCompileError(message, meta) {
		// Match the legacy compile-error attribution: name/message prefix are the
		// same JsRender Syntax error shape, with CSP location metadata attached.
		var err;
		if (jsr && jsr.views && jsr.views.sub && jsr.views.sub.Err) {
			err = new jsr.views.sub.Err('Syntax error\n' + message);
		} else {
			err = new Error('Syntax error\n' + message);
			err.name = 'JsRender Error';
		}
		err.csp = true;
		if (meta) {
			err.templateName = meta.templateName;
			err.offset = meta.offset;
			err.line = meta.line;
			err.column = meta.column;
		}
		return err;
	}

	function CspArtifactError(message) {
		var e = CspError('Invalid JsRender CSP artifact: ' + message);
		e.name = 'JsRender CSP Artifact Error';
		return e;
	}

	function lineColumn(markup, offset) {
		var line = 1, col = 1, i = 0;
		offset = Math.max(0, Math.min(offset, markup.length));
		for (; i < offset; i++) {
			if (markup[i] === '\n') { line++; col = 1; } else { col++; }
		}
		return { line: line, column: col };
	}

	function positionSnippet(markup, offset) {
		var lc = lineColumn(markup, offset);
		var lineStart = markup.lastIndexOf('\n', Math.max(0, offset - 1)) + 1;
		var lineEnd = markup.indexOf('\n', offset);
		if (lineEnd === -1) { lineEnd = markup.length; }
		var lineText = markup.slice(lineStart, lineEnd).replace(/\r$/, '');
		var caret = lc.column - 1;
		return 'at line ' + lc.line + ' column ' + lc.column + ' (offset ' + offset + ')\n' +
			lineText + '\n' + new Array(caret + 1).join(' ') + '^';
	}

	function compileFail(markup, offset, templateName, reason) {
		throw CspCompileError(
			'[csp-precompile] ' + reason + ' in template "' + (templateName || 'unnamed') + '"\n' +
			positionSnippet(markup, offset),
			{ templateName: templateName || 'unnamed', offset: offset, line: lineColumn(markup, offset).line, column: lineColumn(markup, offset).column }
		);
	}

	// Pull the human-readable reason out of an expression compiler error so it can
	// be re-attributed to the enclosing template tag location without nesting.
	function exprReason(e) {
		return String(e && e.message || e)
			.replace(/^Syntax error\n/, '')
			.replace(/^\[csp-precompile\]\s*/, '');
	}

	// ------------------------------------------------------------------
	// Safe expression compiler
	//
	// Grammar (the exact supported scope):
	//   expr        := ternary
	//   ternary     := or ('?' ternary ':' ternary)?
	//   or          := and ('||' and)*                 (short circuit)
	//   and         := equality ('&&' equality)*       (short circuit)
	//   equality    := rel (('==='|'!=='|'=='|'!=') rel)*
	//   rel         := add (('<'|'>'|'<='|'>=') add)*
	//   add         := mul (('+'|'-') mul)*
	//   mul         := unary (('*'|'/'|'%') unary)*
	//   unary       := ('!'|'-'|'+') unary | postfix
	//   postfix     := primary ('.' ident | '[' keyExpr ']')*  (+ helper calls)
	//   primary     := literal | '(' expr ')' | path
	//   path        := dataPath(ident...) | '#viewPath...' | '~helperPath...'
	//   call        := '~name' ('.' staticIdent)* '(' args? ')'
	//
	// Rejected at compile time: arbitrary object method calls on data/view paths,
	// assignment, `new`, dynamic/eval/Function calls, optional chaining, etc.
	// ------------------------------------------------------------------

	function tokenizeExpression(src) {
		var tokens = [], i = 0, n = src.length;
		function push(type, value, start) { tokens.push({ type: type, value: value, start: start }); }
		while (i < n) {
			var ch = src[i];
			if (ch === ' ' || ch === '\t' || ch === '\r' || ch === '\n') { i++; continue; }
			var start = i;
			if (ch === "'" || ch === '"') {
				var quote = ch, j = i + 1, out = '', closed = false;
				while (j < n) {
					var c = src[j];
					if (c === '\\' && j + 1 < n) {
						var e = src[j + 1];
						out += e === 'n' ? '\n' : e === 'r' ? '\r' : e === 't' ? '\t' : e;
						j += 2;
						continue;
					}
					if (c === quote) { closed = true; j++; break; }
					out += c; j++;
				}
				if (!closed) { throw exprError(src, start, 'unterminated string literal'); }
				push('string', out, start);
				i = j;
				continue;
			}
			if (/[0-9]/.test(ch) || (ch === '.' && /[0-9]/.test(src[i + 1] || ''))) {
				var m = /^\d+(?:\.\d+)?(?:[eE][+-]?\d+)?/.exec(src.slice(i));
				push('number', Number(m[0]), start);
				i += m[0].length;
				continue;
			}
			if (/[A-Za-z_$]/.test(ch)) {
				var mm = /^[A-Za-z_$][\w$]*/.exec(src.slice(i));
				push('ident', mm[0], start);
				i += mm[0].length;
				continue;
			}
			var three = src.slice(i, i + 3);
			if (three === '===' || three === '!==') { push('op', three, start); i += 3; continue; }
			var two = src.slice(i, i + 2);
			if (two === '==' || two === '!=' || two === '<=' || two === '>=' || two === '&&' || two === '||') {
				push('op', two, start); i += 2; continue;
			}
			if ('+-*/%!<>:?().,[]~#='.indexOf(ch) !== -1) {
				push('punct', ch, start); i++; continue;
			}
			throw exprError(src, start, 'unexpected character "' + ch + '"');
		}
		return tokens;
	}

	function exprError(src, offset, reason) {
		return CspCompileError(
			'[csp-precompile] ' + reason + ' in expression: ' + JSON.stringify(src) + '\n' +
			positionSnippet(src, offset),
			{ offset: offset }
		);
	}

	// Compile one expression source to a self-contained stack bytecode array.
	// Returns { code, viewNonIndex }.
	function compileExpression(src) {
		var tokens = tokenizeExpression(src);
		var pos = 0;
		var code = [];
		// Mirrors buildCode's /view.(?!index)/ test on generated code: any
		// view.<member> other than view.index, or any view.ctxPrm(...) helper
		// call (helper access compiles to view.ctxPrm), forces useViews=true.
		var viewUse = false;

		function peek() { return tokens[pos]; }
		function next() { return tokens[pos++]; }
		function expectPunct(ch) {
			var t = peek();
			if (!t || t.type !== 'punct' || t.value !== ch) {
				throw exprError(src, t ? t.start : src.length, 'expected "' + ch + '" but found ' + (t ? JSON.stringify(t.value) : 'end of expression'));
			}
			return next();
		}
		function expectIdent() {
			var t = peek();
			if (!t || t.type !== 'ident') {
				throw exprError(src, t ? t.start : src.length, 'expected an identifier but found ' + (t ? JSON.stringify(t.value) : 'end'));
			}
			next();
			return t.value;
		}
		function emit(op) { code.push(op); return code.length - 1; }
		// Compile a nested expression (call arguments / bracket keys) into its own
		// code array so jump targets stay local and the validator can recurse.
		function subCode(fn) {
			var saved = code;
			code = [];
			fn();
			var result = code;
			code = saved;
			return result;
		}

		function parseLiteral() {
			var t = next();
			if (t.type === 'string') { emit(['lit', t.value]); return; }
			if (t.type === 'number') { emit(['lit', t.value]); return; }
			if (t.type === 'ident' && (t.value === 'true' || t.value === 'false' || t.value === 'null')) {
				emit(['lit', t.value === 'true' ? true : t.value === 'false' ? false : null]);
				return;
			}
			throw exprError(src, t.start, 'unsupported literal "' + t.value + '"');
		}

		function parsePathChain() {
			var head = next();
			var rootKind;       // 'data' | 'view' | 'helper'
			var helperRoot = null;
			var segs = [];      // { static: string|number } or { dyn: code }
			var call = null;    // { preSegs: string[], args: code[] }
			var callSeen = false;

			if (head.type === 'punct' && head.value === '~') {
				rootKind = 'helper';
				helperRoot = expectIdent();
				if (isForbiddenSegment(helperRoot)) {
					throw exprError(src, head.start, 'forbidden path segment "' + helperRoot + '"');
				}
			} else if (head.type === 'punct' && head.value === '#') {
				rootKind = 'view';
				var vt = peek();
				if (vt && vt.type === 'ident') {
					next();
					segs.push({ static: vt.value, at: vt.start });
				}
			} else if (head.type === 'ident') {
				rootKind = 'data';
				segs.push({ static: head.value, at: head.start });
			} else {
				throw exprError(src, head.start, 'expected a property path or literal');
			}

			for (;;) {
				var t = peek();
				if (t && t.type === 'punct' && t.value === '.') {
					next();
					var keyTok = peek();
					var key = expectIdent();
					if (isForbiddenSegment(key)) {
						throw exprError(src, keyTok ? keyTok.start : t.start, 'forbidden path segment "' + key + '"');
					}
					segs.push({ static: key, at: keyTok ? keyTok.start : t.start });
				} else if (t && t.type === 'punct' && t.value === '[') {
					next();
					var kt = peek();
					if (kt && (kt.type === 'string' || kt.type === 'number')) {
						next();
						if (typeof kt.value === 'string' && isForbiddenSegment(kt.value)) {
							throw exprError(src, kt.start, 'forbidden path segment "' + kt.value + '"');
						}
						segs.push({ static: kt.value, at: kt.start });
						expectPunct(']');
					} else {
						var keyCode = subCode(parseTernary);
						expectPunct(']');
						segs.push({ dyn: keyCode });
					}
				} else if (t && t.type === 'punct' && t.value === '(') {
					if (callSeen) {
						throw exprError(src, t.start, 'chained calls on call results are outside the CSP expression scope');
					}
					next();
					var argCodes = [];
					if (!(peek() && peek().type === 'punct' && peek().value === ')')) {
						argCodes.push(subCode(parseTernary));
						while (peek() && peek().type === 'punct' && peek().value === ',') {
							next();
							argCodes.push(subCode(parseTernary));
						}
					}
					expectPunct(')');
					if (rootKind !== 'helper') {
						throw exprError(src, t.start,
							'function calls are only allowed on registered helpers (~name(...)); arbitrary object methods, constructors and dynamic calls are not supported');
					}
					var preSegs = segs.slice();
					for (var s = 0; s < preSegs.length; s++) {
						if (!('static' in preSegs[s]) || typeof preSegs[s].static !== 'string') {
							throw exprError(src, t.start, 'dynamic member keys on helper calls are not supported');
						}
					}
					call = { preSegs: preSegs.map(function (sg) { return sg.static; }), args: argCodes };
					callSeen = true;
					// A call is the last "operation" of the callee chain; further
					// member reads below are plain property accesses on its result.
					segs = [];
				} else {
					break;
				}
			}

			if (call) {
				viewUse = true; // call compiles to view.ctxPrm(...)
				if (call.preSegs.length === 0) {
					emit(['callHelper', helperRoot, call.args]);
				} else {
					emit(['callHelperMethod', helperRoot, call.preSegs, call.args]);
				}
			} else if (rootKind === 'helper') {
				viewUse = true; // ~name compiles to view.ctxPrm("name")
				emit(['helper', helperRoot]);
				emitSegments(segs);
			} else if (rootKind === 'view') {
				// '#data' is lowered to the data argument by the legacy compiler too
				// (generated code rewrites view.data -> data).
				if (segs.length === 1 && segs[0].static === 'data') {
					emit(['rootData']);
				} else {
					emit(['rootView']);
					emitSegments(segs);
					if (segs.length && segs[0].static !== 'index') { viewUse = true; }
				}
			} else {
				emit(['rootData']);
				emitSegments(segs);
			}
		}

		function emitSegments(segs) {
			for (var i = 0; i < segs.length; i++) {
				var sg = segs[i];
				if ('dyn' in sg) {
					// Splice the bracket-key expression's ops into this code stream,
					// shifting any jump targets to the parent stream offsets.
					var base = code.length;
					for (var k = 0; k < sg.dyn.length; k++) {
						var dop = sg.dyn[k];
						if (dop[0] === 'jmpf' || dop[0] === 'jmpt' || dop[0] === 'jmp') { dop[1] += base; }
						code.push(dop);
					}
					emit(['getk']);
				} else {
					emit(['get', sg.static]);
				}
			}
		}

		function parsePrimary() {
			var t = peek();
			if (!t) { throw exprError(src, src.length, 'unexpected end of expression'); }
			if (t.type === 'string' || t.type === 'number' ||
				(t.type === 'ident' && (t.value === 'true' || t.value === 'false' || t.value === 'null'))) {
				parseLiteral();
			} else if (t.type === 'punct' && t.value === '(') {
				next();
				parseTernary();
				expectPunct(')');
			} else if (t.type === 'ident' || (t.type === 'punct' && (t.value === '~' || t.value === '#'))) {
				parsePathChain();
			} else {
				throw exprError(src, t.start, 'unexpected token ' + JSON.stringify(t.value));
			}
		}

		function parseUnary() {
			var t = peek();
			if (t && t.type === 'punct' && (t.value === '!' || t.value === '-' || t.value === '+')) {
				next();
				parseUnary();
				emit(['un', t.value]);
			} else {
				parsePrimary();
			}
		}

		function binaryLevel(sub, ops, opName) {
			sub();
			for (;;) {
				var t = peek();
				if (t && t.type === 'op' && ops[t.value]) {
					next();
					sub();
					emit(['bin', t.value]);
				} else if (t && t.type === 'punct' && ops[t.value]) {
					next();
					sub();
					emit(['bin', t.value]);
				} else { break; }
			}
		}

		function parseMul() { binaryLevel(parseUnary, { '*': 1, '/': 1, '%': 1 }); }
		function parseAdd() { binaryLevel(parseMul, { '+': 1, '-': 1 }); }
		function parseRel() { binaryLevel(parseAdd, { '<': 1, '>': 1, '<=': 1, '>=': 1 }); }
		function parseEquality() { binaryLevel(parseRel, { '===': 1, '!==': 1, '==': 1, '!=': 1 }); }

		function parseAnd() {
			parseEquality();
			for (;;) {
				var t = peek();
				if (t && t.type === 'op' && t.value === '&&') {
					next();
					var jmp = emit(['jmpf', -1]); // falsy: keep left value and branch
					emit(['pop']);                  // truthy: discard left
					parseEquality();
					code[jmp][1] = code.length;
				} else { break; }
			}
		}

		function parseOr() {
			parseAnd();
			for (;;) {
				var t = peek();
				if (t && t.type === 'op' && t.value === '||') {
					next();
					var jmp = emit(['jmpt', -1]); // truthy: keep left value and branch
					emit(['pop']);                // falsy: discard left
					parseAnd();
					code[jmp][1] = code.length;
				} else { break; }
			}
		}

		function parseTernary() {
			parseOr();
			var t = peek();
			if (t && t.type === 'punct' && t.value === '?') {
				next();
				var jmpElse = emit(['jmpf', -1]);
				emit(['pop']);
				parseTernary();
				var jmpEnd = emit(['jmp', -1]);
				code[jmpElse][1] = code.length;
				expectPunct(':');
				emit(['pop']); // discard condition on the falsy path
				parseTernary();
				code[jmpEnd][1] = code.length;
			}
		}

		parseTernary();
		if (pos < tokens.length) {
			var rest = tokens[pos];
			throw exprError(src, rest.start, 'unexpected token ' + JSON.stringify(rest.value) +
				' (assignment, `new`, dynamic evaluation and other JS syntax are outside the CSP expression scope)');
		}
		if (code.length === 0) { throw exprError(src, 0, 'empty expression'); }
		return { code: code, viewNonIndex: viewUse };
	}

	// ------------------------------------------------------------------
	// Tag parameter splitting (whitespace separated segments at depth 0)
	// ------------------------------------------------------------------

	// Split the parameter string of a block/custom tag into argument segments.
	// JsRender's rPrm tokenizer consumes whitespace that is adjacent to an
	// operator as part of one expression token (e.g. `score > 90` or
	// `a + b`); only depth-0 whitespace runs not glued to an operator separate
	// tag arguments / named parameters.
	function splitTagSegments(params) {
		var segments = [];
		var i = 0, n = params.length, start = 0, depth = 0, quote = null;
		function isOpChar(ch) { return '+-*/%<>=!&|?:'.indexOf(ch) !== -1; }
		while (i < n) {
			var ch = params[i];
			if (quote) {
				if (ch === '\\') { i += 2; continue; }
				if (ch === quote) { quote = null; }
				i++;
				continue;
			}
			if (ch === '"' || ch === "'") { quote = ch; i++; continue; }
			if (ch === '(' || ch === '[') { depth++; i++; continue; }
			if (ch === ')' || ch === ']') { depth--; i++; continue; }
			if (/\s/.test(ch) && depth === 0) {
				var j = i;
				while (j < n && /\s/.test(params[j])) { j++; }
				var before = params[i - 1] || '';
				var after = params[j] || '';
				if (!isOpChar(before) && !isOpChar(after)) {
					if (i > start) { segments.push(params.slice(start, i).trim()); }
					start = j;
				}
				i = j;
				continue;
			}
			i++;
		}
		if (quote) { throw CspCompileError('unterminated quote in tag parameters: ' + params); }
		if (depth !== 0) { throw CspCompileError('unbalanced parentheses/brackets in tag parameters: ' + params); }
		if (start < n) { segments.push(params.slice(start).trim()); }
		return segments.filter(Boolean);
	}

	function findParamEquals(seg) {
		var depth = 0, quote = null, i, ch;
		for (i = 0; i < seg.length; i++) {
			ch = seg[i];
			if (quote) {
				if (ch === '\\') { i++; continue; }
				if (ch === quote) { quote = null; }
				continue;
			}
			if (ch === '"' || ch === "'") { quote = ch; continue; }
			if (ch === '(' || ch === '[') { depth++; continue; }
			if (ch === ')' || ch === ']') { depth--; continue; }
			if (ch === '=' && depth === 0) {
				var prev = seg[i - 1] || '', next = seg[i + 1] || '';
				if (prev !== '=' && prev !== '!' && prev !== '<' && prev !== '>' && next !== '=') {
					return i;
				}
			}
		}
		return -1;
	}

	// Parse the parameter string of a block/custom tag into a ctx descriptor.
	function parseTagParams(params, markup, matchIndex, templateName) {
		var desc = { args: [], pa: [], props: [], pp: {}, ctx: [], pc: {}, err: null, uv: false };
		var segments = splitTagSegments(params);
		for (var si = 0; si < segments.length; si++) {
			var seg = segments[si];
			var eq = findParamEquals(seg);
			if (eq > 0) {
				var lhs = seg.slice(0, eq).trim();
				var rhs = seg.slice(eq + 1).trim();
				var ctxPrm = lhs.charAt(0) === '~';
				var keyToken = ctxPrm ? lhs.slice(1) : lhs;
				if (NAME_RE.test(keyToken)) {
					var compiled;
					try {
						compiled = compileExpression(rhs);
					} catch (e) {
						if (e && e.csp) {
							// Re-attribute to the tag location in the template.
							compileFail(markup, matchIndex, templateName, exprReason(e));
						}
						throw e;
					}
					desc.uv = desc.uv || compiled.viewNonIndex || true; // named param -> useViews hint
					if (keyToken === 'onerror') {
						desc.err = compiled.code;
					} else if (ctxPrm) {
						desc.ctx.push({ k: keyToken, e: compiled.code });
						desc.pc[keyToken] = rhs;
					} else {
						desc.props.push({ k: keyToken, e: compiled.code });
						desc.pp[keyToken] = rhs;
					}
					continue;
				}
			}
			// Positional argument (may itself be a rich expression).
			var argCompiled;
			try {
				argCompiled = compileExpression(seg);
			} catch (e) {
				if (e && e.csp) {
					compileFail(markup, matchIndex, templateName, exprReason(e));
				}
				throw e;
			}
			desc.args.push(argCompiled.code);
			desc.pa.push(seg);
			desc.uv = desc.uv || argCompiled.viewNonIndex;
		}
		return desc;
	}

	// ------------------------------------------------------------------
	// Markup -> bytecode program compiler (JsRender rTag-compatible parse)
	// ------------------------------------------------------------------

	// Same tag tokenizer as jsrender's default delimiters ("{{" "}}"), with the
	// identical capture-group layout so block nesting/else matching follows the
	// legacy parser exactly.
	var R_TAG = new RegExp(
		'(?:' +
			'\\{(\\^)?\\{(?:(\\w+(?=[\\/\\s\\}]))|(\\w+)?(:)|(>)|(\\*))\\s*((?:[^\\}]|\\}(?!\\}))*?)(\\/)?' +
		'|' +
			'\\{(\\^)?\\{(?:(?:\\/(\\w+))\\s*|!--[\\s\\S]*?--)' +
		')\\}\\}',
		'g'
	);

	function compileBundle(templates, options) {
		options = options || {};
		var bundle = {
			format: FORMAT,
			version: VERSION,
			compiler: COMPILER_NAME,
			programs: [],
			entry: null
		};
		var list;
		if (Array.isArray(templates)) {
			list = templates.map(function (t) { return typeof t === 'string' ? { name: null, markup: t } : t; });
		} else {
			list = Object.keys(templates).map(function (name) { return { name: name, markup: templates[name] }; });
		}
		if (!list.length) { throw CspError('precompileBundle requires at least one template'); }

		list.forEach(function (t, rootIndex) {
			var name = t.name || options.name || ('template_' + rootIndex);
			var root = compileRegion(t.markup, name, bundle, true, options);
			if (!bundle.entry) { bundle.entry = root.id; }
		});
		finalizeProgramUv(bundle);
		if (options.entry && bundle.programs.some(function (p) { return p.id === options.entry || p.publicName === options.entry; })) {
			var entryProg = bundle.programs.find(function (p) { return p.id === options.entry || p.publicName === options.entry; });
			bundle.entry = entryProg.id;
		}
		return bundle;
	}

	function tagRegistryFlow(tagName) {
		// Mirror buildCode's useViews rule: a tag whose registered definition is
		// not `flow` forces the full View infrastructure.
		try {
			var tags = jsr && jsr.views && jsr.views.tags;
			var def = tags && tags[tagName];
			return !(def && def.flow);
		} catch (e) { return true; }
	}

	// Whether an expression bytecode forces the full View infrastructure,
	// matching buildCode's /view.(?!index)/ test on generated code plus the
	// view.ctxPrm(...) calls emitted for every ~helper reference/call.
	function exprForcesViews(code) {
		for (var i = 0; i < code.length; i++) {
			var op = code[i];
			if (!Array.isArray(op)) { continue; }
			// Every helper reference/call compiles to view.ctxPrm(...).
			if (op[0] === 'helper' || op[0] === 'callHelper' || op[0] === 'callHelperMethod') {
				return true;
			}
			// `view.index` is the only view member the legacy regex excludes.
			if (op[0] === 'rootView' &&
				!(code[i + 1] && Array.isArray(code[i + 1]) && code[i + 1][0] === 'get' && code[i + 1][1] === 'index')) {
				return true;
			}
		}
		return false;
	}

	function ctxDescForcesViews(d) {
		// A non-empty props/ctx code fragment makes buildCode's params[1]/[2]
		// truthy, exactly like the legacy heuristic.
		if (d.props.length || d.ctx.length) { return true; }
		var exprs = d.args.slice();
		d.props.forEach(function (p) { exprs.push(p.e); });
		d.ctx.forEach(function (c) { exprs.push(c.e); });
		if (d.err) { exprs.push(d.err); }
		for (var i = 0; i < exprs.length; i++) {
			if (Array.isArray(exprs[i]) && exprForcesViews(exprs[i])) { return true; }
		}
		return false;
	}

	// Compute each program's `uv` (tmpl.useViews) exactly as the legacy compiler
	// does: the program's own nodes force it (view expressions beyond #index,
	// helper access, named/ctx params, non-flow tags), and buildCode propagates
	// a compiled child template's useViews back to its parent.
	function finalizeProgramUv(bundle) {
		var byId = new Map(bundle.programs.map(function (p) { return [p.id, p]; }));
		var own = new Map();
		bundle.programs.forEach(function (p) {
			var uv = p.uv === true; // root seed: options.useViews
			p.code.forEach(function (ins) {
				if (ins[0] === 'val' || ins[0] === 'html') {
					if (exprForcesViews(ins[1])) { uv = true; }
				} else if (ins[0] === 'cvt') {
					if (exprForcesViews(ins[2])) { uv = true; }
				} else if (ins[0] === 'tag') {
					if (tagRegistryFlow(ins[1])) { uv = true; }
					ins[2].forEach(function (d) { if (ctxDescForcesViews(d)) { uv = true; } });
				}
			});
			own.set(p.id, uv);
		});
		var effective = new Map();
		function resolve(id) {
			if (effective.has(id)) { return effective.get(id); }
			var p = byId.get(id);
			var uv = own.get(id);
			p.childIds.forEach(function (cid) {
				if (byId.has(cid) && resolve(cid)) { uv = true; }
			});
			effective.set(id, uv);
			return uv;
		}
		bundle.programs.forEach(function (p) { p.uv = resolve(p.id); });
	}

	function compileRegion(markup, publicName, bundle, isRoot, options) {
		markup = String(markup == null ? '' : markup);
		var prog = {
			id: 'p' + bundle.programs.length,
			publicName: isRoot ? publicName : null,
			name: publicName,
			markup: markup,
			uv: !!(options && options.useViews),
			childIds: [],
			code: []
		};
		bundle.programs.push(prog);

		var code = prog.code;          // instruction array currently receiving nodes
		var currentProg = prog;       // program owning `code`
		var stack = [];                // open block frames
		var loc = 0;

		function normalizeText(text) {
			// Mirror tmplFn's rNewLine normalization (strip horizontal whitespace
			// directly before a line break; normalize CRLF/CR to LF).
			return text.replace(/[ \t]*(?:\r\n|\n|\r)/g, '\n');
		}

		function pushText(endIndex) {
			if (endIndex > loc) {
				code.push(['text', normalizeText(markup.slice(loc, endIndex))]);
			}
		}

		function newChildProgram(tagName, ctxDesc, ownerProg) {
			var child = {
				id: 'p' + bundle.programs.length,
				publicName: null,
				name: publicName + '/' + tagName + '#' + (ctxDesc._seq || 1),
				markup: markup,
				uv: false,
				childIds: [],
				code: []
			};
			bundle.programs.push(child);
			ownerProg.childIds.push(child.id);
			ctxDesc.tmpl = ownerProg.childIds.length; // 1-based index into owner tmpls[]
			ctxDesc._childId = child.id;
			return child;
		}

		markup.replace(R_TAG, function (all, bind, tagName, converter, colon, html, codeTag, params, slash, bind2, closeBlock, index) {
			// Every match first flushes preceding markup text (pushprecedingContent).
			pushText(index);
			loc = index + all.length;

			if (codeTag) {
				compileFail(markup, index, publicName,
					'{{* ...}} code tags execute arbitrary JavaScript and are not supported by the CSP bytecode entry; use a registered helper/tag instead');
			}
			if (bind || (slash && !tagName) || (params && params.slice(-1) === ':') || bind2) {
				compileFail(markup, index, publicName, 'invalid tag syntax: ' + all);
			}

			if (html) {
				// {{>expr}} -> HTML-escaped output
				var he = compileExpression((params || '').trim() || '#data');
				code.push(['html', he.code]);
				return;
			}

			if (closeBlock) {
				// {{/tag}}
				var frame = stack[stack.length - 1];
				if (!frame) {
					compileFail(markup, index, publicName, 'unmatched or missing {{/' + closeBlock + '}} (no open block tag)');
				}
				if (closeBlock !== frame.tag) {
					compileFail(markup, index, publicName,
						'{{' + frame.tag + '}} block has {{/' + closeBlock + '}} without {{' + frame.tag + '}}');
				}
				// Emit the grouped tag instruction (open tag + all else ctxs).
				frame.parentCode.push(['tag', frame.tag, frame.ctxs.map(serializeCtx)]);
				stack.pop();
				code = frame.parentCode;
				currentProg = frame.parentProg;
				return;
			}

			if (!tagName && !converter && !colon) {
				// Comment {{!-- ... --}} or an unrecognized construct: legacy parser
				// emits nothing for comments.
				return;
			}

			// Value / converter tags: {{:expr}} and {{conv:expr}}
			if (!tagName) {
				var exprSrc = (params || '').trim() || '#data';
				var ve;
				try { ve = compileExpression(exprSrc); }
				catch (e) {
					if (e && e.csp) { compileFail(markup, index, publicName, exprReason(e)); }
					throw e;
				}
				if (converter) {
					if (isForbiddenSegment(converter)) {
						compileFail(markup, index, publicName, 'forbidden converter name "' + converter + '"');
					}
					code.push(['cvt', converter, ve.code]);
				} else {
					code.push(['val', ve.code]);
				}
				return;
			}

			// Named block/tag.
			var rawParams = (params || '').replace(/\r\n|\n|\r/g, ' ');
			if (tagName === 'else') {
				if (/^if\s/.test((params || '').trim())) {
					compileFail(markup, index, publicName, 'For "{{else if expr}}" use "{{else expr}}"');
				}
				var elseFrame = stack[stack.length - 1];
				if (!elseFrame) {
					compileFail(markup, index, publicName, '"{{else}}" without a preceding open block tag');
				}
				var elseDesc = parseTagParams(rawParams, markup, index, publicName);
				elseDesc._seq = elseFrame.ctxs.length + 1;
				var elseChild = newChildProgram(elseFrame.tag, elseDesc, elseFrame.parentProg);
				elseFrame.ctxs.push(elseDesc);
				elseFrame.bodies.push(elseChild.code);
				code = elseChild.code;
				currentProg = elseChild;
				return;
			}

			var desc = parseTagParams(rawParams, markup, index, publicName);
			desc._seq = 1;
			var isSelfClosing = !!slash;
			var block = !isSelfClosing; // all non-self-closing named tags are block tags
			if (isForbiddenSegment(tagName)) {
				compileFail(markup, index, publicName, 'forbidden tag name "' + tagName + '"');
			}

			if (block) {
				var child = newChildProgram(tagName, desc, currentProg);
				var frame = {
					tag: tagName,
					ctxs: [desc],
					bodies: [child.code],
					parentCode: code,
					parentProg: currentProg,
					openIndex: index
				};
				stack.push(frame);
				code = child.code;
				currentProg = child;
			} else {
				// Self-closing tag: emit immediately with no content program.
				desc.tmpl = 0;
				delete desc._childId;
				code.push(['tag', tagName, [serializeCtx(desc)]]);
			}
		});

		// Flush trailing markup after the final tag match (mirrors the legacy
		// pushprecedingContent(markup.length) call after markup.replace).
		pushText(markup.length);

		if (stack.length) {
			var open = stack[stack.length - 1];
			compileFail(markup, open.openIndex || 0, publicName,
				'unmatched or missing {{/' + open.tag + '}} (block opened at the tag below)');
		}

		return prog;
	}

	function serializeCtx(desc) {
		// Strip compiler-only bookkeeping; the descriptor is pure JSON data.
		return {
			tmpl: desc.tmpl || 0,
			args: desc.args,
			pa: desc.pa,
			props: desc.props,
			pp: desc.pp,
			ctx: desc.ctx,
			pc: desc.pc,
			err: desc.err || null
		};
	}

	// ------------------------------------------------------------------
	// Artifact validation (version / opcodes / operands)
	// ------------------------------------------------------------------

	function isPlainJsonValue(v) {
		if (v === null || typeof v === 'string' || typeof v === 'boolean') { return true; }
		if (typeof v === 'number') { return isFinite(v); }
		if (Array.isArray(v)) { return v.every(isPlainJsonValue); }
		if (typeof v === 'object') {
			return Object.keys(v).every(function (k) { return isPlainJsonValue(v[k]); });
		}
		return false; // functions, undefined, symbols, bigint, ...
	}

	function validateExprCode(code, where) {
		if (!Array.isArray(code) || !code.length) { throw CspArtifactError(where + ': expression bytecode must be a non-empty array'); }
		for (var i = 0; i < code.length; i++) {
			var op = code[i];
			if (!Array.isArray(op) || typeof op[0] !== 'string') {
				throw CspArtifactError(where + '[' + i + ']: malformed instruction');
			}
			var name = op[0];
			if (!Object.prototype.hasOwnProperty.call(EXPR_OPS, name)) { throw CspArtifactError(where + '[' + i + ']: unknown expression opcode "' + name + '"'); }
			switch (name) {
				case 'lit':
					if (op.length !== 2 || !isPlainJsonValue(op[1])) { throw CspArtifactError(where + '[' + i + ']: lit operand must be JSON value'); }
					break;
				case 'get':
					if (op.length !== 2 || !(typeof op[1] === 'string' || typeof op[1] === 'number')) {
						throw CspArtifactError(where + '[' + i + ']: get key must be string/number');
					}
					if (typeof op[1] === 'string' && isForbiddenSegment(op[1])) {
						throw CspArtifactError(where + '[' + i + ']: forbidden segment "' + op[1] + '"');
					}
					break;
				case 'bin':
					if (op.length !== 2 || !Object.prototype.hasOwnProperty.call(BIN_OPS, op[1])) { throw CspArtifactError(where + '[' + i + ']: bad binary operator'); }
					break;
				case 'un':
					if (op.length !== 2 || !Object.prototype.hasOwnProperty.call(UN_OPS, op[1])) { throw CspArtifactError(where + '[' + i + ']: bad unary operator'); }
					break;
				case 'jmpf': case 'jmpt': case 'jmp':
					if (op.length !== 2 || typeof op[1] !== 'number' || op[1] < 0 || op[1] > code.length) {
						throw CspArtifactError(where + '[' + i + ']: jump target out of range');
					}
					break;
				case 'helper':
					if (op.length !== 2 || typeof op[1] !== 'string' || !NAME_RE.test(op[1]) || isForbiddenSegment(op[1])) {
						throw CspArtifactError(where + '[' + i + ']: bad helper name');
					}
					break;
				case 'callHelper':
					if (op.length !== 3 || typeof op[1] !== 'string' || !NAME_RE.test(op[1]) || isForbiddenSegment(op[1]) || !Array.isArray(op[2])) {
						throw CspArtifactError(where + '[' + i + ']: bad callHelper operands');
					}
					op[2].forEach(function (ac, j) { validateExprCode(ac, where + '[' + i + '].arg' + j); });
					break;
				case 'callHelperMethod':
					if (op.length !== 4 || typeof op[1] !== 'string' || !NAME_RE.test(op[1]) ||
						!Array.isArray(op[2]) || !op[2].length || !Array.isArray(op[3])) {
						throw CspArtifactError(where + '[' + i + ']: bad callHelperMethod operands');
					}
					op[2].forEach(function (seg) {
						if (typeof seg !== 'string' || !NAME_RE.test(seg) || isForbiddenSegment(seg)) {
							throw CspArtifactError(where + '[' + i + ']: bad helper method segment');
						}
					});
					op[3].forEach(function (ac, j) { validateExprCode(ac, where + '[' + i + '].arg' + j); });
					break;
				default:
					// zero-operand ops (rootData/rootView/getk/pop)
					if (op.length !== 1) { throw CspArtifactError(where + '[' + i + ']: ' + name + ' takes no operands'); }
			}
		}
	}

	function validateCtxDesc(d, where, childCount) {
		if (!d || typeof d !== 'object' || Array.isArray(d)) { throw CspArtifactError(where + ': ctx descriptor must be object'); }
		if (typeof d.tmpl !== 'number' || d.tmpl < 0 || d.tmpl > childCount) {
			throw CspArtifactError(where + ': tmpl index ' + d.tmpl + ' out of range (0..' + childCount + ')');
		}
		if (!Array.isArray(d.args) || !Array.isArray(d.pa)) { throw CspArtifactError(where + ': args/pa must be arrays'); }
		d.args.forEach(function (e, i) { validateExprCode(e, where + '.args[' + i + ']'); });
		if (!Array.isArray(d.props) || !d.pp || typeof d.pp !== 'object' || Array.isArray(d.pp)) {
			throw CspArtifactError(where + ': props/pp must be ordered array/object');
		}
		var propKeys = {};
		d.props.forEach(function (p, i) {
			if (!p || typeof p.k !== 'string' || !isPlainJsonValue(p.k) || !Array.isArray(p.e)) {
				throw CspArtifactError(where + '.props[' + i + ']: bad prop pair');
			}
			if (propKeys[p.k]) { throw CspArtifactError(where + '.props: duplicate key "' + p.k + '"'); }
			propKeys[p.k] = 1;
			validateExprCode(p.e, where + '.props[' + i + '].e');
		});
		if (!Array.isArray(d.ctx) || !d.pc || typeof d.pc !== 'object') { throw CspArtifactError(where + ': ctx/pc malformed'); }
		d.ctx.forEach(function (c, i) {
			if (!c || typeof c.k !== 'string' || !Array.isArray(c.e)) { throw CspArtifactError(where + '.ctx[' + i + ']: bad ctx pair'); }
			validateExprCode(c.e, where + '.ctx[' + i + '].e');
		});
		if (d.err !== null && d.err !== undefined) { validateExprCode(d.err, where + '.err'); }
		// Raw source metadata must be JSON strings/arrays (never functions).
		d.pa.forEach(function (s, i) { if (typeof s !== 'string') { throw CspArtifactError(where + '.pa[' + i + '] must be string'); } });
		Object.keys(d.pp).forEach(function (k) { if (typeof d.pp[k] !== 'string') { throw CspArtifactError(where + '.pp.' + k + ' must be string'); } });
		Object.keys(d.pc).forEach(function (k) { if (typeof d.pc[k] !== 'string') { throw CspArtifactError(where + '.pc.' + k + ' must be string'); } });
	}

	function validateProgram(p, idSet) {
		var where = 'program ' + (p && p.id);
		if (!p || typeof p !== 'object' || Array.isArray(p)) { throw CspArtifactError('program must be object'); }
		if (typeof p.id !== 'string' || !p.id) { throw CspArtifactError('program.id must be non-empty string'); }
		if (idSet.has(p.id)) { throw CspArtifactError('duplicate program id "' + p.id + '"'); }
		idSet.add(p.id);
		if (!Array.isArray(p.code)) { throw CspArtifactError(where + ': code must be array'); }
		if (!Array.isArray(p.childIds)) { throw CspArtifactError(where + ': childIds must be array'); }
		if (typeof p.uv !== 'boolean') { throw CspArtifactError(where + ': uv must be boolean'); }
		p.childIds.forEach(function (id) { if (typeof id !== 'string') { throw CspArtifactError(where + ': child id must be string'); } });

		for (var i = 0; i < p.code.length; i++) {
			var ins = p.code[i];
			var w = where + '.code[' + i + ']';
			if (!Array.isArray(ins) || typeof ins[0] !== 'string') { throw CspArtifactError(w + ': malformed instruction'); }
			var op = ins[0];
			if (!Object.prototype.hasOwnProperty.call(STMT_OPS, op)) { throw CspArtifactError(w + ': unknown statement opcode "' + op + '"'); }
			if (op === 'text') {
				if (ins.length !== 2 || typeof ins[1] !== 'string') { throw CspArtifactError(w + ': text operand must be string'); }
			} else if (op === 'val' || op === 'html') {
				if (ins.length !== 2) { throw CspArtifactError(w + ': wrong arity'); }
				validateExprCode(ins[1], w + '.expr');
			} else if (op === 'cvt') {
				if (ins.length !== 3 || typeof ins[1] !== 'string' || !NAME_RE.test(ins[1]) || isForbiddenSegment(ins[1])) {
					throw CspArtifactError(w + ': cvt needs a registered converter name and expression');
				}
				validateExprCode(ins[2], w + '.expr');
			} else if (op === 'tag') {
				if (ins.length !== 3 || typeof ins[1] !== 'string' || !NAME_RE.test(ins[1]) || isForbiddenSegment(ins[1]) || !Array.isArray(ins[2])) {
					throw CspArtifactError(w + ': tag needs a registered tag name and ctx descriptors');
				}
				ins[2].forEach(function (d, j) { validateCtxDesc(d, w + '.ctx[' + j + ']', p.childIds.length); });
			}
		}
	}

	function validateArtifact(artifact) {
		if (!artifact || typeof artifact !== 'object' || Array.isArray(artifact)) {
			throw CspArtifactError('artifact must be a JSON object');
		}
		if (artifact.format !== FORMAT) {
			throw CspArtifactError('unsupported format "' + artifact.format + '" (expected "' + FORMAT + '")');
		}
		if (VERSION === 1 && artifact.version !== 1) {
			throw CspArtifactError('unsupported version ' + artifact.version + ' (supported: 1)');
		}
		if (!Array.isArray(artifact.programs) || artifact.programs.length === 0) {
			throw CspArtifactError('programs must be a non-empty array');
		}
		var ids = new Set();
		artifact.programs.forEach(function (p) { validateProgram(p, ids); });
		artifact.programs.forEach(function (p) {
			p.childIds.forEach(function (id) {
				if (!ids.has(id)) { throw CspArtifactError('program "' + p.id + '" references missing child "' + id + '"'); }
			});
		});
		if (artifact.entry != null && !ids.has(artifact.entry)) {
			// entry may be a publicName
			var byName = artifact.programs.some(function (p) { return p.publicName === artifact.entry; });
			if (!byName) { throw CspArtifactError('entry "' + artifact.entry + '" does not match any program'); }
		}
		return true;
	}

	// ------------------------------------------------------------------
	// CSP runtime: stack interpreter driving JsRender's own view/tag runtime
	// ------------------------------------------------------------------

	function getRuntimePieces() {
		var sub = jsr && jsr.views && jsr.views.sub;
		if (!sub || !sub._tag) {
			throw CspError('JsRender runtime (jsrender.js / jsrender-node.js) was not provided');
		}
		var internals = jsr.__jsrenderCsp || null;
		var htmlEncode = (sub._html) || (jsr.views.converters && jsr.views.converters.html);
		return {
			sub: sub,
			renderTag: sub._tag,          // renderTag(tagName, parentView, tmpl, tagCtxs)
			convertVal: sub._cnvt,        // convertVal(converter, view, tagCtx)
			onRenderError: sub._err,      // onRenderError(e, view, fallback)
			htmlEncode: htmlEncode,
			renderContent: internals && internals.renderContent ? internals.renderContent : null,
			View: sub.View
		};
	}

	function createRuntime(artifact) {
		validateArtifact(artifact);
		var R = getRuntimePieces();
		var tmplById = new Map();
		var named = {};

		artifact.programs.forEach(function (p) {
			var tmpl = {
				_is: 'template',
				cspBytecode: true,
				cspFormat: FORMAT,
				cspVersion: artifact.version,
				cspProgramId: p.id,
				tmplName: p.publicName || p.name || p.id,
				markup: p.markup || '',
				tmpls: [],          // resolved child CSP templates, 1-based indexing via index-1
				templates: {},      // bundle public templates (include tmpl="name" resolution)
				bnds: [],
				links: {},
				useViews: !!p.uv,
				fn: null,
				render: null
			};
			tmpl.fn = function (data, view /*, j */) {
				return executeProgram(p, tmpl, data, view, R);
			};
			tmpl.render = function (data, context, noIteration) {
				return renderCspTemplate(tmpl, data, context, noIteration, R);
			};
			tmplById.set(p.id, tmpl);
			if (p.publicName) { named[p.publicName] = tmpl; }
		});

		// Wire content templates in child-id order so numeric ctx.tmpl indices map
		// exactly like the legacy compiler's tmpls[] array.
		artifact.programs.forEach(function (p) {
			var tmpl = tmplById.get(p.id);
			tmpl.tmpls = p.childIds.map(function (id) { return tmplById.get(id); });
			tmpl.templates = named; // private named-template map for getRsc("templates", ...)
		});

		function resolve(nameOrId) {
			return tmplById.get(nameOrId) || named[nameOrId] || null;
		}

		return {
			format: FORMAT,
			version: artifact.version,
			artifact: artifact,
			jsr: jsr,
			R: R,
			tmpl: function (nameOrId) { return resolve(nameOrId); },
			render: function (nameOrId, data, context, noIteration) {
				var tmpl = resolve(nameOrId || artifact.entry);
				if (!tmpl) { throw CspError('unknown CSP template "' + nameOrId + '"'); }
				return tmpl.render(data, context, noIteration);
			},
			renderProgram: function (id, data, context) {
				var tmpl = tmplById.get(id);
				if (!tmpl) { throw CspError('unknown CSP program id "' + id + '"'); }
				return tmpl.render(data, context);
			}
		};
	}

	function renderCspTemplate(tmpl, data, context, noIteration, R) {
		// Prefer the exact legacy renderContent entry (exposed by the additive
		// __jsrenderCsp hook in the shipped jsrender builds): this preserves the
		// shared topView fast path, array iteration, isRenderCall state and the
		// nested View decisions byte-for-byte. The fallback mirrors its outer
		// dispatch using the exported View constructor.
		if (R.renderContent) {
			return R.renderContent.call(tmpl, data, context, noIteration);
		}
		return fallbackRender(tmpl, data, context, noIteration, R);
	}

	function fallbackRender(tmpl, data, context, noIteration, R) {
		if (context === true) { noIteration = context; context = undefined; }
		else if (typeof context !== 'object' || context === null) { context = undefined; }
		context = context || {};
		context.root = data;
		var topView = jsr.views.sub.topView;
		var result = '';
		if (Array.isArray(data) && !noIteration) {
			var prevData = topView.data, prevIndex = topView.index;
			topView.ctx = context;
			for (var i = 0; i < data.length; i++) {
				topView.index = i;
				topView.data = data[i];
				result += tmpl.fn(data[i], topView);
			}
			topView.data = prevData;
			topView.index = prevIndex;
		} else {
			var pd = topView.data, pi = topView.index;
			topView.data = data;
			topView.ctx = context;
			result += tmpl.fn(data, topView);
			topView.data = pd;
			topView.index = pi;
		}
		return result;
	}

	// Expression stack VM. Every call opcode is registry-bound; there is no
	// generic call/eval/Function opcode, so a forged artifact can never invoke
	// arbitrary functions reachable from data objects.
	function evalExpr(code, env, R) {
		var stack = [];
		var pc = 0;
		while (pc < code.length) {
			var op = code[pc];
			var name = op[0];
			switch (name) {
				case 'lit':
					stack.push(op[1]);
					pc++;
					break;
				case 'rootData':
					stack.push(env.data);
					pc++;
					break;
				case 'rootView':
					stack.push(env.view);
					pc++;
					break;
				case 'helper':
					stack.push(env.view.ctxPrm(op[1]));
					pc++;
					break;
				case 'get': {
					var ob = stack.pop();
					stack.push(ob[op[1]]);
					pc++;
					break;
				}
				case 'getk': {
					var key = stack.pop();
					var obj = stack.pop();
					stack.push(obj[key]);
					pc++;
					break;
				}
				case 'pop':
					stack.pop();
					pc++;
					break;
				case 'jmpf':
					if (!stack[stack.length - 1]) { pc = op[1]; } else { pc++; }
					break;
				case 'jmpt':
					if (stack[stack.length - 1]) { pc = op[1]; } else { pc++; }
					break;
				case 'jmp':
					pc = op[1];
					break;
				case 'bin': {
					var b = stack.pop(), a = stack.pop();
					stack.push(applyBinary(op[1], a, b));
					pc++;
					break;
				}
				case 'un': {
					var v = stack.pop();
					stack.push(applyUnary(op[1], v));
					pc++;
					break;
				}
				case 'callHelper': {
					var args = op[2].map(function (ac) { return evalExpr(ac, env, R); });
					var fn = env.view.ctxPrm(op[1]);
					if (typeof fn !== 'function') {
						throw new TypeError('view.ctxPrm("' + op[1] + '") is not a function (CSP helper not registered)');
					}
					stack.push(fn.apply(undefined, args));
					pc++;
					break;
				}
				case 'callHelperMethod': {
					var margs = op[3].map(function (ac) { return evalExpr(ac, env, R); });
					var rootName = op[1], segs = op[2];
					var target = env.view.ctxPrm(rootName);
					if (target == null) {
						throw new TypeError('view.ctxPrm("' + rootName + '") is not available (CSP helper not registered)');
					}
					for (var si = 0; si < segs.length - 1; si++) {
						target = target[segs[si]];
					}
					var leafKey = segs[segs.length - 1];
					var method = target == null ? undefined : target[leafKey];
					if (typeof method !== 'function') {
						throw new TypeError('"' + rootName + '.' + segs.join('.') + '" is not a registered helper function');
					}
					stack.push(method.apply(target, margs));
					pc++;
					break;
				}
				default:
					// Validator guarantees this is unreachable for loaded artifacts.
					throw CspArtifactError('runtime encountered unknown opcode "' + name + '"');
			}
		}
		return stack.length ? stack[stack.length - 1] : undefined;
	}

	function applyBinary(op, a, b) {
		switch (op) {
			case '+': return a + b;
			case '-': return a - b;
			case '*': return a * b;
			case '/': return a / b;
			case '%': return a % b;
			case '===': return a === b;
			case '!==': return a !== b;
			case '==': return a == b; // eslint-disable-line eqeqeq
			case '!=': return a != b; // eslint-disable-line eqeqeq
			case '<': return a < b;
			case '>': return a > b;
			case '<=': return a <= b;
			case '>=': return a >= b;
			default: throw CspError('unsupported binary operator ' + op);
		}
	}

	function applyUnary(op, v) {
		switch (op) {
			case '!': return !v;
			case '-': return -v;
			case '+': return +v;
			default: throw CspError('unsupported unary operator ' + op);
		}
	}

	function buildTagCtx(d, env, R) {
		var args = d.args.map(function (e) { return evalExpr(e, env, R); });
		var props = {};
		d.props.forEach(function (p) { props[p.k] = evalExpr(p.e, env, R); });
		var ctxMap = {};
		d.ctx.forEach(function (c) { ctxMap[c.k] = evalExpr(c.e, env, R); });
		var tc = {
			view: env.view,
			content: false,
			tmpl: d.tmpl || false,
			params: {
				args: d.pa.slice(),
				props: Object.assign({}, d.pp),
				ctx: Object.assign({}, d.pc)
			},
			args: args,
			props: props
		};
		if (d.ctx.length) { tc.ctx = ctxMap; }
		return tc;
	}

	function executeProgram(p, tmpl, data, view, R) {
		var env = { data: data, view: view };
		var out = '';
		var code = p.code;
		for (var i = 0; i < code.length; i++) {
			var ins = code[i];
			var op = ins[0];
			if (op === 'text') {
				out += ins[1];
			} else if (op === 'val') {
				var v = evalExpr(ins[1], env, R);
				out += (v == null ? '' : v); // mirror ((v=expr)!=null?v:"")
			} else if (op === 'html') {
				out += R.htmlEncode(evalExpr(ins[1], env, R));
			} else if (op === 'cvt') {
				var cv = evalExpr(ins[2], env, R);
				var tagCtx = {
					props: {},
					args: [cv],
					params: { args: [], props: {} }
				};
				out += R.convertVal(ins[1], view, tagCtx);
			} else if (op === 'tag') {
				var tagName = ins[1];
				var ctxDescs = ins[2];
				var ctxs = ctxDescs.map(function (d) { return buildTagCtx(d, env, R); });
				var result;
				if (ctxDescs.some(function (d) { return d.err; })) {
					// Per-ctx onerror fallback (mirrors the legacy try/catch codegen).
					result = renderTagWithError(tagName, view, tmpl, ctxs, ctxDescs, env, R);
				} else {
					result = R.renderTag(tagName, view, tmpl, ctxs);
				}
				out += result; // string coercion matches the generated concatenation chain
			} else {
				throw CspArtifactError('execute: unknown statement opcode "' + op + '"');
			}
		}
		return out;
	}

	function renderTagWithError(tagName, view, tmpl, ctxs, descs, env, R) {
		// The legacy code wraps the whole tag group in try/catch and routes to
		// j._err(e, view, fallbackExpr). Evaluate each ctx's err only on failure.
		try {
			return R.renderTag(tagName, view, tmpl, ctxs);
		} catch (e) {
			var fbDesc = descs.filter(function (d) { return d.err; })[0];
			var fallback = fbDesc ? evalExpr(fbDesc.err, env, R) : undefined;
			return R.onRenderError(e, view, fallback);
		}
	}

	// ------------------------------------------------------------------
	// Public API
	// ------------------------------------------------------------------

	function precompile(markup, options) {
		options = options || {};
		var name = options.name || 'main';
		return compileBundle([{ name: name, markup: markup }], options);
	}

	function precompileBundle(templates, options) {
		return compileBundle(templates, options || {});
	}

	function loadArtifact(input, options) {
		var artifact = typeof input === 'string' ? JSON.parse(input) : input;
		return createRuntime(artifact, options);
	}

	function render(markup, data, context, options) {
		options = options || {};
		var artifact = precompile(markup, options);
		var rt = createRuntime(artifact);
		return rt.render(options.name || 'main', data, context);
	}

	var api = {
		FORMAT: FORMAT,
		VERSION: VERSION,
		COMPILER_NAME: COMPILER_NAME,
		jsr: jsr,
		precompile: precompile,
		precompileBundle: precompileBundle,
		loadArtifact: loadArtifact,
		validateArtifact: validateArtifact,
		render: render,
		CspCompileError: CspCompileError,
		CspArtifactError: CspArtifactError
	};

	// Also expose the pure pieces for the centralized regression and tooling.
	api._internal = {
		compileExpression: compileExpression,
		compileBundle: compileBundle,
		validateExprCode: validateExprCode
	};

	return api;
});
