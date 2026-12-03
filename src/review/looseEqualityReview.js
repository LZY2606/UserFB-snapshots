/**
 * Static review entry for generated PHP 8 decision functions.
 *
 * The generator occasionally emits loose equality / inequality operators
 * (`==`, `!=` and `<>` which php-parser normalises to `!=`) where implicit
 * type coercion can change the result. This module reviews a single PHP source
 * file with php-parser (positions enabled, PHP 8 grammar) and reports every
 * loose comparison that flows into a boolean expression returned by the
 * configured function.
 *
 * Type information is deliberately conservative: a guard only narrows a
 * parameter when the `is_int` / `is_string` call can be statically bound to
 * the PHP built-in of the same name. A fully qualified `\is_int($x)` call is
 * always bound; an unqualified `is_int($x)` call is bound only when the
 * target function lives in the global scope (inside a named namespace the
 * unqualified name could be shadowed by a namespaced function); namespaced
 * (`Acme\is_int`), method (`$o->is_int`), static (`Foo::is_int`) and dynamic
 * (`$fn($x)`) calls are treated as unconfirmed and produce `unknown` reports.
 *
 * A configuration may accept (downgrade) a loose comparison only when strict
 * and loose equality are provably equivalent over the whole inferred type
 * set. Today the only proven case is two determined integers (integer
 * literals count as integers). Two general strings are never downgraded just
 * because their types match: two strings can still be compared numerically
 * when both look like numbers.
 *
 * The analysis is flow/path aware for simple functions: guard clauses with
 * early returns, `if`/`else` branches, ternary (conditional) expressions and
 * `&&` / `||` short-circuiting all carry their own constraints. Facts that
 * only hold on one branch are never inherited by another branch. Comparisons
 * inside a closure / arrow function / nested function are reported as
 * `unknown` because the binding of the configured protected parameters cannot
 * be confirmed across that scope boundary.
 *
 * The parser is never executed: only `PHP.parseCode` with the position option
 * is used. Parse errors are left to propagate exactly as the php-parser
 * library throws them. Every call builds a fresh parser and a fresh analysis
 * environment, so type facts from one file never leak into another.
 *
 * @module review/looseEqualityReview
 */
"use strict";

const PHP = require("../index");

/**
 * Loose equality / inequality operator types as produced by php-parser.
 * Note that the PHP `<>` operator is tokenised and normalised to `!=`.
 */
const LOOSE_OPERATORS = new Set(["==", "!="]);

const BUILTIN_TYPE_GUARDS = new Set(["is_int", "is_string"]);

const INTEGER_LITERAL = /^[+-]?(?:0[xX][0-9a-fA-F_]+|0[bB][01_]+|0[0-7_]+|[0-9][0-9_]*)$/;

/**
 * Normalise and validate the review configuration.
 *
 * @param {Object} config
 * @param {string} config.functionName Name of the decision function to review.
 * @param {number[]} [config.protectedParameters] 1-based protected parameter positions.
 * @param {boolean} [config.allowDowngrade=false] Allow accepting a loose
 *   comparison when strict/loose equality is proven equivalent.
 * @param {string} [config.filename="generated.php"] Filename handed to the parser.
 * @param {number} [config.phpVersion=800] PHP parser version (800 = PHP 8.0).
 * @returns {Object} Normalised configuration.
 */
function normalizeConfig(config) {
  if (!config || typeof config !== "object") {
    throw new TypeError("looseEqualityReview: a configuration object is required");
  }
  const functionName = config.functionName;
  if (typeof functionName !== "string" || functionName.trim() === "") {
    throw new Error("looseEqualityReview: config.functionName must be a non-empty string");
  }
  const rawPositions = Array.isArray(config.protectedParameters)
    ? config.protectedParameters
    : [];
  const positions = [];
  const seen = new Set();
  for (const raw of rawPositions) {
    const position = Number(raw);
    if (!Number.isInteger(position) || position < 1) {
      throw new Error(
        "looseEqualityReview: protectedParameters must be 1-based positive integers, got " +
          String(raw),
      );
    }
    if (!seen.has(position)) {
      seen.add(position);
      positions.push(position);
    }
  }
  return {
    functionName: functionName.trim(),
    protectedParameters: positions,
    allowDowngrade: config.allowDowngrade === true,
    filename:
      typeof config.filename === "string" && config.filename.length > 0
        ? config.filename
        : "generated.php",
    phpVersion: Number.isInteger(config.phpVersion) ? config.phpVersion : 800,
  };
}

