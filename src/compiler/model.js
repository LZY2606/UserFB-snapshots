/* ======= m-model Target Compiler ======= */
/*
 * Parses writable m-model target expressions against the lexical scope
 * introduced by m-for directives, and generates getter/setter code that
 * writes back through the owning loop instance's collection slot.
 *
 * Target grammar (no calls, operators, optional chaining, `this` or
 * literals as the binding root):
 *   target   = identifier member*
 *   member   = "." identifier
 *            | "[" identifier | nonNegativeInteger | string "]"
 *   string   = "'" ... "'" | '"' ... '"'
 * String keys may contain dots, spaces and escaped quotes and are always
 * treated as a single property key, never split on dots.
 *
 * Every resolved binding becomes a plan rooted at a real data root:
 *   { root, notify, segments: [{k}|{i}|{v} ...] }
 * so a loop alias such as `row` in `row, i in rows` expands to
 * root "rows" + segment {v:"i"}, and nested loops keep expanding until a
 * genuine data root is reached (the notified root, e.g. "groups").
 */

const MODEL_GLOBALS = ['true', 'false', 'undefined', 'null', 'NaN', 'Infinity', 'typeof', 'in'];

const isIdentifierStart = function(char) {
  return (char >= "a" && char <= "z") || (char >= "A" && char <= "Z") || char === "_" || char === "$";
}

const isIdentifierPart = function(char) {
  return isIdentifierStart(char) || (char >= "0" && char <= "9");
}

const isDigit = function(char) {
  return char >= "0" && char <= "9";
}

const modelSyntaxError = function(expression, start, end, line, column) {
  const err = new SyntaxError(`Invalid m-model target "${expression}"`);
  err.code = "MOON_INVALID_MODEL";
  err.expression = expression;
  err.start = start;
  err.end = end;
  err.line = line;
  err.column = column;
  return err;
}

/**
 * Locate the line and 1-based UTF-16 column of a template offset.
 * LF increments the line; a CR (including the CR in a CRLF pair) counts
 * as one offset unit and never starts a line on its own.
 */
const locateOffset = function(template, offset) {
  let line = 1;
  let lineStart = 0;
  const max = offset < template.length ? offset : template.length;
  for(let i = 0; i < max; i++) {
    if(template.charCodeAt(i) === 10) {
      line++;
      lineStart = i + 1;
    }
  }
  return {
    line: line,
    column: offset - lineStart + 1
  };
}

/**
 * Throws the structured compile-time diagnostic for an m-model target.
 * start/end cover the full attribute value content (excluding quotes) as
 * a half-open UTF-16 interval in the original template; line/column are
 * the 1-based location of that value's first character. Whitespace and
 * entity text are preserved untouched, so positions always point into
 * the raw template rather than generated JavaScript.
 */
const throwModelError = function(prop, template) {
  const start = prop.start;
  const end = prop.end;
  const location = locateOffset(template, start);
  throw modelSyntaxError(prop.value, start, end, location.line, location.column);
}

const skipWhitespace = function(expr, state) {
  while(state.current < expr.length && /\s/.test(expr.charAt(state.current))) {
    state.current++;
  }
}

const scanIdentifier = function(expr, state) {
  const start = state.current;
  if(state.current >= expr.length || !isIdentifierStart(expr.charAt(state.current))) {
    return null;
  }
  state.current++;
  while(state.current < expr.length && isIdentifierPart(expr.charAt(state.current))) {
    state.current++;
  }
  return expr.substring(start, state.current);
}

const scanStringLiteral = function(expr, state) {
  const quote = expr.charAt(state.current);
  const start = state.current;
  state.current++;
  let value = "";
  while(state.current < expr.length) {
    const char = expr.charAt(state.current);
    if(char === "\\") {
      // Keep escaped characters verbatim; generated JS keeps the same
      // escaping semantics and the key stays one atomic property.
      if(state.current + 1 >= expr.length) {
        return null;
      }
      value += char + expr.charAt(state.current + 1);
      state.current += 2;
    } else if(char === quote) {
      state.current++;
      return {
        value: value,
        raw: expr.substring(start, state.current)
      };
    } else {
      value += char;
      state.current++;
    }
  }
  // Unterminated string literal
  return null;
}

