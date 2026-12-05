/*!
 * JsRender CSP entry (offline precompile + versioned bytecode runtime)
 *
 * This module is the CSP-safe companion to jsrender.js / jsrender-node.js.
 *
 *  - Offline compiler (compileMarkup / compileBundle / precompile):
 *      parses the supported template subset and emits a versioned, JSON-safe
 *      artifact made of a template tree plus stack-machine bytecode for
 *      expressions. It never executes template expressions and never builds
 *      source strings for a Function constructor.
 *
 *  - CSP runtime (createCsp(jsr) -> api.load / api.render):
 *      validates the artifact (format version, opcodes and operands), then
 *      runs a small stack VM. Tag groups are handed to JsRender's own
 *      `views.sub._tag` (renderTag) and output expressions to
 *      `views.sub._cnvt` (convertVal), so if/else, for, include, converters,
 *      custom tags, #index/#parent and the view/context hierarchy keep the
 *      exact semantics of the legacy compile path.
 *
 * There is deliberately no `new Function`, no `eval`, no script insertion and
 * no generic call-value opcode: every call instruction is anchored to the
 * registered helper store (via view.ctxPrm) or to the whitelisted
 * View#getIndex builtin. A forged artifact therefore cannot reach arbitrary
 * object functions or bypass the tag/converter/helper registries.
 *
 * UMD: in Node `require('./jsrender-csp.js')` returns the core namespace;
 * in a browser <script> include it exposes window.JsRenderCSP and, when
 * jsrender.js is already loaded, attaches window.jsrender.csp.
 */