/**
 * Convert a php-parser node location into a stable diagnostic range. When the
 * AST node carries no position (e.g. parsed without `withPositions`), the
 * position is preserved as explicit `null` rather than guessed.
 *
 * @param {Object|null|undefined} node AST node.
 * @returns {{location: {start: {line: number|null, column: number|null}, end: {line: number|null, column: number|null}}, range: number[]|null}}
 */
function rangeOf(node) {
  const loc = node && node.loc;
  if (!loc || !loc.start || !loc.end) {
    return {
      location: {
        start: { line: null, column: null },
        end: { line: null, column: null },
      },
      range: null,
    };
  }
  const location = {
    start: {
      line: loc.start.line === undefined ? null : loc.start.line,
      column: loc.start.column === undefined ? null : loc.start.column,
    },
    end: {
      line: loc.end.line === undefined ? null : loc.end.line,
      column: loc.end.column === undefined ? null : loc.end.column,
    },
  };
  return {
    location,
    range: [location.start.line, location.start.column, location.end.line, location.end.column],
  };
}

function cloneEnv(env) {
  return { types: { ...env.types }, blocked: { ...env.blocked } };
}

/**
 * Merge constraint deltas into a path environment. A contradictory type fact
 * for the same variable on one path is discarded and flagged as blocked.
 */
function extendEnv(base, delta) {
  const next = cloneEnv(base);
  if (delta) {
    for (const [name, type] of Object.entries(delta.types || {})) {
      if (next.types[name] && next.types[name] !== type) {
        delete next.types[name];
        next.blocked[name] = {
          reason: "conflicting-type-facts",
          callName: null,
          loc: null,
        };
      } else {
        next.types[name] = type;
      }
    }
    for (const [name, blocker] of Object.entries(delta.blocked || {})) {
      next.blocked[name] = blocker;
    }
  }
  return next;
}

/**
 * Join two environments that meet after a branch which may fall through.
 * Only type facts identical on every merged path survive — a fact true on
 * one side only must not be inherited by the merged code.
 */
function joinEnvs(a, b) {
  const joined = { types: {}, blocked: {} };
  const names = new Set([...Object.keys(a.types || {}), ...Object.keys(b.types || {})]);
  for (const name of names) {
    if (a.types[name] && b.types[name] && a.types[name] === b.types[name]) {
      joined.types[name] = a.types[name];
    }
  }
  for (const name of Object.keys(a.blocked || {})) {
    if (b.blocked && b.blocked[name]) {
      joined.blocked[name] = a.blocked[name];
    }
  }
  return joined;
}

function isSimpleVariable(node) {
  return !!node && node.kind === "variable" && typeof node.name === "string" && !node.curly;
}

/**
 * Decide whether a call node is statically bound to a global PHP built-in
 * type guard.
 *
 * @param {Object} call php-parser call node.
 * @param {string|null} scopeNamespace Name of the named namespace containing
 *   the target function, or `null` for the global scope.
 * @returns {{bound: boolean, builtin: 'is_int'|'is_string'|null, reason: string, callName: string|null}}
 */
function resolveGuardCall(call, scopeNamespace) {
  const what = call && call.what;
  if (!what || what.kind !== "name" || typeof what.name !== "string") {
    return { bound: false, builtin: null, reason: "call-not-a-name", callName: null };
  }
  const callName = what.name;
  const resolution = what.resolution;
  const shortName = callName.replace(/^\\+/, "").split("\\").pop();
  const isGuardName = BUILTIN_TYPE_GUARDS.has(shortName);

  if (resolution === "fqn") {
    // `\is_int` / `\is_string` always denotes the global built-in.
    if (isGuardName && !callName.replace(/^\\+/, "").includes("\\")) {
      return { bound: true, builtin: shortName, reason: "fully-qualified-builtin", callName };
    }
    return { bound: false, builtin: null, reason: "fully-qualified-other", callName };
  }
  if (resolution === "uqn") {
    if (isGuardName && !scopeNamespace) {
      return { bound: true, builtin: shortName, reason: "global-unqualified-builtin", callName };
    }
    if (isGuardName) {
      // Inside a named namespace the unqualified name may resolve to a
      // namespaced override; one file cannot prove the built-in binding.
      return { bound: false, builtin: null, reason: "unqualified-inside-namespace", callName };
    }
    return { bound: false, builtin: null, reason: "unqualified-other", callName };
  }
  // `qn` (e.g. `Acme\is_int`) is a namespaced name and never the global
  // built-in, even when its last segment is `is_int`.
  if (isGuardName) {
    return { bound: false, builtin: null, reason: "namespaced-name-shadowing-builtin", callName };
  }
  return { bound: false, builtin: null, reason: "namespaced-other", callName };
}