/**
 * Parses bracket contents: identifier, non-negative integer or string.
 * Returns a segment descriptor or null when malformed.
 */
const scanBracketSegment = function(expr, state) {
  skipWhitespace(expr, state);
  const char = expr.charAt(state.current);

  if(char === "'" || char === '"') {
    const literal = scanStringLiteral(expr, state);
    if(literal === null) {
      return null;
    }
    skipWhitespace(expr, state);
    if(expr.charAt(state.current) !== "]") {
      return null;
    }
    state.current++;
    return {
      kind: "key",
      raw: literal.raw
    };
  }

  if(isDigit(char)) {
    const start = state.current;
    while(state.current < expr.length && isDigit(expr.charAt(state.current))) {
      state.current++;
    }
    const digits = expr.substring(start, state.current);
    skipWhitespace(expr, state);
    if(expr.charAt(state.current) !== "]") {
      return null;
    }
    state.current++;
    return {
      kind: "index",
      value: Number(digits)
    };
  }

  if(isIdentifierStart(char)) {
    const firstName = scanIdentifier(expr, state);
    if(firstName === null) {
      return null;
    }
    const names = [firstName];

    // Bracket contents allow an identifier or a dot-member chain, e.g.
    // a[b] or a[b.c.d]. Variables are resolved against the loop scope.
    while(expr.charAt(state.current) === ".") {
      state.current++;
      skipWhitespace(expr, state);
      const memberName = scanIdentifier(expr, state);
      if(memberName === null) {
        return null;
      }
      names.push(memberName);
    }

    skipWhitespace(expr, state);
    if(expr.charAt(state.current) !== "]") {
      return null;
    }
    state.current++;
    return {
      kind: "chain",
      names: names
    };
  }

  return null;
}

/**
 * Strictly parses a member-path target into a root identifier plus
 * segments. Purely syntactic: no functions or getters are executed.
 */
const parseMemberPath = function(prop, template) {
  const expr = prop.value;
  const state = {
    current: 0
  };

  skipWhitespace(expr, state);

  const root = scanIdentifier(expr, state);
  if(root === null) {
    throwModelError(prop, template);
  }

  const segments = [];

  while(state.current < expr.length) {
    const char = expr.charAt(state.current);

    if(/\s/.test(char)) {
      // Permit whitespace around members; operators still fail below
      skipWhitespace(expr, state);
      continue;
    }

    if(char === ".") {
      state.current++;
      skipWhitespace(expr, state);
      const name = scanIdentifier(expr, state);
      if(name === null) {
        throwModelError(prop, template);
      }
      segments.push({
        kind: "name",
        name: name
      });
    } else if(char === "[") {
      state.current++;
      const segment = scanBracketSegment(expr, state);
      if(segment === null) {
        throwModelError(prop, template);
      }
      segments.push(segment);
    } else {
      // Operators, calls, optional chaining, etc. are not writable targets
      throwModelError(prop, template);
    }
  }

  if(root === "this" || MODEL_GLOBALS.indexOf(root) !== -1) {
    throwModelError(prop, template);
  }

  return {
    root: root,
    segments: segments
  };
}

const findAlias = function(name, loopScopes) {
  for(let s = loopScopes.length - 1; s >= 0; s--) {
    const scope = loopScopes[s];
    for(let a = 0; a < scope.aliases.length; a++) {
      if(scope.aliases[a].name === name) {
        return {
          scope: scope,
          alias: scope.aliases[a]
        };
      }
    }
  }
  return null;
}

