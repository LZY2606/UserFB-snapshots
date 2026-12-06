/*!
 * JsRender CSP-safe subsystem (shared verbatim by jsrender.js and jsrender-node.js)
 *
 * Offline precompilation entry:
 *   jsrender.csp.compile(markup, options?)  -> versioned, JSON-round-trippable artifact
 *
 * CSP runtime entry (no eval, no Function constructor, no script injection):
 *   jsrender.csp.loadTemplate(artifact, options?) -> renderable template
 *
 * The artifact holds declarative opcodes only. Every opcode and operand is
 * validated on load, so a forged artifact cannot reach any callable outside the
 * registered helper/tag/converter registries. It reuses the existing JsRender
 * View / renderTag / convertVal machinery rather than introducing a second
 * template engine.
 *
 * The standalone copy in this file is wrapped as a UMD factory; when embedded
 * in the two main entries the wrapper (below the marker) is stripped and the
 * factory is invoked with their $views object.
 */
(function(global, factory) {
	if (typeof module === "object" && module.exports) {
		module.exports = factory; // Standalone build: export the factory for tests
	}
}(typeof globalThis !== "undefined" ? globalThis : this, function createJsRenderCsp($views) {
"use strict";
/*CSP_BODY_START*/

var VERSION = 1,
	$sub = $views.sub,
	STRING = "string",
	OBJECT = "object",

	// ----- Expression opcodes (numeric for compact artifacts) -----
	OP_LIT      = 1,  // [OP_LIT, literal primitive]
	OP_DATA     = 2,  // [OP_DATA, null] push current data
	OP_VIEW     = 3,  // [OP_VIEW, null] push current view
	OP_CTX      = 4,  // [OP_CTX, helperName] view.ctxPrm(name) (registry only)
	OP_GET      = 5,  // [OP_GET, propertyName] static member access
	OP_GETX     = 6,  // [OP_GETX, null] computed member access (pops key)
	OP_CALL     = 7,  // [OP_CALL, argc] call a registry helper (no receiver)
	OP_CALLM    = 8,  // [OP_CALLM, [propertyName, argc]] method on a registry helper object
	OP_UNARY    = 9,  // [OP_UNARY, '!' | '-' | '+']
	OP_BIN      = 10, // [OP_BIN, operator]
	OP_JMP      = 11, // [OP_JMP, instructionIndex]
	OP_JMPF     = 12, // [OP_JMPF, instructionIndex] && : pop only when truthy; falsy keeps left value
	OP_JMPT     = 13, // [OP_JMPT, instructionIndex] || : pop only when falsy; truthy keeps left value
	OP_GETINDEX = 14, // [OP_GETINDEX, null] view.getIndex() (whitelisted view builtin)
	OP_JMPFC    = 15, // [OP_JMPFC, instructionIndex] ternary: always pop test, jump to else when falsy

	// Node discriminators for the template tree
	N_TEXT = "text", N_GET = "get", N_HTML = "html", N_CONV = "conv",
	N_TAG = "tag", N_BLOCK = "block",

	FORBIDDEN_MEMBERS = { constructor: 1, __proto__: 1, prototype: 1 },

	BIN_OPS = {
		"||": 1, "&&": 1,
		"==": 1, "!=": 1, "===": 1, "!==": 1,
		"<": 1, ">": 1, "<=": 1, ">=": 1,
		"+": 1, "-": 1, "*": 1, "/": 1, "%": 1
	},
	UNARY_OPS = { "!": 1, "-": 1, "+": 1 },
	BIN_PRECEDENCE = {
		"||": 1, "&&": 2,
		"==": 3, "!=": 3, "===": 3, "!==": 3,
		"<": 4, ">": 4, "<=": 4, ">=": 4,
		"+": 5, "-": 5, "*": 6, "/": 6, "%": 6
	},
	BIN_EVAL = {
		"||": function(l, r) { return l || r; },
		"&&": function(l, r) { return l && r; },
		"==": function(l, r) { return l == r; }, // jshint ignore:line
		"!=": function(l, r) { return l != r; }, // jshint ignore:line
		"===": function(l, r) { return l === r; },
		"!==": function(l, r) { return l !== r; },
		"<": function(l, r) { return l < r; },
		">": function(l, r) { return l > r; },
		"<=": function(l, r) { return l <= r; },
		">=": function(l, r) { return l >= r; },
		"+": function(l, r) { return l + r; },
		"-": function(l, r) { return l - r; },
		"*": function(l, r) { return l * r; },
		"/": function(l, r) { return l / r; },
		"%": function(l, r) { return l % r; }
	},
	rNewLine = /[ \t]*(\r\n|\n|\r)/g;

function cspError(message, line, col) {
	var where = line === undefined ? "" : " (line " + line + ", col " + col + ")";
	var err = new $sub.Err("CSP compile error" + where + ": " + message);
	err.csp = true;
	err.line = line;
	err.col = col;
	return err;
}

function isName(token) {
	return typeof token === STRING && /^[A-Za-z_$][\w$]*$/.test(token);
}

function lineCol(src, index) {
	var line = 1, col = 1, i;
	for (i = 0; i < index && i < src.length; i++) {
		if (src.charAt(i) === "\n") { line++; col = 1; } else { col++; }
	}
	return { line: line, col: col };
}

//=====================================================================
// Expression lexer
//=====================================================================

function lexExpression(src, baseLine) {
	var tokens = [], i = 0, ch, start, q, str, loc, name, num, two, three;
	while (i < src.length) {
		ch = src.charAt(i);
		if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") { i++; continue; }
		loc = lineCol(src, i);
		loc.line += baseLine - 1;
		start = i;

		if (ch === '"' || ch === "'") {
			q = ch; i++; str = "";
			while (i < src.length && src.charAt(i) !== q) {
				if (src.charAt(i) === "\\") {
					i++;
					switch (src.charAt(i)) {
						case "n": str += "\n"; break;
						case "t": str += "\t"; break;
						case "r": str += "\r"; break;
						case "b": str += "\b"; break;
						case "f": str += "\f"; break;
						case "v": str += "\v"; break;
						case "0": str += "\0"; break;
						case "u":
							str += String.fromCharCode(parseInt(src.substr(i + 1, 4), 16));
							i += 4;
							break;
						case "x":
							str += String.fromCharCode(parseInt(src.substr(i + 1, 2), 16));
							i += 2;
							break;
						default: str += src.charAt(i);
					}
				} else {
					str += src.charAt(i);
				}
				i++;
			}
			if (i >= src.length) {
				throw cspError("unterminated string literal in expression: " + src, loc.line, loc.col);
			}
			i++; // closing quote
			tokens.push({ type: "lit", value: str, line: loc.line, col: loc.col });
			continue;
		}
		if (/[0-9]/.test(ch)) {
			num = /^\d+(\.\d+)?/.exec(src.slice(i));
			i += num[0].length;
			if (/[0-9.]/.test(src.charAt(i) || "")) {
				throw cspError("invalid numeric literal: " + src.slice(start, i + 1), loc.line, loc.col);
			}
			tokens.push({ type: "lit", value: parseFloat(num[0]), line: loc.line, col: loc.col });
			continue;
		}
		if (/[A-Za-z_$]/.test(ch)) {
			name = /^[A-Za-z_$][\w$]*/.exec(src.slice(i))[0];
			i += name.length;
			if (name === "true" || name === "false") {
				tokens.push({ type: "lit", value: name === "true", line: loc.line, col: loc.col });
			} else if (name === "null") {
				tokens.push({ type: "lit", value: null, line: loc.line, col: loc.col });
			} else if (name === "new") {
				throw cspError("'new' / constructor calls are not supported in CSP templates: " + src, loc.line, loc.col);
			} else {
				tokens.push({ type: "name", value: name, line: loc.line, col: loc.col });
			}
			continue;
		}
		three = src.substr(i, 3);
		two = src.substr(i, 2);
		if (three === "===" || three === "!==") {
			tokens.push({ type: "op", value: three, line: loc.line, col: loc.col }); i += 3; continue;
		}
		if (two === "==" || two === "!=" || two === "<=" || two === ">=" || two === "&&" || two === "||") {
			tokens.push({ type: "op", value: two, line: loc.line, col: loc.col }); i += 2; continue;
		}
		if (two === "++" || two === "--") {
			throw cspError("assignment / mutation operators are not supported in CSP templates: " + two, loc.line, loc.col);
		}
		if (ch === "=") {
			throw cspError("assignment is not supported in CSP templates: " + src, loc.line, loc.col);
		}
		if ("+-*/%<>!?:()[].,~#".indexOf(ch) >= 0) {
			tokens.push({ type: "op", value: ch, line: loc.line, col: loc.col }); i++; continue;
		}
		throw cspError("unexpected character '" + ch + "' in expression: " + src, loc.line, loc.col);
	}
	tokens.push({ type: "end" });
	return tokens;
}

//=====================================================================
// Expression parser -> AST -> opcode program.
// Callable expressions may only originate from registered helpers (~name),
// or the whitelisted #getIndex() view builtin.
//=====================================================================

function parseExpression(src, baseLine) {
	var tokens = lexExpression(src, baseLine || 1), pos = 0;

	function peek() { return tokens[pos]; }
	function next() { return tokens[pos++]; }
	function atOp(v) { var t = tokens[pos]; return t.type === "op" && t.value === v; }
	function eatOp(v) { if (atOp(v)) { pos++; return true; } return false; }
	function expectOp(v) {
		if (!atOp(v)) {
			var t = peek();
			throw cspError("expected '" + v + "' in expression: " + src, t.line, t.col);
		}
		pos++;
	}
	function node(kind, callable) {
		return { kind: kind, callable: !!callable };
	}

	function parsePostfix() {
		var t = next(), n, member, keyExpr, argc, args, viewTok;

		if (t.type === "lit") {
			n = node("lit"); n.value = t.value;
		} else if (t.type === "op" && t.value === "(") {
			n = parseBinary(0);
			expectOp(")");
			return n;
		} else if (t.type === "op" && t.value === "~") {
			var helperTok = next();
			if (helperTok.type !== "name") {
				throw cspError("expected helper name after '~' in: " + src, helperTok.line, helperTok.col);
			}
			n = node("ctx", true); n.name = helperTok.value;
		} else if (t.type === "op" && t.value === "#") {
			viewTok = peek();
			if (viewTok.type === "name" && viewTok.value === "getIndex" && tokens[pos + 1]
				&& tokens[pos + 1].type === "op" && tokens[pos + 1].value === "(") {
				// Whitelisted view builtin, consumed as a completed call.
				next(); next(); expectOp(")");
				n = node("getindex"); // not callable further
			} else if (viewTok.type === "name") {
				next();
				if (viewTok.value === "data") {
					n = node("data");
				} else if (viewTok.value === "view") {
					n = node("view"); // #view is the view object itself (no property)
				} else {
					n = node("view"); n.prop = viewTok.value; // root, parent, index ...
				}
			} else {
				n = node("data"); // bare '#' means #data
			}
		} else if (t.type === "name") {
			if (FORBIDDEN_MEMBERS[t.value]) {
				throw cspError("access to '" + t.value + "' is not supported in CSP templates: " + src, t.line, t.col);
			}
			n = node("data"); n.prop = t.value;
		} else {
			throw cspError("unexpected token in expression: " + src, t.line, t.col);
		}

		for (;;) {
			if (atOp(".")) {
				next();
				member = next();
				if (member.type !== "name") {
					throw cspError("expected property name after '.' in: " + src, member.line, member.col);
				}
				if (FORBIDDEN_MEMBERS[member.value]) {
					throw cspError("access to '" + member.value + "' is not supported in CSP templates: " + src, member.line, member.col);
				}
				var getNode = node("get", n.callable);
				getNode.object = n; getNode.prop = member.value;
				n = getNode;
			} else if (atOp("[")) {
				next();
				keyExpr = parseBinary(0);
				expectOp("]");
				if (keyExpr.kind === "lit" && typeof keyExpr.value === STRING && FORBIDDEN_MEMBERS[keyExpr.value]) {
					throw cspError("access to '" + keyExpr.value + "' is not supported in CSP templates: " + src, t.line, t.col);
				}
				var getxNode = node("getx", n.callable);
				getxNode.object = n; getxNode.key = keyExpr;
				n = getxNode;
			} else if (atOp("(")) {
				if (!n.callable) {
					var bad = peek();
					throw cspError("only registered helpers (~name) may be called; arbitrary object methods are not supported in: "
						+ src, bad.line, bad.col);
				}
				next();
				args = [];
				if (!atOp(")")) {
					for (;;) {
						args.push(parseBinary(0));
						if (eatOp(",")) { continue; }
						break;
					}
				}
				expectOp(")");
				if (n.kind === "get") {
					// Method call on a registry helper object, e.g. ~util.foo(x)
					var callmNode = node("callm");
					callmNode.object = n.object; callmNode.prop = n.prop; callmNode.args = args;
					n = callmNode;
				} else {
					var callNode = node("call");
					callNode.callee = n; callNode.args = args;
					n = callNode;
				}
			} else {
				break;
			}
		}
		return n;
	}

	function parseUnary() {
		var t = peek();
		if (t.type === "op" && (t.value === "!" || t.value === "-" || t.value === "+")) {
			next();
			var u = node("unary");
			u.op = t.value; u.operand = parseUnary();
			return u;
		}
		return parsePostfix();
	}

	function parseBinary(minPrec) {
		var left = parseUnary(), t, op, prec, right, b;
		for (;;) {
			t = peek();
			if (t.type !== "op" || !BIN_PRECEDENCE.hasOwnProperty(t.value)) { break; }
			op = t.value; prec = BIN_PRECEDENCE[op];
			if (prec < minPrec) { break; }
			next();
			right = parseBinary(prec + 1);
			b = node("binary"); b.op = op; b.left = left; b.right = right;
			left = b;
		}
		// Ternary binds looser than every binary operator, so it is only parsed
		// at the outermost precedence level (recursive calls use minPrec >= 2).
		if (minPrec === 0 && atOp("?")) {
			next();
			var whenTrue = parseBinary(0);
			expectOp(":");
			var whenFalse = parseBinary(0);
			var c = node("cond");
			c.test = left; c.whenTrue = whenTrue; c.whenFalse = whenFalse;
			return c;
		}
		return left;
	}

	var ast = parseBinary(0);
	if (peek().type !== "end") {
		var extra = peek();
		throw cspError("unexpected token '" + extra.value + "' after expression: " + src, extra.line, extra.col);
	}

	var out = [];
	(function emit(n) {
		var i, jf, jt, condJmp, endJmp;
		switch (n.kind) {
			case "lit":
				out.push([OP_LIT, n.value]);
				break;
			case "data":
				out.push([OP_DATA, null]);
				if (n.prop) { out.push([OP_GET, n.prop]); }
				break;
			case "view":
				out.push([OP_VIEW, null]);
				if (n.prop) { out.push([OP_GET, n.prop]); }
				break;
			case "ctx":
				out.push([OP_CTX, n.name]);
				break;
			case "getindex":
				out.push([OP_GETINDEX, null]);
				break;
			case "get":
				emit(n.object);
				out.push([OP_GET, n.prop]);
				break;
			case "getx":
				emit(n.object);
				emit(n.key);
				out.push([OP_GETX, null]);
				break;
			case "call":
				emit(n.callee);
				for (i = 0; i < n.args.length; i++) { emit(n.args[i]); }
				out.push([OP_CALL, n.args.length]);
				break;
			case "callm":
				emit(n.object);
				for (i = 0; i < n.args.length; i++) { emit(n.args[i]); }
				out.push([OP_CALLM, [n.prop, n.args.length]]);
				break;
			case "unary":
				emit(n.operand);
				out.push([OP_UNARY, n.op]);
				break;
			case "binary":
				if (n.op === "&&") {
					emit(n.left);
					out.push([OP_JMPF, -1]); jf = out.length - 1;
					emit(n.right);
					out[jf][1] = out.length;
				} else if (n.op === "||") {
					emit(n.left);
					out.push([OP_JMPT, -1]); jt = out.length - 1;
					emit(n.right);
					out[jt][1] = out.length;
				} else {
					emit(n.left); emit(n.right);
					out.push([OP_BIN, n.op]);
				}
				break;
			case "cond":
				emit(n.test);
				out.push([OP_JMPFC, -1]); condJmp = out.length - 1;
				emit(n.whenTrue);
				out.push([OP_JMP, -1]); endJmp = out.length - 1;
				out[condJmp][1] = out.length;
				emit(n.whenFalse);
				out[endJmp][1] = out.length;
				break;
			default:
				throw cspError("internal: unknown AST node " + n.kind);
		}
	})(ast);
	return out;
}

function compileProgram(src, baseLine) {
	if (!src || !src.trim()) {
		throw cspError("empty expression", baseLine, 1);
	}
	return parseExpression(src, baseLine);
}

//=====================================================================
// Stack-machine expression runtime (no eval / Function)
//=====================================================================

function runProgram(program, data, view) {
	var stack = [], k, ins, op, arg, left, right, cond, args, fn, obj, key, argc, member;
	for (k = 0; k < program.length; k++) {
		ins = program[k];
		op = ins[0];
		arg = ins[1];
		switch (op) {
			case OP_LIT: stack.push(arg); break;
			case OP_DATA: stack.push(data); break;
			case OP_VIEW: stack.push(view); break;
			case OP_CTX: stack.push(view.ctxPrm(arg)); break;
			case OP_GETINDEX: stack.push(view.getIndex()); break;
			case OP_GET:
				obj = stack.pop();
				if (obj == null) { throw new TypeError("Cannot read properties of " + obj + " (reading '" + arg + "')"); }
				stack.push(obj[arg]);
				break;
			case OP_GETX:
				key = stack.pop();
				obj = stack.pop();
				if (typeof key === STRING && FORBIDDEN_MEMBERS[key]) {
					throw new $sub.Err("CSP runtime error: access to '" + key + "' is not allowed");
				}
				if (obj == null) { throw new TypeError("Cannot read properties of " + obj + " (reading '" + key + "')"); }
				stack.push(obj[key]);
				break;
			case OP_CALL:
				argc = arg;
				args = argc ? stack.splice(stack.length - argc, argc) : [];
				fn = stack.pop();
				if (typeof fn !== "function") {
					throw new TypeError("value is not a registered helper function");
				}
				// Match JsRender: a helper called without a receiver runs with the view as `this`.
				stack.push(fn.apply(view, args));
				break;
			case OP_CALLM:
				member = arg[0];
				argc = arg[1];
				args = argc ? stack.splice(stack.length - argc, argc) : [];
				obj = stack.pop();
				if (obj == null) { throw new TypeError("Cannot read properties of " + obj + " (reading '" + member + "')"); }
				fn = obj[member];
				if (typeof fn !== "function") {
					throw new TypeError("'" + member + "' is not a function on the registered helper");
				}
				stack.push(fn.apply(obj, args));
				break;
			case OP_UNARY:
				right = stack.pop();
				stack.push(arg === "!" ? !right : arg === "-" ? -right : +right);
				break;
			case OP_BIN:
				right = stack.pop(); left = stack.pop();
				stack.push(BIN_EVAL[arg](left, right));
				break;
			case OP_JMP: k = arg - 1; break;
			case OP_JMPF: // && : falsy keeps the left value as the result and skips the right side
				cond = stack[stack.length - 1];
				if (!cond) { k = arg - 1; } else { stack.pop(); }
				break;
			case OP_JMPT: // || : truthy keeps the left value as the result and skips the right side
				cond = stack[stack.length - 1];
				if (cond) { k = arg - 1; } else { stack.pop(); }
				break;
			case OP_JMPFC: // ternary: the test value is discarded either way
				cond = stack.pop();
				if (!cond) { k = arg - 1; }
				break;
			default:
				throw cspError("unknown opcode " + op);
		}
	}
	if (stack.length !== 1) {
		throw cspError("malformed expression program");
	}
	return stack[0];
}

//=====================================================================
// Artifact validation (version, opcodes, operands)
//=====================================================================

function validateProgram(program, path) {
	if (!Array.isArray(program)) { throw cspError(path + " must be an opcode array"); }
	var k, ins, op, arg;
	for (k = 0; k < program.length; k++) {
		ins = program[k];
		if (!Array.isArray(ins) || ins.length !== 2) {
			throw cspError(path + " instruction " + k + " must be a two-element [opcode, operand] array");
		}
		op = ins[0]; arg = ins[1];
		switch (op) {
			case OP_LIT:
				if (arg === null || typeof arg === STRING || typeof arg === "number" || typeof arg === "boolean") { break; }
				throw cspError(path + " instruction " + k + ": literal operand must be a JSON primitive");
			case OP_DATA: case OP_VIEW: case OP_GETX: case OP_GETINDEX:
				if (arg !== null) { throw cspError(path + " instruction " + k + ": operand must be null"); }
				break;
			case OP_CTX:
				if (!isName(arg)) { throw cspError(path + " instruction " + k + ": invalid helper name"); }
				break;
			case OP_GET:
				if (typeof arg !== STRING || !arg || FORBIDDEN_MEMBERS[arg]) {
					throw cspError(path + " instruction " + k + ": invalid property operand");
				}
				break;
			case OP_CALL:
				if (typeof arg !== "number" || arg < 0 || (arg | 0) !== arg) {
					throw cspError(path + " instruction " + k + ": invalid argument count");
				}
				break;
			case OP_CALLM:
				if (!Array.isArray(arg) || arg.length !== 2 || typeof arg[0] !== STRING || FORBIDDEN_MEMBERS[arg[0]]
					|| typeof arg[1] !== "number" || arg[1] < 0 || (arg[1] | 0) !== arg[1]) {
					throw cspError(path + " instruction " + k + ": invalid method-call operand");
				}
				break;
			case OP_UNARY:
				if (!UNARY_OPS[arg]) { throw cspError(path + " instruction " + k + ": invalid unary operator"); }
				break;
			case OP_BIN:
				if (!BIN_OPS[arg]) { throw cspError(path + " instruction " + k + ": invalid binary operator"); }
				break;
			case OP_JMP: case OP_JMPF: case OP_JMPT: case OP_JMPFC:
				if (typeof arg !== "number" || (arg | 0) !== arg || arg < 0 || arg > program.length) {
					throw cspError(path + " instruction " + k + ": jump target out of range");
				}
				break;
			default:
				throw cspError(path + " instruction " + k + ": unknown opcode " + op);
		}
	}
	validateProgramFlow(program, path);
}

// Forward abstract interpretation proving that every CALL / CALLM can only
// reach a value originating from a registered helper (OP_CTX). Each abstract
// stack slot records whether the value is registry-derived (true) or plain
// data (false). Jumps are forward-only, so a single pass with state merging at
// jump targets is sufficient; a forged program that would invoke a data-object
// function (or has unbalanced control flow) is rejected here, at load time.
function validateProgramFlow(program, path) {
	var BLOCKED = {}, // fall-through into this index is impossible
		incoming = new Array(program.length + 1), // merged abstract stack on entry
		i, ins, op, arg, stack, target, merged, argc;

	function clone(s) { return s.slice(); }
	function mergeAt(idx, s) {
		if (incoming[idx] === undefined || incoming[idx] === BLOCKED) {
			incoming[idx] = clone(s);
		} else {
			if (incoming[idx].length !== s.length) {
				throw cspError(path + ": unbalanced stack at jump target " + idx);
			}
			for (var m = 0; m < s.length; m++) {
				// Registry-derived only if every incoming path agrees (AND), so a
				// forged merge of a data value cannot gain call privileges.
				incoming[idx][m] = incoming[idx][m] && s[m];
			}
		}
	}
	function pop(s, n, idx) {
		if (s.length < n) { throw cspError(path + " instruction " + idx + ": stack underflow"); }
		return s.splice(s.length - n, n);
	}

	for (i = 0; i < program.length; i++) {
		stack = incoming[i] === undefined || incoming[i] === BLOCKED ? [] : clone(incoming[i]);
		ins = program[i]; op = ins[0]; arg = ins[1];
		switch (op) {
			case OP_LIT: case OP_DATA: case OP_VIEW: case OP_GETINDEX:
				stack.push(false);
				break;
			case OP_CTX:
				stack.push(true); // registry-derived
				break;
			case OP_GET:
				pop(stack, 1, i);
				stack.push(false); // a property read always yields plain data
				break;
			case OP_GETX:
				pop(stack, 2, i);
				stack.push(false);
				break;
			case OP_CALL:
				argc = arg;
				pop(stack, argc, i);
				var callee = pop(stack, 1, i)[0];
				if (!callee) {
					throw cspError(path + " instruction " + i + ": call target is not a registered helper");
				}
				stack.push(false);
				break;
			case OP_CALLM:
				argc = arg[1];
				pop(stack, argc, i);
				var receiver = pop(stack, 1, i)[0];
				if (!receiver) {
					throw cspError(path + " instruction " + i + ": method receiver is not a registered helper object");
				}
				stack.push(false);
				break;
			case OP_UNARY:
				pop(stack, 1, i); stack.push(false);
				break;
			case OP_BIN:
				pop(stack, 2, i); stack.push(false);
				break;
			case OP_JMP:
				mergeAt(arg, stack);
				incoming[i + 1] = BLOCKED; // fall-through is unreachable
				continue;
			case OP_JMPFC:
				pop(stack, 1, i); // test value always consumed
				mergeAt(arg, stack);
				break;
			case OP_JMPF: // && : jump keeps top, fall-through pops it
				target = clone(stack);
				pop(stack, 1, i);
				mergeAt(arg, target);
				break;
			case OP_JMPT: // || : jump keeps top, fall-through pops it
				target = clone(stack);
				pop(stack, 1, i);
				mergeAt(arg, target);
				break;
		}
		if (incoming[i + 1] !== BLOCKED) {
			mergeAt(i + 1, stack);
		}
	}
	// The program must leave exactly one (data) value on the stack.
	var finalStack = incoming[program.length];
	if (finalStack === undefined || finalStack === BLOCKED || finalStack.length !== 1) {
		throw cspError(path + ": malformed expression program (expected one result value)");
	}
}

//=====================================================================
// Tag tokenization (rebuilds the engine's tag regex from current delimiters,
// so custom delimiters keep working) and template tree construction
//=====================================================================

function buildTagRegex() {
	var delims = $views.settings.delimiters(),
		open0 = delims[0].charAt(0), open1 = delims[0].charAt(1),
		close0 = delims[1].charAt(0), close1 = delims[1].charAt(1),
		link = delims[2],
		inner = "(?:(\\w+(?=[\\/\\s\\" + close0 + "]))|(\\w+)?(:)|(>)|(\\*))\\s*((?:[^\\"
			+ close0 + "]|\\" + close0 + "(?!\\" + close1 + "))*?)",
		openChars = "\\" + open0 + "(\\" + link + ")?\\" + open1,
		closeChars = "\\" + close0 + "\\" + close1;
	// Groups: 1 bind, 2 tagName, 3 converter, 4 colon, 5 html, 6 codeTag,
	//         7 params, 8 slash, 9 bind2, 10 closeBlock
	return new RegExp("(?:" + openChars + inner + "(\\/)?|\\" + open0 + "(\\" + link + ")?\\" + open1
		+ "(?:(?:\\/(\\w+))\\s*|!--[\\s\\S]*?--))" + closeChars, "g");
}

// Classify a non-space character at the current scan position.
function tokenKindAt(src, i) {
	var ch = src.charAt(i);
	if (/[A-Za-z_$0-9]/.test(ch) || ch === '"' || ch === "'" || ch === "~" || ch === "#" || ch === "(") {
		return "val-start";
	}
	if (ch === ")" || ch === "]") {
		return "val-end";
	}
	return "op"; // ? : + - * / % < > ! = & | and friends
}

// Split a tag params string into raw source segments, mirroring JsRender's
// rPrm rules: positional args are separated by top-level whitespace, but
// whitespace adjacent to an operator does not split (so ternaries and spaced
// operators stay one expression). Commas are only legal inside call parens.
function segmentParams(params, tagLine) {
	var segments = [], i = 0, ch, depth = 0, q = null, start = 0, leftKind = null;
	function pushSegment(end) {
		var text = params.slice(start, end).trim();
		if (text) { segments.push(text); }
		start = end;
	}
	while (i < params.length) {
		ch = params.charAt(i);
		if (q) {
			if (ch === "\\") { i += 2; continue; }
			if (ch === q) { q = null; }
			i++; continue;
		}
		if (ch === '"' || ch === "'") { q = ch; leftKind = "val-start"; i++; continue; }
		if (ch === "(" || ch === "[") { depth++; leftKind = "val-start"; i++; continue; }
		if (ch === ")" || ch === "]") { depth--; leftKind = "val-end"; i++; continue; }
		if (ch === ",") {
			if (depth === 0) {
				throw cspError("top-level commas are not valid tag arguments; use whitespace between args in: " + params, tagLine);
			}
			leftKind = "op"; i++; continue;
		}
		if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") {
			if (depth === 0) {
				var j = i;
				while (j < params.length && /\s/.test(params.charAt(j))) { j++; }
				if (j < params.length) {
					var rightKind = tokenKindAt(params, j);
					if (leftKind === "val-end" || leftKind === "val-start") {
						if (rightKind === "val-start") { pushSegment(i); }
					}
				}
				i = j;
				continue;
			}
			i++; continue;
		}
		leftKind = tokenKindAt(params, i);
		i++;
	}
	pushSegment(params.length);
	return segments;
}

// Compile one params string into declarative param descriptors.
function compileParams(params, tagLine) {
	var result = { args: [], props: {}, ctx: {}, onError: null };
	if (!params || !params.trim()) { return result; }

	var segments = segmentParams(params, tagLine), s, seg, nameMatch, eqIdx, key, val, isCtx, descriptor;
	for (s = 0; s < segments.length; s++) {
		seg = segments[s];
		// Named parameter: segment starts with name=expr (or ~name=expr), where
		// '=' is a real assignment, not part of == / === (negative lookahead).
		nameMatch = /^(~?[A-Za-z_$][\w$]*)\s*=(?!=)/.exec(seg);
		if (nameMatch) {
			eqIdx = seg.indexOf("=", nameMatch[1].length - 1);
			key = seg.slice(0, eqIdx).trim();
			val = seg.slice(eqIdx + 1).trim();
			isCtx = key.charAt(0) === "~";
			if (isCtx) { key = key.slice(1); }
			if (!isName(key)) {
				throw cspError("invalid parameter name '" + key + "'", tagLine);
			}
			descriptor = { src: seg, program: compileProgram(val, tagLine) };
			if (isCtx) {
				result.ctx[key] = descriptor;
			} else if (key.toLowerCase() === "onerror") {
				result.onError = descriptor;
			} else {
				result.props[key] = descriptor;
			}
			continue;
		}
		result.args.push({ src: seg, program: compileProgram(seg, tagLine) });
	}
	return result;
}

function normalizeText(text) {
	// Mirror the engine: trim horizontal whitespace immediately before a line
	// break. Escaped braces are left untouched (the engine emits them verbatim).
	return text.replace(rNewLine, "\n");
}

// Parse markup into a node tree. A block tag carries an ordered `blocks`
// array (one entry per {{if}}/{{else}} branch), each with its own params.
function parseMarkup(markup, name) {
	var regex = buildTagRegex(),
		root = [],
		stack = [],
		loc = 0;

	function currentBranch() {
		var block = stack[stack.length - 1];
		return block.blocks[block.blocks.length - 1];
	}
	function currentNodes() {
		return stack.length ? currentBranch().nodes : root;
	}
	function pushText(end) {
		if (end > loc) {
			currentNodes().push({ t: N_TEXT, v: normalizeText(markup.slice(loc, end)) });
		}
	}

	markup.replace(regex, function(all, bind, tagName, converter, colon, html, codeTag, params, slash, bind2, closeBlock, index) {
		var here = lineCol(markup, index);
		pushText(index);
		loc = index + all.length;

		if (all.substr(2, 3) === "!--") { return; } // comment {{!-- ... --}}

		if (bind || bind2) {
			throw cspError("data-bound tags ({^{...}}) require dynamic code and are not supported in CSP templates: " + all, here.line, here.col);
		}
		if (codeTag) {
			throw cspError("code tags ({{* ... }}) require allowCode/eval and are not supported in CSP templates: " + all, here.line, here.col);
		}
		if (closeBlock) {
			if (!stack.length || stack[stack.length - 1].name !== closeBlock) {
				throw cspError("unmatched or missing {{/" + closeBlock + "}} in template '" + name + "'", here.line, here.col);
			}
			stack.pop();
			return;
		}
		if (tagName === "else") {
			if (!stack.length) {
				throw cspError("unexpected {{else}} in template '" + name + "'", here.line, here.col);
			}
			var openBlock = stack[stack.length - 1];
			openBlock.blocks.push({ p: compileParams(params || "", here.line), nodes: [] });
			return;
		}
		if (slash && !tagName && !colon && !html) {
			throw cspError("invalid self-closing tag: " + all, here.line, here.col);
		}

		var isGet = colon || html, expr, node, getParams, propName;
		if (isGet) {
			expr = (params || "").trim() || "#data";
			getParams = compileParams(expr, here.line);
			// {{:}}/{{>}} and converters take a value expression plus onError only.
			// Any other name=... here is an assignment, which CSP templates forbid.
			for (propName in getParams.props) {
				if (getParams.props.hasOwnProperty(propName)) {
					throw cspError("assignment is not supported in CSP templates: " + expr, here.line, here.col);
				}
			}
			for (propName in getParams.ctx) {
				if (getParams.ctx.hasOwnProperty(propName)) {
					throw cspError("contextual parameters are not supported on {{:}}/{{>}} tags: " + expr, here.line, here.col);
				}
			}
			if (!getParams.args.length) {
				throw cspError("missing value expression in: " + all, here.line, here.col);
			}
			if (html) {
				node = { t: N_HTML, e: getParams.args[0].program, oe: getParams.onError, loc: here.line };
			} else if (converter) {
				node = { t: N_CONV, c: converter, p: getParams, loc: here.line };
			} else {
				node = { t: N_GET, e: getParams.args[0].program, oe: getParams.onError, loc: here.line };
			}
			currentNodes().push(node);
			return;
		}

		// Named tag (if/for/include/custom). Self-closing or block.
		if (!slash) {
			node = {
				t: N_BLOCK,
				name: tagName,
				loc: here,
				blocks: [{ p: compileParams(params || "", here.line), nodes: [] }]
			};
			currentNodes().push(node);
			stack.push(node);
		} else {
			node = { t: N_TAG, name: tagName, loc: here.line, p: compileParams(params || "", here.line) };
			currentNodes().push(node);
		}
	});

	pushText(markup.length);
	if (stack.length) {
		var open = stack[stack.length - 1];
		throw cspError("unclosed {{" + open.name + "}} block in template '" + name + "'", open.loc.line, open.loc.col);
	}
	return root;
}

//=====================================================================
// Offline entry: markup -> versioned JSON artifact
//=====================================================================

function compile(markup, options) {
	options = options || {};
	var name = options.tmplName || options.name || "unnamed";
	if (typeof markup !== STRING) {
		throw cspError("compile() expects a markup string");
	}
	var artifact = {
		v: VERSION,
		name: name,
		markup: markup,
		nodes: parseMarkup(markup, name),
		templates: {}
	};
	if (options.templates) {
		for (var tname in options.templates) {
			if (options.templates.hasOwnProperty(tname)) {
				var subMarkup = options.templates[tname];
				artifact.templates[tname] = compile(
					typeof subMarkup === STRING ? subMarkup : subMarkup.markup,
					{ tmplName: name + "/" + tname });
			}
		}
	}
	return artifact;
}

//=====================================================================
// Load entry: validated artifact -> live template (no dynamic code gen)
//=====================================================================

function validateParams(p, path) {
	var k;
	if (!p || typeof p !== "object") { throw cspError(path + ": invalid params"); }
	if (!Array.isArray(p.args)) { throw cspError(path + ": args must be an array"); }
	p.args.forEach(function(a, i) {
		if (!a || typeof a.src !== STRING) { throw cspError(path + ".arg" + i + ": missing source"); }
		validateProgram(a.program, path + ".arg" + i);
	});
	if (p.props && typeof p.props === OBJECT) {
		for (k in p.props) {
			if (p.props.hasOwnProperty(k)) {
				if (!isName(k)) { throw cspError(path + ": invalid prop name " + k); }
				validateProgram(p.props[k].program, path + ".prop." + k);
			}
		}
	}
	if (p.ctx && typeof p.ctx === OBJECT) {
		for (k in p.ctx) {
			if (p.ctx.hasOwnProperty(k)) {
				if (!isName(k)) { throw cspError(path + ": invalid ctx name " + k); }
				validateProgram(p.ctx[k].program, path + ".ctx." + k);
			}
		}
	}
	if (p.onError) { validateProgram(p.onError.program, path + ".onError"); }
}

function validateNode(node, path) {
	var i;
	if (!node || typeof node !== "object") { throw cspError(path + ": invalid node"); }
	switch (node.t) {
		case N_TEXT:
			if (typeof node.v !== STRING) { throw cspError(path + ": text node must carry a string"); }
			break;
		case N_GET: case N_HTML:
			validateProgram(node.e, path + ".expression");
			if (node.oe) { validateProgram(node.oe.program, path + ".onError"); }
			break;
		case N_CONV:
			if (typeof node.c !== STRING || !node.c) { throw cspError(path + ": converter node needs a name"); }
			validateParams(node.p, path + ".params");
			break;
		case N_TAG:
			if (!isName(node.name)) { throw cspError(path + ": invalid tag name"); }
			validateParams(node.p, path + ".params");
			break;
		case N_BLOCK:
			if (!isName(node.name)) { throw cspError(path + ": invalid block name"); }
			if (!Array.isArray(node.blocks) || !node.blocks.length) { throw cspError(path + ": block needs branches"); }
			for (i = 0; i < node.blocks.length; i++) {
				var branch = node.blocks[i];
				validateParams(branch.p, path + ".branch" + i + ".params");
				if (!Array.isArray(branch.nodes)) { throw cspError(path + ".branch" + i + ": nodes missing"); }
				branch.nodes.forEach(function(n, k) { validateNode(n, path + ".branch" + i + ".node" + k); });
			}
			break;
		default:
			throw cspError(path + ": unknown node type '" + node.t + "'");
	}
}

function validateArtifact(artifact) {
	if (!artifact || typeof artifact !== "object") { throw cspError("artifact must be an object"); }
	if (artifact.v !== VERSION) {
		throw cspError("unsupported artifact version " + artifact.v + " (expected " + VERSION + ")");
	}
	if (!Array.isArray(artifact.nodes)) { throw cspError("artifact.nodes must be an array"); }
	artifact.nodes.forEach(function(n, i) { validateNode(n, "node" + i); });
	if (artifact.templates && typeof artifact.templates === "object") {
		for (var name in artifact.templates) {
			if (artifact.templates.hasOwnProperty(name)) {
				if (!isName(name)) { throw cspError("invalid named template key '" + name + "'"); }
				validateArtifact(artifact.templates[name]);
			}
		}
	}
}

// Evaluate a compiled params descriptor into the tagCtx shape used by renderTag.
function evalParams(p, data, view) {
	var tagCtx = {
		params: { args: [], props: {}, ctx: {} },
		args: [],
		props: {},
		ctx: undefined
	}, k, desc, ctxObj;
	p.args.forEach(function(arg) {
		tagCtx.params.args.push(arg.src);
		tagCtx.args.push(runProgram(arg.program, data, view));
	});
	for (k in p.props) {
		if (p.props.hasOwnProperty(k)) {
			desc = p.props[k];
			tagCtx.params.props[k] = desc.src.replace(/^[^=]+=/, "");
			// JsRender compiles this=... to undefined deliberately.
			tagCtx.props[k] = k === "this" ? undefined : runProgram(desc.program, data, view);
		}
	}
	for (k in p.ctx) {
		if (p.ctx.hasOwnProperty(k)) {
			desc = p.ctx[k];
			tagCtx.params.ctx[k] = desc.src.replace(/^~?[^=]+=/, "");
			ctxObj = ctxObj || {};
			ctxObj[k] = $sub._cp(runProgram(desc.program, data, view), k, view);
		}
	}
	tagCtx.ctx = ctxObj;
	return tagCtx;
}

// Shared, static render function stored as tmpl.fn. Defined once (never
// generated per template); it reads its node tree from `this` (the template).
function cspTmplFn(data, view) {
	return renderNodes(this._cspNodes, data, view, this);
}

function renderNodes(nodes, data, view, tmpl) {
	var i, node, ret = "", v;
	for (i = 0; i < nodes.length; i++) {
		node = nodes[i];
		switch (node.t) {
			case N_TEXT:
				ret += node.v;
				break;
			case N_GET:
				ret += withOnError(node.oe, view, function() {
					var v = runProgram(node.e, data, view);
					return v != null ? v : "";
				});
				break;
			case N_HTML:
				ret += withOnError(node.oe, view, function() {
					return $views.converters.html(runProgram(node.e, data, view));
				});
				break;
			case N_CONV:
				ret += withOnError(node.p.onError, view, function() {
					return renderConverter(node, data, view);
				});
				break;
			case N_TAG:
				ret += renderTagNode(node, data, view, tmpl, false);
				break;
			case N_BLOCK:
				ret += renderTagNode(node, data, view, tmpl, true);
				break;
		}
	}
	return ret;
}

function renderConverter(node, data, view) {
	var p = node.p, args = [], i;
	for (i = 0; i < p.args.length; i++) {
		args.push(runProgram(p.args[i].program, data, view));
	}
	if (!args.length) { args.push(data); }
	return $sub._cnvt(node.c, view, { props: {}, args: args });
}

function withOnError(onErrorDesc, view, fn) {
	if (!onErrorDesc) { return fn(); }
	try {
		return fn();
	} catch (e) {
		return $sub._err(e, view, runProgram(onErrorDesc.program, view.data, view));
	}
}

function renderTagNode(node, data, view, tmpl, isBlock) {
	// The engine applies the opening tag's onError to the whole tag/elses call.
	var onErrorDesc = isBlock ? node.blocks[0].p.onError : node.p.onError;
	return withOnError(onErrorDesc, view, function() {
		var tagCtxs = [], paramsList, branch, tagCtx, k;
		if (isBlock) {
			paramsList = node.blocks.map(function(br) { return br.p; });
		} else {
			paramsList = [node.p]; // self-closed tag: a single tagCtx
		}
		for (k = 0; k < paramsList.length; k++) {
			branch = paramsList[k];
			tagCtx = evalParams(branch, data, view);
			tagCtx.view = view;
			tagCtx.content = false;
			tagCtx.tmpl = isBlock ? node._base + k : false; // engine resolves tmpl.tmpls[tmpl - 1]
			tagCtxs.push(tagCtx);
		}
		return $sub._tag(node.name, view, tmpl, tagCtxs);
	});
}

// Top-level render entry attached to each CSP template object.
function cspRender(data, context, noIteration) {
	if (context === true) { noIteration = true; context = undefined; }
	if (typeof context !== "object" || context === null) { context = {}; }
	// Mirror the engine: template-scoped helpers are merged into the context
	// (template helpers take precedence), then inherited by every child view.
	if (this.helpers) {
		context = $sub.extend($sub.extend({}, context), this.helpers);
	}
	context.root = data;
	var View = $sub.View, i, result = "";
	if (Array.isArray(data) && !noIteration) {
		var arrayView = new View(context, "array", undefined, data, this);
		for (i = 0; i < data.length; i++) {
			var itemView = new View(context, "item", arrayView, data[i], this, i);
			result += this.fn(data[i], itemView, $sub);
		}
	} else {
		var view = new View(context, "data", undefined, data, this);
		result = this.fn(data, view, $sub);
	}
	return result;
}

function buildTemplate(version, name, markup, nodes, namedTemplates, options) {
	var tmpl = {
		_is: "template",
		_csp: true,
		tmpls: [],
		links: {},
		bnds: [],
		useViews: true,
		markup: markup,
		tmplName: name,
		render: cspRender,
		fn: cspTmplFn,
		_cspNodes: nodes,
		templates: {},
		// Template-scoped helpers are merged into the render context by cspRender
		// (the same mechanism the engine uses), while tags/converters are stores.
		helpers: options.helpers
	};

	// Content templates: one per branch of every block at this template level,
	// in document order. Nested blocks get their own indices inside the child.
	var branchEntries = [];
	(function indexBlocks(list) {
		list.forEach(function(n) {
			if (n.t === N_BLOCK) {
				n._base = branchEntries.length + 1;
				n.blocks.forEach(function(br) { branchEntries.push(br); });
			}
		});
	})(nodes);

	tmpl.tmpls = branchEntries.map(function(br) {
		return buildTemplate(version, name + "/block", markup, br.nodes, namedTemplates, options);
	});

	for (var tname in namedTemplates) {
		if (namedTemplates.hasOwnProperty(tname)) {
			var sub = namedTemplates[tname];
			tmpl.templates[tname] = buildTemplate(sub.v, sub.name, sub.markup, sub.nodes, sub.templates, options);
		}
	}
	return tmpl;
}

// Compile template-scoped resources through the engine's own stores (plain
// function declarations - no eval/Function) and attach them to the root CSP
// template. Nested content views resolve them by walking their parent views.
function attachScopedResources(tmpl, options) {
	if (options.tags) { $views.tags(options.tags, tmpl); }
	if (options.helpers) { $views.helpers(options.helpers, tmpl); }
	if (options.converters) { $views.converters(options.converters, tmpl); }
}

function loadTemplate(artifact, options) {
	if (typeof artifact === STRING) {
		try {
			artifact = JSON.parse(artifact);
		} catch (e) {
			throw cspError("artifact is not valid JSON: " + e.message);
		}
	}
	validateArtifact(artifact); // always validate the deserialized structure
	options = options || {};
	var rootTmpl = buildTemplate(artifact.v, artifact.name, artifact.markup, artifact.nodes,
		artifact.templates || {}, options);
	attachScopedResources(rootTmpl, options);
	return rootTmpl;
}

return {
	version: VERSION,
	compile: compile,
	loadTemplate: loadTemplate,
	// Exposed for tests / advanced callers
	compileProgram: compileProgram,
	runProgram: runProgram,
	validateArtifact: validateArtifact,
	OP: {
		LIT: OP_LIT, DATA: OP_DATA, VIEW: OP_VIEW, CTX: OP_CTX, GET: OP_GET, GETX: OP_GETX,
		CALL: OP_CALL, CALLM: OP_CALLM, UNARY: OP_UNARY, BIN: OP_BIN, JMP: OP_JMP,
		JMPF: OP_JMPF, JMPT: OP_JMPT, GETINDEX: OP_GETINDEX, JMPFC: OP_JMPFC
	}
};
/*CSP_BODY_END*/
}));