function guardArgumentVariable(call) {
  const args = call && Array.isArray(call.arguments) ? call.arguments : [];
  const first = args[0];
  if (isSimpleVariable(first)) {
    return first;
  }
  return null;
}

/**
 * Polarity-aware extraction of *positive* type facts guaranteed when a
 * condition evaluates to `polarity` (`true` = truthy, `false` = falsy).
 * The rules are deliberately conservative for unions: `A || B` being truthy
 * does not prove either side, and `A && B` being falsy does not prove which
 * side failed.
 */
function extractTypeFacts(node, polarity, scopeNamespace) {
  const facts = { types: {} };
  const visit = (current, pol) => {
    if (!current || typeof current !== "object") return;
    if (Array.isArray(current)) {
      current.forEach((item) => visit(item, pol));
      return;
    }
    if (current.kind === "unary" && current.type === "!") {
      // php-parser stores the unary operand in `what` (see ast/unary.js).
      visit(current.what || current.expr, !pol);
      return;
    }
    if (current.kind === "bin") {
      if (current.type === "&&" && pol === true) {
        visit(current.left, true);
        visit(current.right, true);
        return;
      }
      if (current.type === "||" && pol === false) {
        visit(current.left, false);
        visit(current.right, false);
        return;
      }
      // Comparisons and other binary operators never produce guard facts.
      return;
    }
    if (current.kind === "call") {
      const binding = resolveGuardCall(current, scopeNamespace);
      const arg = guardArgumentVariable(current);
      if (binding.bound && pol === true && arg) {
        facts.types[arg.name] = binding.builtin === "is_int" ? "int" : "string";
      }
      return;
    }
    // Do not descend into conditional expressions / scope boundaries while
    // extracting path facts: their branches are separate paths.
    if (
      current.kind === "retif" ||
      current.kind === "closure" ||
      current.kind === "arrowfunc" ||
      current.kind === "function"
    ) {
      return;
    }
    for (const key of Object.keys(current)) {
      if (key === "loc") continue;
      const value = current[key];
      if (Array.isArray(value)) {
        value.forEach((item) => item && typeof item === "object" && visit(item, pol));
      } else if (value && typeof value === "object") {
        visit(value, pol);
      }
    }
  };
  visit(node, polarity);
  return facts;
}

/**
 * Scan a condition subtree for guard-shaped calls that cannot be bound to the
 * built-ins. These are recorded as blocking uncertainty for the variables
 * they mention, regardless of short-circuit polarity (the condition may be
 * evaluated on any of its paths).
 */
function scanUnconfirmedGuards(node, scopeNamespace) {
  const blocked = {};
  const uncertainties = [];
  const visit = (current) => {
    if (!current || typeof current !== "object") return;
    if (Array.isArray(current)) {
      current.forEach(visit);
      return;
    }
    if (current.kind === "call") {
      const what = current.what;
      const arg = guardArgumentVariable(current);
      let shape = null;
      let callName = null;
      if (what && what.kind === "name" && typeof what.name === "string") {
        const short = what.name.replace(/^\\+/, "").split("\\").pop();
        if (BUILTIN_TYPE_GUARDS.has(short)) {
          const binding = resolveGuardCall(current, scopeNamespace);
          if (!binding.bound) {
            shape = binding.reason;
            callName = what.name;
          }
        }
      } else if (what && what.kind === "variable") {
        // Dynamic call such as `$guard($x)` or `$fn['is_int']($x)`.
        shape = "dynamic-call-may-be-type-guard";
        callName = typeof what.name === "string" ? "$" + what.name : "<dynamic>";
      } else if (
        what &&
        (what.kind === "propertylookup" || what.kind === "staticlookup")
      ) {
        const prop = what.property;
        const propName = prop && (prop.name || (typeof prop === "string" ? prop : null));
        if (typeof propName === "string" && BUILTIN_TYPE_GUARDS.has(propName)) {
          shape = "method-or-static-call-may-be-type-guard";
          callName = propName;
        }
      }
      if (shape && arg) {
        const blocker = { reason: shape, callName, loc: rangeOf(current).location };
        blocked[arg.name] = blocker;
        uncertainties.push({
          variable: arg.name,
          reason: shape,
          callName,
          location: blocker.loc,
        });
      }
      // Continue scanning arguments / what for nested calls.
    }
    if (current.kind === "closure" || current.kind === "arrowfunc" || current.kind === "function") {
      return;
    }
    for (const key of Object.keys(current)) {
      if (key === "loc") continue;
      const value = current[key];
      if (Array.isArray(value)) value.forEach(visit);
      else if (value && typeof value === "object") visit(value);
    }
  };
  visit(node);
  return { blocked, uncertainties };
}