const addDependency = function(name, dependencies) {
  if(MODEL_GLOBALS.indexOf(name) === -1 && dependencies.indexOf(name) === -1) {
    dependencies.push(name);
  }
}

const clonePlan = function(plan) {
  return {
    root: plan.root,
    notify: plan.notify,
    segments: plan.segments.slice()
  };
}

/**
 * Expands any identifier against the loop scope chain. Item aliases
 * resolve to their frame's collection-slot plan; index aliases resolve
 * to dynamic (read-only) key references; anything else is a data root.
 *
 * asRoot marks a bare m-model target: a bare index alias is not writable.
 */
const expandIdentifier = function(name, loopScopes, dependencies, prop, template, asRoot) {
  const found = findAlias(name, loopScopes);
  if(found !== null) {
    if(found.alias.index === true) {
      if(asRoot === true) {
        throwModelError(prop, template);
      }
      return {
        dynamic: name
      };
    }
    // Loops over literals (e.g. a number) keep rendering but their item
    // alias has no data-root slot, so it is not a writable binding root.
    if(found.scope.itemPlan === null) {
      if(asRoot === true) {
        throwModelError(prop, template);
      }
      return {
        dynamic: name
      };
    }
    return {
      plan: clonePlan(found.scope.itemPlan)
    };
  }

  addDependency(name, dependencies);
  return {
    plan: {
      root: name,
      notify: name,
      segments: []
    }
  };
}

/**
 * Expands a parsed member path into a data-rooted plan.
 */
const expandPath = function(parsed, loopScopes, dependencies, prop, template, asRoot) {
  const rootExpansion = expandIdentifier(parsed.root, loopScopes, dependencies, prop, template, asRoot);
  if(rootExpansion.dynamic !== undefined) {
    // Index alias appearing in a bracket position
    return {
      dynamic: rootExpansion.dynamic
    };
  }

  const plan = rootExpansion.plan;

  for(let i = 0; i < parsed.segments.length; i++) {
    const segment = parsed.segments[i];
    if(segment.kind === "name") {
      plan.segments.push({
        kind: "key",
        name: segment.name
      });
    } else if(segment.kind === "key") {
      plan.segments.push({
        kind: "key",
        raw: segment.raw
      });
    } else if(segment.kind === "index") {
      plan.segments.push({
        kind: "index",
        value: segment.value
      });
    } else if(segment.kind === "chain") {
      // Dot-member chain used as a dynamic key: a[b.c.d]. Only the first
      // name can be a loop alias; the rest are plain property reads.
      if(findAlias(segment.names[0], loopScopes) === null) {
        addDependency(segment.names[0], dependencies);
      }
      plan.segments.push({
        kind: "chain",
        names: segment.names
      });
    } else {
      // Single bracket variable: loop aliases and data roots are evaluated
      // at event time; only data roots need render dependencies.
      if(findAlias(segment.name, loopScopes) === null) {
        addDependency(segment.name, dependencies);
      }
      plan.segments.push({
        kind: "variable",
        name: segment.name
      });
    }
  }

  return {
    plan: plan
  };
}

/**
 * Parses an m-for value ("item, index in collection").
 */
const parseLoopDirective = function(prop) {
  const parts = prop.value.split(" in ");
  const aliasNames = parts[0].split(",").map(function(name) {
    return name.trim();
  }).filter(function(name) {
    return name.length !== 0;
  });
  const collection = parts.slice(1).join(" in ").trim();

  const aliases = [{
    name: aliasNames[0],
    index: false
  }];
  if(aliasNames.length > 1) {
    aliases.push({
      name: aliasNames[1],
      index: true
    });
  }

  return {
    aliases: aliases,
    collection: collection
  };
}

/**
 * Builds a loop scope frame. The collection expression is itself expanded
 * through any outer scopes so that nested loops reach the real data root.
 */