(function (root, factory) {
	if (typeof module === "object" && module.exports) {
		module.exports = factory();
	} else if (typeof define === "function" && define.amd) {
		define(factory);
	} else {
		var core = factory();
		root.JsRenderCSP = core;
		// Standalone jsrender.js exposes window.jsrender; with jQuery present
		// the same namespace is attached to the jQuery object.
		var host = root.jsrender || (root.jQuery && root.jQuery.views ? root.jQuery : null);
		if (host) {
			core.attach(host);
		}
	}
})(typeof self !== "undefined" ? self : (typeof globalThis !== "undefined" ? globalThis : this), function () {
	"use strict";

	//==========================================================
	// Constants / versioned format
	//==========================================================

	var FORMAT = "jsr-csp";
	var VERSION = 1;

	// Opcodes. Every instruction is a JSON array: [opcode, ...operands].
	// The table doubles as the loader's opcode/operand validation spec.
	var OP = {
		PUSH: "push",            // [value]            primitive literal
		DATA: "data",            // push current data
		VIEW: "view",            // push current View
		VGET: "vget",            // [key]              whitelisted View field
		DPATH: "dpath",          // [segments]         property path from data
		GPATH: "gpath",          // [segments]         property path from stack top
		HREF: "href",            // [name]             registered helper value
		HCALL: "hcall",          // [name, argc]       call registered helper ~name
		HMCALL: "hmcall",        // [helper, segs, argc] call method of helper object
		VCALL: "vcall",          // [name, argc]       whitelisted View method (#getIndex)
		NOT: "not",
		NEG: "neg",
		POS: "pos",
		ADD: "add", SUB: "sub", MUL: "mul", DIV: "div", MOD: "mod",
		EQ: "eq", NE: "ne", SEQ: "seq", SNE: "sne",
		LT: "lt", GT: "gt", LE: "le", GE: "ge",
		POP: "pop",
		JMP: "jmp",              // [target] instruction index
		JTRUE: "jtrue",          // [target] peek top, jump if truthy
		JFALSE: "jfalse"         // [target] peek top, jump if falsy
	};

	var VIEW_KEYS = Object.create(null);
	VIEW_KEYS.index = 1; VIEW_KEYS.parent = 1; VIEW_KEYS.root = 1;
	VIEW_KEYS.type = 1; VIEW_KEYS.ctx = 1; VIEW_KEYS.views = 1;
	VIEW_KEYS.tmpl = 1; VIEW_KEYS.data = 1; VIEW_KEYS.getIndex = 1;
	var VIEW_CALLS = Object.create(null);
	VIEW_CALLS.getIndex = 1;
	var BLOCKED_KEYS = Object.create(null);
	BLOCKED_KEYS.constructor = 1; BLOCKED_KEYS.__proto__ = 1;
	var IDENT_RE = /^[A-Za-z_$][\w$]*$/;
	var MAX_ARGC = 64;

	var FORBIDDEN_WORDS = Object.create(null);
	["new", "function", "typeof", "delete", "void", "instanceof", "in", "this",
		"super", "eval", "arguments", "await", "yield", "class", "const", "let",
		"var", "return", "if", "else", "for", "while", "do", "switch", "case",
		"break", "continue", "try", "catch", "finally", "throw", "debugger"
	].forEach(function (w) { FORBIDDEN_WORDS[w] = 1; });

	//==========================================================
	// Errors with template positions
	//==========================================================

	function positionAt(src, index) {
		var line = 1, col = 1, i = 0;
		index = Math.max(0, Math.min(index, src.length));
		while (i < index) {
			if (src.charCodeAt(i) === 10) { line++; col = 1; } else { col++; }
			i++;
		}
		return { line: line, column: col };
	}

	function CspCompileError(code, message, src, offset, templateName) {
		var pos = src ? positionAt(src, offset || 0) : { line: 0, column: 0 };
		var err = new Error(message + " (template '" + (templateName || "unnamed")
			+ "' at line " + pos.line + ", column " + pos.column + ", offset " + (offset || 0) + ")");
		err.name = "JsRenderCspCompileError";
		err.code = code;
		err.line = pos.line;
		err.column = pos.column;
		err.offset = offset || 0;
		err.template = templateName || "unnamed";
		return err;
	}

	function CspValidationError(message) {
		var err = new Error(message);
		err.name = "JsRenderCspValidationError";
		err.code = "ARTIFACT_INVALID";
		return err;
	}

	function isPlainObject(v) {
		return v !== null && typeof v === "object" && !Array.isArray(v);
	}

	function isPrimitive(v) {
		return v === null || (typeof v !== "object" && typeof v !== "function" && typeof v !== "symbol" && typeof v !== "bigint");
	}

	//==========================================================
	// Offline compiler: tag scanning + block matching
	//==========================================================

	function compileProgram(markup, options) {
		options = options || {};
		var src = markup == null ? "" : String(markup);
		var tname = options.name || "unnamed";
		var root = { n: tname, b: [] };
		// Frames for open block tags: { nodes: current branch body, group, tag, loc }
		var stack = [];
		var curNodes = root.b;
		var i = 0;

		function fail(code, message, offset) {
			throw CspCompileError(code, message, src, offset == null ? i : offset, tname);
		}

		function pushText(nodes, text) {
			if (text) {
				var last = nodes[nodes.length - 1];
				if (last && last.x === "s") { last.s += text; }
				else { nodes.push({ x: "s", s: text }); }
			}
		}

		function findTagEnd(from) {
			var quote = null, k = from, ch;
			for (; k < src.length; k++) {
				ch = src.charAt(k);
				if (quote) {
					if (ch === "\\") { k++; }
					else if (ch === quote) { quote = null; }
				} else if (ch === '"' || ch === "'") {
					quote = ch;
				} else if (ch === "}" && src.charAt(k + 1) === "}") {
					return k;
				}
			}
			return -1;
		}

		function findTagOpen(from) {
			// Matches the legacy opener grammar '\{(\^)?\{' => '{{' or '{^{'.
			for (var k = from; k + 1 < src.length; k++) {
				if (src.charAt(k) === "{") {
					if (src.charAt(k + 1) === "{") { return { index: k, bind: false }; }
					if (src.charAt(k + 1) === "^" && src.charAt(k + 2) === "{") {
						return { index: k, bind: true };
					}
				}
			}
			return -1;
		}

		// Recognize one {{...}} tag using the same strict opener rules as the
		// legacy rTag regex (tag kind must start immediately after the opener).
		// Returns a record; unrecognized openers are returned as literal text.
		function scanTag(open, bind) {
			if (bind) {
				fail("UNSUPPORTED_BIND", "Data-link marker '{^{...}}' is outside the CSP-supported scope", open + 1);
			}
			var p = open + 2;
			var closeIdx = findTagEnd(p);
			if (closeIdx < 0) {
				fail("UNCLOSED_TAG", "Unclosed tag: missing '}}'", open);
			}
			var end = closeIdx + 2;
			var inner = src.slice(p, closeIdx);
			var c0 = inner.charAt(0);

			if (inner.indexOf("!--") === 0) {
				return { kind: "comment", end: end };
			}
			if (c0 === "^") {
				fail("UNSUPPORTED_BIND", "Data-link marker '{^{...}}' is outside the CSP-supported scope", p);
			}
			if (c0 === "*") {
				fail("UNSUPPORTED_CODE_TAG", "Code tags '{{* ...}}' are not supported by the CSP compiler (no dynamic code)", p);
			}
			if (c0 === "/") {
				var cm = /^\/\s*([A-Za-z_$][\w$]*)\s*$/.exec(inner);
				if (!cm) {
					return { kind: "literal", raw: src.slice(open, end), end: end };
				}
				return { kind: "close", name: cm[1], end: end, loc: open };
			}
			if (c0 === ">") {
				return { kind: "value", cv: "html", exprSrc: inner.slice(1), exprOffset: p + 1, end: end };
			}
			if (c0 === ":") {
				return { kind: "value", cv: null, exprSrc: inner.slice(1), exprOffset: p + 1, end: end };
			}
			var wm = /^([A-Za-z_$][\w$]*)([\s\S]*)$/.exec(inner);
			if (wm) {
				var name = wm[1], rest = wm[2], restStart = p + 1 + name.length;
				if (rest.charAt(0) === ":") {
					return {
						kind: "value", cv: name,
						exprSrc: rest.slice(1), exprOffset: restStart + 1,
						end: end
					};
				}
				// Legacy lookahead after tag name: [\/\s}]
				if (rest === "" || /^\s/.test(rest) || rest.charAt(0) === "/") {
					var paramsSrc = rest, selfClose = false;
					var trimmed = rest.replace(/\s+$/, "");
					if (trimmed.charAt(trimmed.length - 1) === "/") {
						selfClose = true;
						paramsSrc = trimmed.slice(0, -1);
					}
					if (name === "else" && /^\s*if(\s|$)/.test(paramsSrc)) {
						fail("ELSE_IF_UNSUPPORTED", "Use '{{else expr}}' instead of '{{else if expr}}'", open);
					}
					return {
						kind: "open", name: name, paramsSrc: paramsSrc,
						paramsOffset: restStart, selfClose: selfClose, end: end, loc: open
					};
				}
			}
			// Leading whitespace or unknown opener: legacy parser leaves the
			// whole '{{...}}' as literal text.
			return { kind: "literal", raw: src.slice(open, end), end: end };
		}

		function parseParams(rec) {
			var segments = splitParamSegments(rec.paramsSrc, rec.paramsOffset, src, tname, fail);
			var result = { args: [], props: {}, ctx: {}, pn: { a: [], p: {}, c: {} }, oe: null };
			segments.forEach(function (seg) {
				var eq = findParamAssignment(seg.text);
				if (eq) {
					var keyRaw = eq.key;
					var valueText = seg.text.slice(eq.eq + 1).trim();
					var valueOffset = seg.start + eq.eq + 1 + (seg.text.slice(eq.eq + 1).length - seg.text.slice(eq.eq + 1).trim().length);
					if (keyRaw.charAt(0) === "~") {
						var ck = keyRaw.slice(1);
						if (!IDENT_RE.test(ck) || BLOCKED_KEYS[ck]) {
							fail("BAD_PARAM_NAME", "Invalid contextual parameter name '" + keyRaw + "'", seg.start);
						}
						result.ctx[ck] = compileExpression(valueText, valueOffset, src, tname, fail);
						result.pn.c[ck] = valueText;
					} else if (keyRaw === "onerror") {
						result.oe = compileExpression(valueText, valueOffset, src, tname, fail);
					} else {
						if (!IDENT_RE.test(keyRaw) || BLOCKED_KEYS[keyRaw]) {
							fail("BAD_PARAM_NAME", "Invalid parameter name '" + keyRaw + "'", seg.start);
						}
						result.props[keyRaw] = compileExpression(valueText, valueOffset, src, tname, fail);
						result.pn.p[keyRaw] = valueText;
					}
				} else {
					result.args.push(compileExpression(seg.text, seg.start, src, tname, fail));
					result.pn.a.push(seg.text.trim());
				}
			});
			return result;
		}

		function makeBranch(params, body, sc) {
			return {
				a: params.args,
				p: params.props,
				c: params.ctx,
				pn: params.pn,
				body: body,
				sc: !!sc
			};
		}

		while (i < src.length) {
			var foundOpen = findTagOpen(i);
			if (foundOpen < 0) {
				pushText(curNodes, src.slice(i));
				break;
			}
			var open = foundOpen.index;
			if (open > i) { pushText(curNodes, src.slice(i, open)); }
			var rec = scanTag(open, foundOpen.bind);
			i = rec.end;

			if (rec.kind === "comment") {
				continue;
			}
			if (rec.kind === "literal") {
				pushText(curNodes, rec.raw);
				continue;
			}
			if (rec.kind === "close") {
				if (!stack.length) {
					fail("UNMATCHED_CLOSE", "Unmatched or missing '{{/" + rec.name + "}}' (no open block)", rec.loc);
				}
				var frame = stack.pop();
				if (frame.group.tag !== rec.name) {
					fail("BLOCK_MISMATCH",
						"Block mismatch: '{{" + frame.group.tag + "}}' was closed by '{{/" + rec.name + "}}'",
						rec.loc);
				}
				curNodes = stack.length ? stack[stack.length - 1].nodes : root.b;
				continue;
			}

			if (rec.kind === "value") {
				var code;
				if (rec.exprSrc.trim() === "") {
					// '{{:}}' / '{{>}}' default to the current data (#data)
					code = [["data"]];
				} else {
					code = compileExpression(rec.exprSrc, rec.exprOffset, src, tname, fail);
				}
				var vBranch = {
					a: [code], p: {}, c: {},
					pn: { a: [rec.exprSrc.trim() || "#data"], p: {}, c: {} },
					body: null, sc: true
				};
				curNodes.push({ x: "g", g: "v", tag: ":", cv: rec.cv, oe: null, br: [vBranch] });
				continue;
			}

			// rec.kind === "open" — named tag (if/else/for/include/custom ...)
			var params = parseParams(rec);

			if (rec.name === "else") {
				if (!stack.length) {
					fail("ELSE_WITHOUT_BLOCK", "Unexpected '{{else}}' without an open block", rec.loc);
				}
				var topFrame = stack[stack.length - 1];
				var elseBranch = makeBranch(params, [], false);
				topFrame.group.br.push(elseBranch);
				topFrame.nodes = elseBranch.body;
				curNodes = elseBranch.body;
				continue;
			}

			var group = {
				x: "g", g: "t", tag: rec.name, cv: null, oe: params.oe,
				br: [makeBranch(params, rec.selfClose ? null : [], rec.selfClose)]
			};
			curNodes.push(group);

			if (!rec.selfClose) {
				var branch0 = group.br[0];
				stack.push({ nodes: branch0.body, group: group, tag: rec.name, loc: rec.loc });
				curNodes = branch0.body;
			}
		}

		if (stack.length) {
			var unclosed = stack[stack.length - 1];
			throw CspCompileError("UNCLOSED_BLOCK",
				"Missing '{{/" + unclosed.tag + "}}' for block opened here",
				src, unclosed.loc, tname);
		}

		return root;
	}

	// Split tag parameter text into argument/parameter segments.
	// Whitespace adjacent to an operator (e.g. 'x > 2', 'a && b') belongs to
	// the same expression; only depth-0 spaces between two non-operator tokens
	// separate tag arguments, mirroring the legacy rPrm tokenizer behaviour.
	function splitParamSegments(s, baseOffset, src, tname, fail) {
		var segs = [];
		var i = 0, n = s.length, depth = 0, quote = null;
		var segStart = 0;

		function opChar(ch) { return ch && "+-*/%<>=!&|?:~".indexOf(ch) >= 0; }

		function flush(runStart, runEnd) {
			var raw = s.slice(segStart, runStart);
			var text = raw.replace(/^\s+|\s+$/g, "");
			if (text) {
				var lead = raw.length - raw.replace(/^\s+/, "").length;
				segs.push({ text: text, start: baseOffset + segStart + lead });
			}
			segStart = runEnd;
		}

		while (i < n) {
			var ch = s.charAt(i);
			if (quote) {
				if (ch === "\\") { i += 2; continue; }
				if (ch === quote) { quote = null; }
				i++;
				continue;
			}
			if (ch === '"' || ch === "'") { quote = ch; i++; continue; }
			if (ch === "(" || ch === "[") { depth++; }
			else if (ch === ")" || ch === "]") { depth--; if (depth < 0) { depth = 0; } }
			if (/\s/.test(ch) && depth === 0) {
				var runStart = i;
				while (i < n && /\s/.test(s.charAt(i))) { i++; }
				var prev = s.charAt(runStart - 1);
				var next = s.charAt(i);
				if (!opChar(prev) && !opChar(next)) {
					flush(runStart, i);
				}
				continue;
			}
			i++;
		}
		var rawTail = s.slice(segStart);
		var tail = rawTail.replace(/^\s+|\s+$/g, "");
		if (tail) {
			var leadTail = rawTail.length - rawTail.replace(/^\s+/, "").length;
			segs.push({ text: tail, start: baseOffset + segStart + leadTail });
		}
		return segs;
	}

	function findParamAssignment(text) {
		var depth = 0, quote = null, k, ch;
		for (k = 0; k < text.length; k++) {
			ch = text.charAt(k);
			if (quote) {
				if (ch === "\\") { k++; }
				else if (ch === quote) { quote = null; }
				continue;
			}
			if (ch === '"' || ch === "'") { quote = ch; continue; }
			if (ch === "(" || ch === "[") { depth++; }
			else if (ch === ")" || ch === "]") { depth--; }
			if (ch === "=" && depth === 0) {
				var prev = text.charAt(k - 1), next = text.charAt(k + 1);
				if (next === "=" || prev === "=" || prev === "!" || prev === "<" || prev === ">") { continue; }
				var key = text.slice(0, k).replace(/\s+$/g, "");
				if (/^~?[A-Za-z_$][\w$]*$/.test(key)) {
					return { eq: k, key: key };
				}
			}
		}
		return null;
	}

	//==========================================================
	// Expression lexer + recursive-descent compiler -> bytecode
	//==========================================================

	function compileExpression(src, baseOffset, templateSrc, templateName, fail) {
		var tokens = lexExpression(src, baseOffset, templateSrc, templateName, fail);
		var pos = 0;
		var code = [];

		function tok() { return tokens[pos]; }
		function peek() { return tokens[pos]; }
		function next() { return tokens[pos++]; }
		function acceptPunc(v) {
			var t = peek();
			if (t && t.t === "p" && t.v === v) { pos++; return t; }
			return null;
		}
		function expectPunc(v) {
			var t = acceptPunc(v);
			if (!t) { exprError("Expected '" + v + "' but found " + (peek() ? "'" + peek().raw + "'" : "end of expression"), peek() || tokens[tokens.length - 1]); }
			return t;
		}
		function exprError(message, token) {
			var off = token && token.abs != null ? token.abs : baseOffset;
			throw CspCompileError("EXPRESSION_SYNTAX", message + " in expression '" + src + "'", templateSrc, off, templateName);
		}

		// The recursive-descent parser builds an AST; emitAst() lowers it to
		// the validated stack bytecode (including short-circuit/ternary jumps).
		function parseExpr() { return parseTernary(); }

		function parseTernary() {
			var cond = parseOr();
			if (!acceptPunc("?")) { return cond; }
			var thenN = parseTernary();
			expectPunc(":");
			var elseN = parseTernary();
			return { l: "tern", c: cond, t: thenN, e: elseN };
		}

		function parseOr() {
			var a = parseAnd();
			while (peek() && peek().t === "o" && peek().v === "||") {
				next();
				var b = parseAnd();
				a = { l: "logic", op: "||", a: a, b: b };
			}
			return a;
		}

		function parseAnd() {
			var a = parseEquality();
			while (peek() && peek().t === "o" && peek().v === "&&") {
				next();
				var b = parseEquality();
				a = { l: "logic", op: "&&", a: a, b: b };
			}
			return a;
		}

		function parseBinaryLevel(ops, nextLevel) {
			var left = nextLevel();
			while (peek() && peek().t === "o" && ops.indexOf(peek().v) >= 0) {
				var op = next().v;
				var right = nextLevel();
				left = { l: "bin", op: op, a: left, b: right };
			}
			return left;
		}
		function parseEquality() { return parseBinaryLevel(["==", "!=", "===", "!=="], parseRelational); }
		function parseRelational() { return parseBinaryLevel(["<", ">", "<=", ">="], parseAdditive); }
		function parseAdditive() { return parseBinaryLevel(["+", "-"], parseMultiplicative); }
		function parseMultiplicative() { return parseBinaryLevel(["*", "/", "%"], parseUnary); }

		function parseUnary() {
			var t = peek();
			if (t && t.t === "o" && (t.v === "!" || t.v === "-" || t.v === "+")) {
				next();
				var a = parseUnary();
				return { l: "un", op: t.v, a: a, pos: t.abs };
			}
			return parsePostfix();
		}

		function parsePostfix() {
			var node = parsePrimary();
			for (;;) {
				var t = peek();
				if (t && t.t === "p" && t.v === ".") {
					next();
					var id = peek();
					if (!id || id.t !== "id") { exprError("Expected property name after '.'", id); }
					next();
					assertSegment(id.v, id.abs);
					if (node.l === "path") { node.segs.push(id.v); }
					else { node = { l: "gpath", base: node, segs: [id.v] }; }
				} else if (t && t.t === "p" && t.v === "[") {
					next();
					var strTok = peek();
					if (!strTok || strTok.t !== "s") {
						exprError("Dynamic bracket access is not supported; use a literal string bracket or a dot path", strTok);
					}
					next();
					expectPunc("]");
					assertSegment(strTok.v, strTok.abs);
					if (node.l === "path") { node.segs.push(strTok.v); }
					else { node = { l: "gpath", base: node, segs: [strTok.v] }; }
				} else if (t && t.t === "p" && t.v === "(") {
					next();
					var args = [];
					if (!acceptPunc(")")) {
						do { args.push(parseExpr()); } while (acceptPunc(","));
						expectPunc(")");
					}
					node = makeCallNode(node, args, t);
				} else {
					break;
				}
			}
			return node;
		}

		function makeCallNode(callee, args, callTok) {
			if (callee.l === "path" && callee.root === "helper") {
				if (callee.segs.length === 0) {
					return { l: "hcall", name: callee.helper, args: args, pos: callTok.abs };
				}
				return { l: "hmcall", helper: callee.helper, segs: callee.segs, args: args, pos: callTok.abs };
			}
			if (callee.l === "vget" && callee.k === "getIndex") {
				return { l: "vcall", name: "getIndex", args: args, pos: callTok.abs };
			}
			exprError("Method calls on data paths or arbitrary values are not allowed; call a registered helper (~name(...)) or #getIndex()", callTok);
		}

		function assertSegment(seg, abs) {
			if (!IDENT_RE.test(seg) || BLOCKED_KEYS[seg]) {
				throw CspCompileError("UNSAFE_PATH", "Property segment '" + seg + "' is not allowed in CSP templates", templateSrc, abs, templateName);
			}
		}

		function parsePrimary() {
			var t = peek();
			if (!t) { exprError("Unexpected end of expression", null); }
			if (t.t === "n") { next(); return { l: "lit", v: t.v }; }
			if (t.t === "s") { next(); return { l: "lit", v: t.v }; }
			if (t.t === "id") {
				next();
				if (t.v === "true") { return { l: "lit", v: true }; }
				if (t.v === "false") { return { l: "lit", v: false }; }
				if (t.v === "null") { return { l: "lit", v: null }; }
				if (FORBIDDEN_WORDS[t.v]) {
					exprError("Unsupported syntax '" + t.v + "': the CSP expression scope allows paths, literals, arithmetic/comparison, short-circuit, ternary and registered helper calls only", t);
				}
				assertSegment(t.v, t.abs);
				return { l: "path", root: "data", helper: null, segs: [t.v] };
			}
			if (t.t === "p" && t.v === "#") {
				next();
				var id = peek();
				if (!id || id.t !== "id") { exprError("Expected name after '#'", id); }
				next();
				assertSegment(id.v, id.abs);
				if (id.v === "data") { return { l: "data" }; }
				if (id.v === "view") { return { l: "view" }; }
				if (id.v === "getIndex") { return { l: "vget", k: "getIndex" }; }
				return { l: "path", root: "view", helper: null, segs: [id.v] };
			}
			if (t.t === "p" && t.v === "~") {
				next();
				var h = peek();
				if (!h || h.t !== "id") { exprError("Expected helper name after '~'", h); }
				next();
				if (!IDENT_RE.test(h.v) || BLOCKED_KEYS[h.v]) {
					throw CspCompileError("BAD_HELPER_NAME", "Invalid helper name '" + h.v + "'", templateSrc, h.abs, templateName);
				}
				return { l: "path", root: "helper", helper: h.v, segs: [] };
			}
			if (t.t === "p" && t.v === "(") {
				next();
				var inner = parseExpr();
				expectPunc(")");
				return inner;
			}
			exprError("Unexpected token '" + t.raw + "'", t);
		}

		var ast = parseExpr();
		if (peek()) { exprError("Unexpected trailing token '" + peek().raw + "'", peek()); }
		emitAst(ast, code, OP);
		return code;
	}

	function lexExpression(src, baseOffset, templateSrc, templateName, fail) {
		var tokens = [], i = 0, n = src.length;
		function abs(j) { return baseOffset + j; }
		function err(message, j) { throw CspCompileError("EXPRESSION_SYNTAX", message + " in expression '" + src + "'", templateSrc, abs(j), templateName); }

		var twoCharOps = ["===", "!==", "==", "!=", "<=", ">=", "&&", "||", "++", "--", "=>"];
		var singleOps = "+-*/%<>=!";
		var puncs = "().,[]#~?:.";

		while (i < n) {
			var ch = src.charAt(i);
			if (/\s/.test(ch)) { i++; continue; }
			var start = i;
			if (ch === '"' || ch === "'") {
				var quote = ch, j = i + 1, out = "";
				while (j < n && src.charAt(j) !== quote) {
					var c = src.charAt(j);
					if (c === "\\") {
						var e = src.charAt(j + 1);
						switch (e) {
							case "n": out += "\n"; break;
							case "t": out += "\t"; break;
							case "r": out += "\r"; break;
							case "b": out += "\b"; break;
							case "f": out += "\f"; break;
							case "u": out += /^u[0-9a-fA-F]{4}/.test(src.slice(j + 1, j + 6)) ? String.fromCharCode(parseInt(src.slice(j + 2, j + 6), 16)) : e; j += (e === "u" ? 4 : 0); break;
							default: out += (e == null ? "" : e);
						}
						j += 2;
					} else { out += c; j++; }
				}
				if (j >= n) { err("Unterminated string literal", start); }
				i = j + 1;
				tokens.push({ t: "s", v: out, raw: src.slice(start, i), abs: abs(start) });
				continue;
			}
			if (ch >= "0" && ch <= "9" || (ch === "." && src.charAt(i + 1) >= "0" && src.charAt(i + 1) <= "9")) {
				var m = /^\d+(?:\.\d+)?(?:[eE][+-]?\d+)?|^\.\d+(?:[eE][+-]?\d+)?/.exec(src.slice(i));
				var numText = m[0];
				var numVal = Number(numText);
				if (!isFinite(numVal)) { err("Invalid number literal '" + numText + "'", start); }
				i += numText.length;
				tokens.push({ t: "n", v: numVal, raw: numText, abs: abs(start) });
				continue;
			}
			if (/[A-Za-z_$]/.test(ch)) {
				var im = /^[A-Za-z_$][\w$]*/.exec(src.slice(i));
				i += im[0].length;
				tokens.push({ t: "id", v: im[0], raw: im[0], abs: abs(start) });
				continue;
			}
			var two = src.slice(i, i + 3);
			if (twoCharOps.indexOf(two) >= 0) {
				tokens.push({ t: "o", v: two, raw: two, abs: abs(start) }); i += 3; continue;
			}
			var two2 = src.slice(i, i + 2);
			if (twoCharOps.indexOf(two2) >= 0) {
				tokens.push({ t: "o", v: two2, raw: two2, abs: abs(start) }); i += 2; continue;
			}
			if (singleOps.indexOf(ch) >= 0) {
				tokens.push({ t: "o", v: ch, raw: ch, abs: abs(start) }); i++; continue;
			}
			if (puncs.indexOf(ch) >= 0) {
				tokens.push({ t: "p", v: ch, raw: ch, abs: abs(start) }); i++; continue;
			}
			if (ch === "`") { err("Template literals are not supported", start); }
			err("Unexpected character '" + ch + "'", start);
		}
		return tokens;
	}

	// Emit stack bytecode for a parsed expression AST.
	function emitAst(node, code, OP) {
		switch (node.l) {
			case "lit": code.push([OP.PUSH, node.v]); break;
			case "data": code.push([OP.DATA]); break;
			case "view": code.push([OP.VIEW]); break;
			case "vget": code.push([OP.VGET, node.k]); break;
			case "path":
				if (node.root === "data") {
					code.push([OP.DPATH, node.segs.slice()]);
				} else if (node.root === "view") {
					if (node.segs.length === 1 && VIEW_KEYS[node.segs[0]]) {
						code.push([OP.VGET, node.segs[0]]);
					} else {
						code.push([OP.VIEW]);
						if (node.segs.length) { code.push([OP.GPATH, node.segs.slice()]); }
					}
				} else {
					code.push([OP.HREF, node.helper]);
					if (node.segs.length) { code.push([OP.GPATH, node.segs.slice()]); }
				}
				break;
			case "gpath":
				emitAst(node.base, code, OP);
				code.push([OP.GPATH, node.segs.slice()]);
				break;
			case "hcall":
				node.args.forEach(function (a) { emitAst(a, code, OP); });
				code.push([OP.HCALL, node.name, node.args.length]);
				break;
			case "hmcall":
				node.args.forEach(function (a) { emitAst(a, code, OP); });
				code.push([OP.HMCALL, node.helper, node.segs.slice(), node.args.length]);
				break;
			case "vcall":
				node.args.forEach(function (a) { emitAst(a, code, OP); });
				code.push([OP.VCALL, node.name, node.args.length]);
				break;
			case "un":
				emitAst(node.a, code, OP);
				code.push(node.op === "!" ? [OP.NOT] : node.op === "-" ? [OP.NEG] : [OP.POS]);
				break;
			case "bin": {
				emitAst(node.a, code, OP);
				emitAst(node.b, code, OP);
				var map = {
					"+": OP.ADD, "-": OP.SUB, "*": OP.MUL, "/": OP.DIV, "%": OP.MOD,
					"==": OP.EQ, "!=": OP.NE, "===": OP.SEQ, "!==": OP.SNE,
					"<": OP.LT, ">": OP.GT, "<=": OP.LE, ">=": OP.GE
				};
				code.push([map[node.op]]);
				break;
			}
			case "logic": {
				emitAst(node.a, code, OP);
				if (node.op === "&&") {
					var jf = code.length; code.push([OP.JFALSE, -1]);
					code.push([OP.POP]);
					emitAst(node.b, code, OP);
					var jmp = code.length; code.push([OP.JMP, -1]);
					var merge = code.length;
					code[jf][1] = merge;
					code[jmp][1] = merge;
				} else {
					var jt = code.length; code.push([OP.JTRUE, -1]);
					code.push([OP.POP]);
					emitAst(node.b, code, OP);
					var jmp2 = code.length; code.push([OP.JMP, -1]);
					var merge2 = code.length;
					code[jt][1] = merge2;
					code[jmp2][1] = merge2;
				}
				break;
			}
			case "tern": {
				emitAst(node.c, code, OP);
				var jf2 = code.length; code.push([OP.JFALSE, -1]);
				code.push([OP.POP]);
				emitAst(node.t, code, OP);
				var jmp3 = code.length; code.push([OP.JMP, -1]);
				var elseL = code.length;
				code[jf2][1] = elseL;
				code.push([OP.POP]);
				emitAst(node.e, code, OP);
				var endL = code.length;
				code[jmp3][1] = endL;
				break;
			}
			default:
				throw CspValidationError("Unknown expression AST node: " + node.l);
		}
	}

	//==========================================================
	// Artifact assembly (versioned, JSON-round-trippable)
	//==========================================================

	function compileBundle(templates) {
		var map = {};
		if (Array.isArray(templates)) {
			templates.forEach(function (t) {
				if (!t || typeof t.name !== "string") { throw CspValidationError("compileBundle expects [{name, markup}] or {name: markup}"); }
				map[t.name] = compileProgram(t.markup, { name: t.name });
			});
		} else if (isPlainObject(templates)) {
			Object.keys(templates).forEach(function (name) {
				map[name] = compileProgram(templates[name], { name: name });
			});
		} else {
			throw CspValidationError("compileBundle expects an object map or array of {name, markup}");
		}
		return { f: FORMAT, v: VERSION, t: map };
	}

	function precompile(markup, options) {
		options = options || {};
		var name = options.name || "template";
		var art = compileBundle((function () { var o = {}; o[name] = markup; return o; })());
		return art;
	}

	//==========================================================
	// Artifact validation: version + opcodes + operands
	//==========================================================

	function validateArtifact(art) {
		if (!isPlainObject(art)) { throw CspValidationError("Artifact must be a JSON object"); }
		if (art.f !== FORMAT) {
			throw CspValidationError("Unrecognized artifact format '" + art.f + "': expected '" + FORMAT + "'");
		}
		if (art.v !== VERSION) {
			throw CspValidationError("Unsupported artifact version " + art.v + ": this runtime supports version " + VERSION + " (re-precompile with the offline entry)");
		}
		if (!isPlainObject(art.t)) { throw CspValidationError("Artifact is missing the 't' template map"); }
		Object.keys(art.t).forEach(function (name) {
			validateProgram(art.t[name], name);
		});
		return art;
	}

	function validateProgram(p, name) {
		if (!isPlainObject(p) || typeof p.n !== "string" || !Array.isArray(p.b)) {
			throw CspValidationError("Template '" + name + "' is malformed (expected {n, b[]})");
		}
		p.b.forEach(function (node, idx) { validateNode(node, "t:" + name + ".b[" + idx + "]"); });
	}

	function validateNode(node, path) {
		if (!isPlainObject(node) || typeof node.x !== "string") {
			throw CspValidationError("Invalid node at " + path);
		}
		if (node.x === "s") {
			if (typeof node.s !== "string") { throw CspValidationError("Text node at " + path + " must contain a string"); }
			return;
		}
		if (node.x === "g") {
			if (node.g !== "v" && node.g !== "t") { throw CspValidationError("Group at " + path + " has invalid kind '" + node.g + "'"); }
			if (typeof node.tag !== "string" || !IDENT_RE.test(node.tag) && node.tag !== ":") {
				throw CspValidationError("Group at " + path + " has invalid tag name");
			}
			if (node.g === "v" && node.cv !== null && (typeof node.cv !== "string" || !IDENT_RE.test(node.cv))) {
				throw CspValidationError("Value group at " + path + " has invalid converter");
			}
			if (!Array.isArray(node.br) || !node.br.length) { throw CspValidationError("Group at " + path + " has no branches"); }
			if (node.oe != null) { validateCode(node.oe, path + ".oe"); }
			node.br.forEach(function (br, bi) { validateBranch(br, path + ".br[" + bi + "]"); });
			return;
		}
		throw CspValidationError("Unknown node kind '" + node.x + "' at " + path);
	}

	function validateBranch(br, path) {
		if (!isPlainObject(br)) { throw CspValidationError("Invalid branch at " + path); }
		if (!Array.isArray(br.a)) { throw CspValidationError("Branch at " + path + " has invalid args"); }
		br.a.forEach(function (code, i) { validateCode(code, path + ".a[" + i + "]"); });
		if (!isPlainObject(br.p)) { throw CspValidationError("Branch at " + path + " has invalid props"); }
		Object.keys(br.p).forEach(function (k) {
			if (!IDENT_RE.test(k) || BLOCKED_KEYS[k]) { throw CspValidationError("Invalid prop key '" + k + "' at " + path); }
			validateCode(br.p[k], path + ".p." + k);
		});
		if (!isPlainObject(br.c)) { throw CspValidationError("Branch at " + path + " has invalid ctx"); }
		Object.keys(br.c).forEach(function (k) {
			if (!IDENT_RE.test(k) || BLOCKED_KEYS[k]) { throw CspValidationError("Invalid ctx key '" + k + "' at " + path); }
			validateCode(br.c[k], path + ".c." + k);
		});
		if (!isPlainObject(br.pn) || !Array.isArray(br.pn.a) || !isPlainObject(br.pn.p) || !isPlainObject(br.pn.c)) {
			throw CspValidationError("Branch at " + path + " has invalid param names");
		}
		if (br.body != null) {
			if (!Array.isArray(br.body)) { throw CspValidationError("Branch body at " + path + " must be a node array"); }
			br.body.forEach(function (node, i) { validateNode(node, path + ".body[" + i + "]"); });
		}
	}

	function validateCode(code, path) {
		if (!Array.isArray(code)) { throw CspValidationError("Expression bytecode at " + path + " must be an instruction array"); }
		code.forEach(function (ins, pc) {
			if (!Array.isArray(ins) || typeof ins[0] !== "string") {
				throw CspValidationError("Invalid instruction at " + path + "#" + pc);
			}
			validateInstruction(ins, code, path + "#" + pc);
		});
	}

	function validateIdentOperand(v, path, allowBlocked) {
		if (typeof v !== "string" || !IDENT_RE.test(v) || (!allowBlocked && BLOCKED_KEYS[v])) {
			throw CspValidationError("Invalid identifier operand at " + path + ": " + JSON.stringify(v));
		}
	}

	function validateSegments(v, path) {
		if (!Array.isArray(v) || v.length === 0) { throw CspValidationError("Path segments must be a non-empty array at " + path); }
		v.forEach(function (seg) { validateIdentOperand(seg, path); });
	}

	function validateJumpTarget(v, code, path) {
		if (typeof v !== "number" || !isFinite(v) || Math.floor(v) !== v || v < 0 || v > code.length) {
			throw CspValidationError("Invalid jump target " + JSON.stringify(v) + " at " + path);
		}
	}

	function validateArgc(v, path) {
		if (typeof v !== "number" || Math.floor(v) !== v || v < 0 || v > MAX_ARGC) {
			throw CspValidationError("Invalid argument count " + JSON.stringify(v) + " at " + path);
		}
	}

	function validateInstruction(ins, code, path) {
		var op = ins[0];
		switch (op) {
			case OP.PUSH:
				if (ins.length !== 2 || !isPrimitive(ins[1]) || typeof ins[1] === "bigint" ||
					(typeof ins[1] === "number" && !isFinite(ins[1]))) {
					throw CspValidationError("PUSH operand must be a JSON primitive at " + path);
				}
				break;
			case OP.DATA: case OP.VIEW: case OP.NOT: case OP.NEG: case OP.POS:
			case OP.ADD: case OP.SUB: case OP.MUL: case OP.DIV: case OP.MOD:
			case OP.EQ: case OP.NE: case OP.SEQ: case OP.SNE:
			case OP.LT: case OP.GT: case OP.LE: case OP.GE:
			case OP.POP:
				if (ins.length !== 1) { throw CspValidationError("Opcode " + op + " takes no operands at " + path); }
				break;
			case OP.VGET:
				if (ins.length !== 2 || !VIEW_KEYS[ins[1]]) { throw CspValidationError("VGET key not whitelisted at " + path); }
				break;
			case OP.DPATH: case OP.GPATH:
				if (ins.length !== 2) { throw CspValidationError(op + " requires segments at " + path); }
				validateSegments(ins[1], path);
				break;
			case OP.HREF:
				if (ins.length !== 2) { throw CspValidationError("HREF requires helper name at " + path); }
				validateIdentOperand(ins[1], path);
				break;
			case OP.HCALL:
				if (ins.length !== 3) { throw CspValidationError("HCALL requires name and argc at " + path); }
				validateIdentOperand(ins[1], path);
				validateArgc(ins[2], path);
				break;
			case OP.HMCALL:
				if (ins.length !== 4) { throw CspValidationError("HMCALL requires helper, segments and argc at " + path); }
				validateIdentOperand(ins[1], path);
				validateSegments(ins[2], path);
				validateArgc(ins[3], path);
				break;
			case OP.VCALL:
				if (ins.length !== 3 || !VIEW_CALLS[ins[1]]) { throw CspValidationError("VCALL target not whitelisted at " + path); }
				validateArgc(ins[2], path);
				break;
			case OP.JMP: case OP.JTRUE: case OP.JFALSE:
				if (ins.length !== 2) { throw CspValidationError("Jump opcode requires target at " + path); }
				validateJumpTarget(ins[1], code, path);
				break;
			default:
				throw CspValidationError("Unknown opcode '" + op + "' at " + path);
		}
	}

	//==========================================================
	// Stack VM
	//==========================================================

	function runCode(code, ctx) {
		var stack = [];
		var pc = 0;
		var guard = 0;
		while (pc < code.length) {
			if (++guard > 10000000) { throw new Error("CSP VM: instruction limit exceeded"); }
			var ins = code[pc++];
			var op = ins[0];
			switch (op) {
				case OP.PUSH: stack.push(ins[1]); break;
				case OP.DATA: stack.push(ctx.data); break;
				case OP.VIEW: stack.push(ctx.view); break;
				case OP.VGET: {
					var key = ins[1];
					if (BLOCKED_KEYS[key]) { throw new Error("CSP VM: blocked View property '" + key + "'"); }
					stack.push(ctx.view == null ? undefined : ctx.view[key]);
					break;
				}
				case OP.DPATH: stack.push(walkPath(ctx.data, ins[1])); break;
				case OP.GPATH: {
					var base = stack.pop();
					stack.push(walkPath(base, ins[1]));
					break;
				}
				case OP.HREF: stack.push(resolveHelper(ctx.view, ins[1])); break;
				case OP.HCALL: {
					var argc = ins[2];
					var args = stack.splice(stack.length - argc, argc);
					var fn = resolveHelper(ctx.view, ins[1]);
					if (typeof fn !== "function") {
						throw new TypeError("JsRender CSP: helper '~" + ins[1] + "' is not a registered function");
					}
					stack.push(fn.apply(ctx.view, args));
					break;
				}
				case OP.HMCALL: {
					var hargc = ins[3];
					var hargs = stack.splice(stack.length - hargc, hargc);
					var root = resolveHelper(ctx.view, ins[1]);
					if (root == null) { throw new TypeError("JsRender CSP: helper root '~" + ins[1] + "' is not registered"); }
					var receiver = root, segs = ins[2];
					for (var s = 0; s < segs.length - 1; s++) { receiver = safeGet(receiver, segs[s]); }
					var method = safeGet(receiver, segs[segs.length - 1]);
					if (typeof method !== "function") {
						throw new TypeError("JsRender CSP: helper method '~" + ins[1] + "." + segs.join(".") + "' is not a function");
					}
					stack.push(method.apply(receiver, hargs));
					break;
				}
				case OP.VCALL: {
					var vargc = ins[2];
					var vargs = stack.splice(stack.length - vargc, vargc);
					if (ins[1] !== "getIndex" || typeof ctx.view.getIndex !== "function") {
						throw new TypeError("JsRender CSP: View method '" + ins[1] + "' is not allowed");
					}
					stack.push(ctx.view.getIndex.apply(ctx.view, vargs));
					break;
				}
				case OP.NOT: stack.push(!stack.pop()); break;
				case OP.NEG: stack.push(-stack.pop()); break;
				case OP.POS: stack.push(+stack.pop()); break;
				case OP.ADD: { var rb = stack.pop(), la = stack.pop(); stack.push(la + rb); break; }
				case OP.SUB: { var rs = stack.pop(), ls = stack.pop(); stack.push(ls - rs); break; }
				case OP.MUL: { var rm = stack.pop(), lm = stack.pop(); stack.push(lm * rm); break; }
				case OP.DIV: { var rd = stack.pop(), ld = stack.pop(); stack.push(ld / rd); break; }
				case OP.MOD: { var rmo = stack.pop(), lmo = stack.pop(); stack.push(lmo % rmo); break; }
				case OP.EQ: { var re = stack.pop(), le = stack.pop(); stack.push(le == re); break; }
				case OP.NE: { var rn = stack.pop(), ln = stack.pop(); stack.push(ln != rn); break; }
				case OP.SEQ: { var rq = stack.pop(), lq = stack.pop(); stack.push(lq === rq); break; }
				case OP.SNE: { var rsn = stack.pop(), lsn = stack.pop(); stack.push(lsn !== rsn); break; }
				case OP.LT: { var rl = stack.pop(), ll = stack.pop(); stack.push(ll < rl); break; }
				case OP.GT: { var rg = stack.pop(), lg = stack.pop(); stack.push(lg > rg); break; }
				case OP.LE: { var rle = stack.pop(), lle = stack.pop(); stack.push(lle <= rle); break; }
				case OP.GE: { var rge = stack.pop(), lge = stack.pop(); stack.push(lge >= rge); break; }
				case OP.POP: stack.pop(); break;
				case OP.JMP: pc = ins[1]; break;
				case OP.JTRUE: if (stack[stack.length - 1]) { pc = ins[1]; } break;
				case OP.JFALSE: if (!stack[stack.length - 1]) { pc = ins[1]; } break;
				default:
					throw CspValidationError("Runtime encountered unknown opcode '" + op + "'");
			}
		}
		return stack.length ? stack[stack.length - 1] : undefined;
	}

	function safeGet(base, key) {
		if (BLOCKED_KEYS[key]) { throw new Error("JsRender CSP: blocked property access to '" + key + "'"); }
		if (base === null || base === undefined) {
			throw new TypeError("Cannot read properties of " + (base === null ? "null" : "undefined") + " (reading '" + key + "')");
		}
		return base[key];
	}

	function walkPath(base, segments) {
		var cur = base;
		for (var i = 0; i < segments.length; i++) { cur = safeGet(cur, segments[i]); }
		return cur;
	}

	function resolveHelper(view, name) {
		if (!view || typeof view.ctxPrm !== "function") {
			throw new Error("JsRender CSP: no View context available for helper '~" + name + "'");
		}
		// View#ctxPrm resolves render-context helpers and the registered helper
		// store with the same this-binding semantics as legacy compiled code.
		return view.ctxPrm(name);
	}

	//==========================================================
	// CSP runtime factory bound to a JsRender namespace
	//==========================================================

	function createCsp(jsr) {
		if (!jsr || !jsr.views || !jsr.views.sub) {
			throw new Error("JsRender CSP: createCsp expects the JsRender namespace (jsrender / require('jsrender-node'))");
		}
		var sub = jsr.views.sub;
		if (typeof sub._tag !== "function" || typeof sub._cnvt !== "function" || typeof sub.View !== "function") {
			throw new Error("JsRender CSP: the provided JsRender runtime is missing views.sub._tag/_cnvt/View");
		}

		function runProgram(program, tmpl, data, view, j) {
			var ctx = { data: data, view: view, j: j || sub };
			var out = "";
			var nodes = program.b;
			for (var i = 0; i < nodes.length; i++) {
				var node = nodes[i];
				if (node.x === "s") { out += node.s; continue; }
				out += runGroup(node, tmpl, ctx);
			}
			return out;
		}

		function evalCode(code, ctx) { return runCode(code, ctx); }

		function buildTagCtx(branch, ctx) {
			var args = branch.a.map(function (code) { return runCode(code, ctx); });
			var props = {}, cctx = {};
			Object.keys(branch.p).forEach(function (k) { props[k] = runCode(branch.p[k], ctx); });
			Object.keys(branch.c).forEach(function (k) { cctx[k] = runCode(branch.c[k], ctx); });
			return {
				args: args,
				props: props,
				ctx: cctx,
				params: {
					args: branch.pn.a.slice(),
					props: branch.pn.p,
					ctx: branch.pn.c
				},
				tmpl: branch._tmplIndex === undefined ? false : branch._tmplIndex
			};
		}

		function runGroup(group, tmpl, ctx) {
			var view = ctx.view;

			if (group.g === "v") {
				var branch = group.br[0];
				var value = runCode(branch.a[0], ctx);
				var tagCtx = {
					args: [value],
					props: {},
					ctx: {},
					params: { args: branch.pn.a.slice(), props: {}, ctx: {} },
					tmpl: false
				};
				// Route through JsRender's own converter pipeline:
				//   cv === null  -> raw {{:expr}} (convertVal returns args[0] or "")
				//   cv === "html"-> {{>expr}} HTML encoder
				//   cv === name  -> registered converter {{name:expr}}
				return sub._cnvt(group.cv == null ? "" : group.cv, view, tagCtx);
			}

			var tagCtxs;
			try {
				tagCtxs = group.br.map(function (br) { return buildTagCtx(br, ctx); });
				return sub._tag(group.tag, view, tmpl, tagCtxs);
			} catch (e) {
				if (group.oe) {
					var fallback = runCode(group.oe, ctx);
					return sub._err ? sub._err(e, view, fallback) : "{Error: " + (e.message || e) + "}";
				}
				throw e;
			}
		}

		// Root render driver: mirrors renderContent()/renderWithViews() for a
		// useViews template, creating the same View tree (array + item views
		// with index/parent links) that the legacy entry builds.
		function renderRoot(tmpl, data, context, noIteration) {
			if (context === true) { noIteration = true; context = undefined; }
			if (context == null || typeof context !== "object") { context = {}; }
			context.root = data;
			var View = sub.View;
			var j = sub;
			if (Array.isArray(data) && !noIteration) {
				var arrayView = new View(context, "array", undefined, data, tmpl);
				var out = "";
				for (var i = 0; i < data.length; i++) {
					var child = new View(context, "item", arrayView, data[i], tmpl, i);
					out += tmpl.fn(data[i], child, j);
				}
				return out;
			}
			var view = new View(context, "data", undefined, data, tmpl);
			return tmpl.fn(data, view, j);
		}

		function buildTmpl(program, name, registryMap) {
			var tmpl = {
				_is: "template",
				tmplName: program.n || name,
				tmpls: [],
				bnds: [],
				useViews: true,
				templates: registryMap,
				markup: "",
				render: function (data, context, noIteration) {
					return renderRoot(tmpl, data, context, noIteration);
				},
				fn: null
			};
			tmpl.fn = function (data, view, j) {
				return runProgram(program, tmpl, data, view, j);
			};
			// Assign the 1-based tmpls[] indices used by renderTag's content
			// protocol (parentTmpl.tmpls[tagCtx.tmpl - 1]), in the same
			// branch/order as the legacy buildCode nested-template push.
			program.b.forEach(function (node) {
				if (node.x !== "g") { return; }
				node.br.forEach(function (br) {
					if (Array.isArray(br.body)) {
						var child = buildTmpl({ n: (program.n || name) + "/" + node.tag, b: br.body }, name, registryMap);
						tmpl.tmpls.push(child);
						br._tmplIndex = tmpl.tmpls.length;
					} else {
						br._tmplIndex = false;
					}
				});
			});
			return tmpl;
		}

		function load(artifact, options) {
			options = options || {};
			validateArtifact(artifact);
			var registryMap = {};
			var templates = {};
			Object.keys(artifact.t).forEach(function (name) {
				var tmpl = buildTmpl(artifact.t[name], name, registryMap);
				templates[name] = tmpl;
				registryMap[name] = tmpl;
			});
			if (options.register !== false && jsr.views && jsr.views.templates) {
				Object.keys(templates).forEach(function (name) {
					// Register the CSP template in JsRender's named-template
					// store so {{include tmpl="name"}} resolves identically
					// to the legacy entry (getRsc -> $views.templates).
					jsr.views.templates[name] = templates[name];
				});
			}
			return {
				artifact: artifact,
				templates: templates,
				names: Object.keys(templates),
				get: function (name) { return templates[name]; },
				render: function (nameOrData, maybeData, context) {
					var name, data;
					if (typeof nameOrData === "string" && templates[nameOrData]) {
						name = nameOrData; data = maybeData;
					} else {
						name = artifact && artifact.t && Object.keys(artifact.t)[0];
						data = nameOrData; context = maybeData;
					}
					return templates[name].render(data, context);
				}
			};
		}

		function render(artifact, data, context, options) {
			options = options || {};
			var bundle;
			if (artifact && artifact.templates && artifact.artifact) {
				bundle = artifact;
			} else {
				var art = typeof artifact === "string" ? JSON.parse(artifact) : artifact;
				bundle = load(art, { register: options.register });
			}
			var name = options.name || (bundle.names.length === 1 ? bundle.names[0] : bundle.names[0]);
			return bundle.templates[name].render(data, context, options.noIteration);
		}

		var api = {
			format: FORMAT,
			version: VERSION,
			op: OP,
			jsr: jsr,
			core: coreNamespace,
			compileProgram: compileProgram,
			compileBundle: compileBundle,
			precompileBundle: compileBundle,
			precompile: precompile,
			compileMarkup: function (markup, options) { return precompile(markup, options); },
			validateArtifact: validateArtifact,
			load: load,
			loadArtifact: load,
			render: render,
			renderJson: function (json, data, context, options) {
				return render(JSON.parse(json), data, context, options);
			},
			createCsp: createCsp
		};
		return api;
	}

	// Namespace returned to UMD consumers. createCsp is defined above and
	// referenced by the factory return; build the public core object.
	var coreNamespace = {
		FORMAT: FORMAT,
		VERSION: VERSION,
		OP: OP,
		CspCompileError: CspCompileError,
		CspValidationError: CspValidationError,
		compileProgram: compileProgram,
		compileMarkup: function (markup, options) { return precompile(markup, options); },
		compileBundle: compileBundle,
		precompileBundle: compileBundle,
		precompile: precompile,
		validateArtifact: validateArtifact,
		createCsp: createCsp,
		attach: function (jsr) {
			var api = createCsp(jsr);
			if (jsr) { jsr.csp = api; }
			this.api = api;
			return api;
		}
	};

	return coreNamespace;
});