/**
 * Full context delta for a condition at a given polarity: sound positive
 * type facts plus any unconfirmed guard bindings visible in the condition.
 */
function analyzeCondition(node, polarity, scopeNamespace) {
  const facts = extractTypeFacts(node, polarity, scopeNamespace);
  const unconfirmed = scanUnconfirmedGuards(node, scopeNamespace);
  return {
    types: facts.types,
    blocked: unconfirmed.blocked,
    uncertainties: unconfirmed.uncertainties,
  };
}

function isIntegerLiteral(raw) {
  // Number nodes keep the source text in `value` (e.g. "42", "0x1F",
  // "1_000"); the regex accepts decimal / hex / binary / octal forms and
  // digit separators, while "1.5" and "1e3" stay non-integer literals.
  return typeof raw === "string" && INTEGER_LITERAL.test(raw);
}

/**
 * Collect protected parameter positions referenced anywhere inside an
 * expression subtree.
 */
function collectProtectedPositions(node, nameToPosition) {
  const positions = [];
  const seen = new Set();
  const visit = (current) => {
    if (!current || typeof current !== "object") return;
    if (Array.isArray(current)) {
      current.forEach(visit);
      return;
    }
    if (current.kind === "variable" && typeof current.name === "string") {
      const position = nameToPosition.get(current.name);
      if (position && !seen.has(position)) {
        seen.add(position);
        positions.push(position);
      }
    }
    for (const key of Object.keys(current)) {
      if (key === "loc") continue;
      const value = current[key];
      if (Array.isArray(value)) value.forEach(visit);
      else if (value && typeof value === "object") visit(value);
    }
  };
  visit(node);
  return positions.sort((a, b) => a - b);
}

function describeOperand(node, env, paramIndex) {
  const info = {
    nodeKind: node && node.kind ? node.kind : null,
    name: null,
    source: "expression",
    type: "unknown",
    protectedPosition: null,
    positions: [],
    blocked: null,
  };
  if (!node || typeof node !== "object") return info;

  if (isSimpleVariable(node)) {
    info.name = node.name;
    const position = paramIndex.nameToPosition.get(node.name) || null;
    info.protectedPosition = position;
    if (position) {
      info.source = "protected-parameter";
      info.positions = [position];
    } else if (paramIndex.allParameterNames.has(node.name)) {
      info.source = "parameter";
    } else {
      info.source = "variable";
    }
    info.type = env.types[node.name] || "unknown";
    if (env.blocked[node.name]) {
      info.blocked = env.blocked[node.name];
    }
    return info;
  }
  if (node.kind === "number") {
    info.name = node.value;
    info.source = "literal";
    info.type = isIntegerLiteral(node.value) ? "int" : "float";
    return info;
  }
  if (node.kind === "string") {
    info.name = node.value;
    info.source = "literal";
    info.type = "string";
    return info;
  }
  if (node.kind === "boolean") {
    info.name = String(node.value);
    info.source = "literal";
    info.type = "bool";
    return info;
  }
  info.positions = collectProtectedPositions(node, paramIndex.nameToPosition);
  if (info.positions.length > 0) {
    info.source = "expression-with-protected-reference";
  }
  return info;
}

/**
 * Apply the equivalence proof rule.
 *
 * @returns {{verdict: string, equivalence: string, reason: string, uncertainties: Array}}
 */