const createLoopFrame = function(prop, state, template) {
  const parsedLoop = parseLoopDirective(prop);
  const loopScopes = state.loopScopes;

  const syntheticIndex = parsedLoop.aliases.length < 2;
  const indexAlias = syntheticIndex ? `$moonIndex${state.loopCounter++}` : parsedLoop.aliases[1].name;

  // Collections are data roots or member paths in the supported grammar.
  // Literal collections (numbers, temporary arrays) keep rendering but do
  // not provide a writable slot for their item aliases.
  const collectionProp = {
    value: parsedLoop.collection,
    start: prop.start,
    end: prop.end
  };

  let itemPlan = null;
  try {
    const parsedCollection = parseMemberPath(collectionProp, template);
    const expansion = expandPath(parsedCollection, loopScopes, state.dependencies, collectionProp, template, false);
    if(expansion.plan !== undefined) {
      itemPlan = clonePlan(expansion.plan);
      itemPlan.segments.push({
        kind: "variable",
        name: indexAlias
      });
    }
  } catch(err) {
    if(err.code !== "MOON_INVALID_MODEL") {
      throw err;
    }
    // Keep rendering literal/unsupported collections; still collect any
    // data-root identifiers they reference as render dependencies.
    compileTemplateExpression(parsedLoop.collection, state.dependencies);
    itemPlan = null;
  }

  const frame = {
    aliases: parsedLoop.aliases.slice(),
    collection: parsedLoop.collection,
    indexAlias: indexAlias,
    syntheticIndex: syntheticIndex,
    itemPlan: itemPlan
  };

  if(syntheticIndex) {
    frame.aliases.push({
      name: indexAlias,
      index: true
    });
  }

  return frame;
}

/**
 * Generates the render-time getter expression and the runtime setter
 * plan for a compiled m-model binding.
 */
const generateModelCode = function(plan) {
  let getter = plan.root;
  const serialized = [];

  for(let i = 0; i < plan.segments.length; i++) {
    const segment = plan.segments[i];
    if(segment.kind === "key") {
      if(segment.raw !== undefined) {
        getter += `[${segment.raw}]`;
        serialized.push(`{k:${segment.raw}}`);
      } else {
        getter += `.${segment.name}`;
        serialized.push(`{k:${JSON.stringify(segment.name)}}`);
      }
    } else if(segment.kind === "index") {
      getter += `[${segment.value}]`;
      serialized.push(`{i:${segment.value}}`);
    } else if(segment.kind === "chain") {
      getter += `[${segment.names.join(".")}]`;
      serialized.push(`{c:${JSON.stringify(segment.names)}}`);
    } else {
      getter += `[${segment.name}]`;
      serialized.push(`{v:${JSON.stringify(segment.name)}}`);
    }
  }

  const target = `{root:${JSON.stringify(plan.root)},notify:${JSON.stringify(plan.notify)},segments:[${serialized.join(",")}]}`;

  return {
    getter: getter,
    target: target
  };
}

/**
 * Builds the lexical scope object literal passed to the runtime setter,
 * mapping every in-scope loop alias to its current callback parameter.
 * Inner same-name aliases naturally shadow outer ones.
 */
const buildScopeLiteral = function(loopScopes) {
  const entries = [];
  for(let s = 0; s < loopScopes.length; s++) {
    const aliases = loopScopes[s].aliases;
    for(let a = 0; a < aliases.length; a++) {
      const name = aliases[a].name;
      entries.push(`${JSON.stringify(name)}:${name}`);
    }
  }
  return `{${entries.join(",")}}`;
}

/**
 * Compiles an m-model attribute value into getter/setter code.
 * Throws MOON_INVALID_MODEL SyntaxError at compile time for any target
 * that is not a writable lexical binding.
 */
const compileModel = function(prop, template, state) {
  const parsed = parseMemberPath(prop, template);
  const expansion = expandPath(parsed, state.loopScopes, state.dependencies, prop, template, true);
  const code = generateModelCode(expansion.plan);
  code.scope = buildScopeLiteral(state.loopScopes);
  return code;
};