function assessEquivalence(left, right) {
  const uncertainties = [];
  for (const operand of [left, right]) {
    if (operand.blocked) {
      uncertainties.push({
        variable: operand.name,
        position: operand.protectedPosition,
        ...operand.blocked,
      });
    }
  }
  if (uncertainties.length > 0) {
    return {
      verdict: "unknown",
      equivalence: "unknown",
      reason: "guard-binding-unconfirmed",
      uncertainties,
    };
  }

  if (left.type === "int" && right.type === "int") {
    return {
      verdict: "safe-equivalent",
      equivalence: "proven",
      reason: "both-operands-determined-integer",
      uncertainties: [],
    };
  }

  const knownTypes = new Set(["int", "string", "float", "bool", "null"]);
  if (knownTypes.has(left.type) && knownTypes.has(right.type)) {
    if (left.type === "string" && right.type === "string") {
      // General strings may be numeric strings: "01" == "1" is true while
      // "01" === "1" is false. Same declared type is not enough.
      return {
        verdict: "not-equivalent",
        equivalence: "not-proven",
        reason: "general-string-may-compare-numerically",
        uncertainties: [],
      };
    }
    if (
      (left.type === "string" && right.type === "int") ||
      (left.type === "int" && right.type === "string")
    ) {
      return {
        verdict: "not-equivalent",
        equivalence: "not-proven",
        reason: "string-integer-numeric-coercion",
        uncertainties: [],
      };
    }
    if (left.type === "float" || right.type === "float") {
      return {
        verdict: "not-equivalent",
        equivalence: "not-proven",
        reason: "float-or-mixed-numeric-comparison",
        uncertainties: [],
      };
    }
    return {
      verdict: "not-equivalent",
      equivalence: "not-proven",
      reason: "known-but-not-both-integer-types",
      uncertainties: [],
    };
  }

  return {
    verdict: "unknown",
    equivalence: "unknown",
    reason: "type-not-statically-determined",
    uncertainties: [],
  };
}

function operatorCode(operator) {
  return operator === "!=" ? "LOOSE_INEQUALITY" : "LOOSE_EQUALITY";
}

function humanMessage(diag) {
  const loc = diag.range
    ? ` at line ${diag.range[0]}, column ${diag.range[1]}`
    : " at unknown position";
  const params =
    diag.parameters.length > 0
      ? " protected parameter #" + diag.parameters.join(", #")
      : " no configured protected parameter";
  const base = `Loose ${diag.operator === "==" ? "equality (==)" : "inequality (!=)"}${loc} compares${params}`;
  switch (diag.verdict) {
    case "safe-equivalent":
      return (
        base +
        `; inferred types ${diag.inferredTypes.left}/${diag.inferredTypes.right}; strict and loose comparison are provably equivalent over the whole inferred type set` +
        (diag.downgraded ? "; accepted as downgraded by configuration" : "; configuration does not allow downgrade")
      );
    case "not-equivalent":
      return (
        base +
        `; inferred types ${diag.inferredTypes.left}/${diag.inferredTypes.right}; strict and loose equality are not provably equivalent (${diag.reasonText})`
      );
    default:
      return (
        base +
        `; comparison semantics cannot be confirmed statically (${diag.reasonText}); reported as unknown`
      );
  }
}

const REASON_TEXT = {
  "both-operands-determined-integer": "both operands are definitively integers",
  "general-string-may-compare-numerically":
    "general strings may be compared as numbers when both are numeric strings",
  "string-integer-numeric-coercion": "string/integer comparison triggers numeric coercion",
  "float-or-mixed-numeric-comparison": "float or mixed numeric comparison semantics",
  "known-but-not-both-integer-types": "inferred types are not both integers",
  "type-not-statically-determined": "operand type is not established by a bound guard",
  "guard-binding-unconfirmed": "a type guard name cannot be statically bound to the PHP built-in",
  "closure-scope-unconfirmed": "the comparison is inside a closure/arrow/nested-function scope",
  "conflicting-type-facts": "contradictory type facts on the analysis path",
  "guard-name-not-bound-to-builtin": "guard call is not bound to is_int/is_string",
  "namespaced-name-shadowing-builtin": "namespaced name may shadow the global built-in",
  "unqualified-inside-namespace": "unqualified guard inside a named namespace may be shadowed",
  "dynamic-call-may-be-type-guard": "dynamic call may invoke a type guard",
  "method-or-static-call-may-be-type-guard": "method/static call may be a type guard",
};

/**
 * Find the configured function declaration and the namespace scope that
 * contains it. Document order wins when several functions share the name.
 */
function findTargetFunction(program, targetName) {
  let result = null;
  // The Namespace node stores its name as a plain string (e.g. "Acme\\Widgets");
  // bracket-style `namespace { ... }` uses the [""] marker.
  const namespaceNameOf = (nameValue) => {
    if (typeof nameValue === "string") return nameValue === "" ? null : nameValue;
    if (Array.isArray(nameValue)) {
      return nameValue.length === 0 || nameValue[0] === "" ? null : String(nameValue[0]);
    }
    if (nameValue && typeof nameValue.name === "string") return nameValue.name;
    return null;
  };
  const visitStatements = (statements, namespaceName) => {
    for (const stmt of statements || []) {
      if (!stmt || typeof stmt !== "object") continue;
      if (stmt.kind === "namespace") {
        const childNamespace = stmt.withBrackets
          ? null
          : namespaceNameOf(stmt.name) || namespaceName;
        if (visitStatements(stmt.children, childNamespace)) return true;
        continue;
      }
      if (stmt.kind === "function" && stmt.name && stmt.name.name === targetName) {
        result = { node: stmt, namespace: namespaceName || null };
        return true;
      }
      // Classes / other declaration containers are outside the "simple
      // function" scope of this entry.
    }
    return false;
  };
  visitStatements(program && program.children, null);
  return result;
}

function terminatesBody(node) {
  if (!node) return false;
  if (Array.isArray(node)) {
    return node.length > 0 && terminatesBody(node[node.length - 1]);
  }
  if (node.kind === "return" || node.kind === "throw" || node.kind === "exit") {
    return true;
  }
  if (node.kind === "block") {
    return terminatesBody(node.children);
  }
  if (node.kind === "if") {
    return (
      !!node.body &&
      terminatesBody(node.body) &&
      !!node.alternate &&
      terminatesBody(node.alternate)
    );
  }
  return false;
}

function walkNodes(root, visit) {
  if (!root || typeof root !== "object") return;
  if (Array.isArray(root)) {
    root.forEach((item) => walkNodes(item, visit));
    return;
  }
  visit(root);
  for (const key of Object.keys(root)) {
    if (key === "loc") continue;
    const value = root[key];
    if (Array.isArray(value)) value.forEach((item) => walkNodes(item, visit));
    else if (value && typeof value === "object") walkNodes(value, visit);
  }
}

/**
 * Analyse a parsed php-parser tree against a normalised configuration.
 * Exposed for callers that already hold an AST (e.g. to exercise the
 * no-position preservation path); the public entry always parses with
 * positions enabled.
 *
 * @param {Object} tree php-parser Program node.
 * @param {Object} config Raw or normalised configuration.
 * @returns {Object} Review result with diagnostics and aggregate status.
 */
function analyzeTree(tree, config) {
  const cfg = normalizeConfig(config);
  const diagnostics = [];
  let sequence = 0;

  const result = {
    ok: true,
    filename: cfg.filename,
    functionName: cfg.functionName,
    functionFound: false,
    namespace: null,
    allowDowngrade: cfg.allowDowngrade,
    protectedParameters: cfg.protectedParameters.slice(),
    protectedParameterNames: {},
    status: "clean",
    counts: {
      comparisons: 0,
      returnedFlow: 0,
      closureScoped: 0,
      downgraded: 0,
      violations: 0,
      unknown: 0,
    },
    diagnostics,
    parseErrors: (tree && Array.isArray(tree.errors) && tree.errors) || [],
  };

  const target = findTargetFunction(tree, cfg.functionName);
  if (!target) {
    result.status = "not-found";
    return result;
  }
  result.functionFound = true;
  result.namespace = target.namespace;

  const fn = target.node;
  const parameterNames = (fn.arguments || [])
    .map((parameter) => parameter && parameter.name && parameter.name.name)
    .filter((name) => typeof name === "string");

  const nameToPosition = new Map();
  const allParameterNames = new Set(parameterNames);
  for (const position of cfg.protectedParameters) {
    const name = parameterNames[position - 1];
    if (typeof name !== "string") {
      throw new Error(
        "looseEqualityReview: protected parameter #" +
          position +
          " does not exist on function " +
          cfg.functionName +
          " (arity " +
          parameterNames.length +
          ")",
      );
    }
    nameToPosition.set(name, position);
    result.protectedParameterNames[position] = name;
  }
  const paramIndex = { nameToPosition, allParameterNames };
  const scopeNamespace = target.namespace;

  const addDiagnostic = (diagnostic) => {
    sequence += 1;
    diagnostic.id = "LC-" + String(sequence).padStart(3, "0");
    diagnostics.push(diagnostic);
    result.counts.comparisons += 1;
    if (diagnostic.scope === "closure") result.counts.closureScoped += 1;
    else result.counts.returnedFlow += 1;
    if (diagnostic.downgraded) result.counts.downgraded += 1;
    if (diagnostic.gate === "violation") result.counts.violations += 1;
    if (diagnostic.gate === "unknown") result.counts.unknown += 1;
  };

  const buildDiagnostic = (bin, env, scope) => {
    const left = describeOperand(bin.left, env, paramIndex);
    const right = describeOperand(bin.right, env, paramIndex);
    const assessment = assessEquivalence(left, right);
    const params = [...new Set([...left.positions, ...right.positions])].sort(
      (a, b) => a - b,
    );
    const primary = params.length > 0 ? params[0] : null;
    const { location, range } = rangeOf(bin);

    let verdict = assessment.verdict;
    let reason = assessment.reason;
    let reasonText = REASON_TEXT[reason] || reason;
    let severity;
    let gate;
    let code;
    let downgraded = false;
    let scopeTag = scope || "return";

    if (scope === "closure") {
      verdict = "unknown";
      reason = "closure-scope-unconfirmed";
      reasonText = REASON_TEXT[reason];
      severity = "unknown";
      gate = "unknown";
      code = "CLOSURE_SCOPE_UNKNOWN";
    } else if (verdict === "safe-equivalent") {
      code = operatorCode(bin.type);
      if (cfg.allowDowngrade) {
        severity = "info";
        gate = "downgraded";
        downgraded = true;
      } else {
        severity = "warning";
        gate = "violation";
      }
    } else if (verdict === "not-equivalent") {
      code = "UNSAFE_" + operatorCode(bin.type);
      severity = "error";
      gate = "violation";
    } else {
      code = "UNKNOWN_" + operatorCode(bin.type);
      severity = "unknown";
      gate = "unknown";
    }

    const diagnostic = {
      code,
      severity,
      gate,
      verdict,
      scope: scopeTag,
      operator: bin.type,
      message: "",
      location,
      range,
      parameter: primary,
      parameters: params,
      inferredTypes: { left: left.type, right: right.type },
      equivalence: assessment.equivalence,
      reason,
      reasonText,
      uncertainties: assessment.uncertainties,
      downgraded,
      operand: {
        left: {
          nodeKind: left.nodeKind,
          name: left.name,
          source: left.source,
          type: left.type,
          protectedPosition: left.protectedPosition,
        },
        right: {
          nodeKind: right.nodeKind,
          name: right.name,
          source: right.source,
          type: right.type,
          protectedPosition: right.protectedPosition,
        },
      },
    };
    diagnostic.message = humanMessage(diagnostic);
    return diagnostic;
  };

  /** Collect loose comparisons inside a returned expression. */
  const collectExpression = (node, env) => {
    if (!node || typeof node !== "object") return;
    if (node.kind === "closure" || node.kind === "arrowfunc" || node.kind === "function") {
      // Scope boundary: handled by the closure pass.
      return;
    }
    if (node.kind === "bin" && LOOSE_OPERATORS.has(node.type)) {
      addDiagnostic(buildDiagnostic(node, env, "return"));
    }
    if (node.kind === "bin" && (node.type === "&&" || node.type === "||")) {
      collectExpression(node.left, env);
      const polarity = node.type === "&&";
      const delta = analyzeCondition(node.left, polarity, scopeNamespace);
      collectExpression(node.right, extendEnv(env, delta));
      return;
    }
    if (node.kind === "retif") {
      collectExpression(node.test, env);
      const trueDelta = analyzeCondition(node.test, true, scopeNamespace);
      collectExpression(node.trueExpr, extendEnv(env, trueDelta));
      const falseDelta = analyzeCondition(node.test, false, scopeNamespace);
      collectExpression(node.falseExpr, extendEnv(env, falseDelta));
      return;
    }
    for (const key of Object.keys(node)) {
      if (key === "loc") continue;
      const value = node[key];
      if (Array.isArray(value)) {
        value.forEach((item) => item && typeof item === "object" && collectExpression(item, env));
      } else if (value && typeof value === "object") {
        collectExpression(value, env);
      }
    }
  };

  const walkBranch = (branch, env) => {
    if (!branch) return;
    if (branch.kind === "block") {
      walkStatements(branch.children, env);
    } else {
      walkStatement(branch, env);
    }
  };

  function walkStatements(statements, env) {
    let current = env;
    for (const statement of statements || []) {
      current = walkStatement(statement, current) || current;
    }
    return current;
  }

  function walkStatement(statement, env) {
    if (!statement || typeof statement !== "object") return env;
    switch (statement.kind) {
      case "block":
        return walkStatements(statement.children, env);
      case "return":
        if (statement.expr) collectExpression(statement.expr, env);
        return env;
      case "if": {
        const thenDelta = analyzeCondition(statement.test, true, scopeNamespace);
        const thenEnv = extendEnv(env, thenDelta);
        walkBranch(statement.body, thenEnv);

        const elseDelta = analyzeCondition(statement.test, false, scopeNamespace);
        const elseEnv = extendEnv(env, elseDelta);
        if (statement.alternate) {
          walkBranch(statement.alternate, elseEnv);
        }

        const thenTerminates = terminatesBody(statement.body);
        const elseTerminates = statement.alternate
          ? terminatesBody(statement.alternate)
          : false;
        if (thenTerminates && !statement.alternate) {
          // Early-return guard clause: the code after the `if` is only reachable
          // when the test is false, so the falsy-path constraints apply.
          return elseEnv;
        }
        if (thenTerminates && statement.alternate && elseTerminates) {
          // Both branches leave the function; following statements are dead.
          return env;
        }
        // At least one branch can fall through: merge paths conservatively.
        return joinEnvs(thenEnv, elseEnv);
      }
      case "while":
      case "do":
      case "for":
      case "foreach":
        walkBranch(statement.body, env);
        return env;
      case "try":
        walkBranch(statement.body, env);
        (statement.catch || []).forEach((handler) => walkBranch(handler.body, env));
        if (statement.finally) walkBranch(statement.finally, env);
        return env;
      case "switch":
        (statement.cases || []).forEach((item) => walkStatement(item, env));
        return env;
      case "case":
        if (Array.isArray(statement.body)) walkStatements(statement.body, env);
        else if (statement.body) walkBranch(statement.body, env);
        return env;
      default:
        return env;
    }
  }

  // Main flow: walk the target function's own body with an empty path env.
  walkStatements(fn.body && fn.body.children, { types: {}, blocked: {} });

  // Scope-boundary pass: loose comparisons inside closures / arrow functions /
  // nested named functions cannot be tied to the configured parameters.
  const boundaries = [];
  walkNodes(fn.body, (node) => {
    if (node.kind === "closure" || node.kind === "arrowfunc" || node.kind === "function") {
      boundaries.push(node);
    }
  });
  for (const boundary of boundaries) {
    const looseBins = [];
    const collectBins = (node) => {
      if (!node || typeof node !== "object") return;
      if (node !== boundary && (node.kind === "closure" || node.kind === "arrowfunc" || node.kind === "function")) {
        return; // nested boundary is handled on its own
      }
      if (node.kind === "bin" && LOOSE_OPERATORS.has(node.type)) {
        looseBins.push(node);
      }
      for (const key of Object.keys(node)) {
        if (key === "loc") continue;
        const value = node[key];
        if (Array.isArray(value)) value.forEach(collectBins);
        else if (value && typeof value === "object") collectBins(value);
      }
    };
    collectBins(boundary);
    for (const bin of looseBins) {
      addDiagnostic(buildDiagnostic(bin, { types: {}, blocked: {} }, "closure"));
    }
  }

  // Aggregate status, prioritising hard findings over explicit unknowns.
  if (result.counts.violations > 0) {
    result.status = "violations";
  } else if (result.counts.unknown > 0) {
    result.status = "unknown";
  } else if (diagnostics.length > 0) {
    result.status = "passed";
  } else {
    result.status = "clean";
  }
  return result;
}

/**
 * Parse PHP source with php-parser (positions enabled, PHP 8 grammar) and run
 * the static loose-comparison review for one configured function.
 *
 * Parsing is not executed: this is a pure static analysis. Parse errors are
 * thrown by `parseCode` exactly as the php-parser library defines them
 * (native `SyntaxError` with `lineNumber` / `fileName` / `columnNumber`).
 *
 * @param {string} code PHP source (normally starting with `<?php`).
 * @param {Object} config Review configuration, see {@link normalizeConfig}.
 * @returns {Object} Review result.
 */
function reviewLooseComparisons(code, config) {
  const cfg = normalizeConfig(config);
  if (typeof code !== "string") {
    throw new TypeError("reviewLooseComparisons: code must be a PHP source string");
  }
  // The position option is required so every diagnostic can point at the
  // comparison's own source range; the parser itself is never evaluated.
  const tree = PHP.parseCode(code, cfg.filename, {
    ast: { withPositions: true },
    parser: { version: cfg.phpVersion },
  });
  return analyzeTree(tree, cfg);
}

module.exports = reviewLooseComparisons;
module.exports.reviewLooseComparisons = reviewLooseComparisons;
module.exports.analyzeTree = analyzeTree;
module.exports.normalizeConfig = normalizeConfig;
module.exports.LOOSE_OPERATORS = LOOSE_OPERATORS;
