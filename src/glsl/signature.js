/*
 * Overloaded function shape identity.
 *
 * A function's identity is its name plus the ordered types of its parameters.
 * The array length is part of the type; parameter names are not. Return types
 * and in/out/inout directions must agree between repeated declarations of the
 * same shape, otherwise they are a conflict (not another overload).
 */
import { decl } from "./decl";

// Explicitly supported scalar/vector/matrix parameter and return types.
// Samplers are retained for legacy single-declaration snippets; sampler
// overload resolution is not part of the overloaded-callback feature.
export const SUPPORTED_TYPES = new Set([
  "int",
  "float",
  "vec2",
  "vec3",
  "vec4",
  "mat2",
  "mat3",
  "mat4",
  "sampler2D",
  "samplerCube",
]);

const DIRECTIONS = {
  "": decl.in,
  in: decl.in,
  out: decl.out,
  inout: decl.inout,
};

export const directionName = {
  [decl.in]: "in",
  [decl.out]: "out",
  [decl.inout]: "inout",
};

// Normalize a parsed argument's direction. Missing direction equals `in`.
export function directionOf(arg) {
  const d = DIRECTIONS[arg.inout];
  return d == null ? decl.in : d;
}

// Canonical parameter type token; array length is preserved.
export function paramToken(arg) {
  if (arg.quant) {
    return `${arg.type}[${arg.count}]`;
  }
  return arg.type;
}

// Ordered parameter type tokens, the part of the identity after the name.
export function paramTokens(args) {
  return Array.from(args).map(paramToken);
}

// Identity key for a raw parsed function symbol.
export function shapeKey(name, args) {
  return `${name}(${paramTokens(args).join(",")})`;
}

// Name independent key used to match a callback declaration to an implementation.
export function matchToken(arg) {
  return `${directionName[directionOf(arg)]}:${paramToken(arg)}`;
}

function validateType(spec, where) {
  // The documented feature set is the scalar/vector/matrix types above, but
  // legacy snippets may mention other GLSL types. Keep them working by keying
  // shapes on the raw spec rather than rejecting, matching the permissive
  // legacy parser. Sampler/struct overload resolution is intentionally absent.
  if (spec == null || spec === "") {
    throw new Error(`Missing GLSL type in ${where}.`);
  }
}

function validateReturnType(spec, where) {
  if (spec == null || spec === "") {
    throw new Error(`Missing GLSL return type in ${where}.`);
  }
}

function validateCount(arg, where) {
  if (!arg.quant) return;
  const n = Number(arg.count);
  if (!Number.isInteger(n) || n <= 0 || String(n) !== String(arg.count).trim()) {
    throw new Error(
      `Array length must be a positive integer constant in ${where}; got \`${arg.count}\`.`
    );
  }
}

// Human readable full signature for error messages and debugging.
export function describeSymbol(symbol) {
  const params = Array.from(symbol.args).map((arg) => {
    const dir = directionName[directionOf(arg)];
    const label = arg.ident || "_";
    return `${dir} ${paramToken(arg)} ${label}`.replace(/\s+/g, " ").trim();
  });
  return `${symbol.type} ${symbol.ident}(${params.join(", ")})`;
}

// Human readable signature from a canonical shape (used for implementations).
export function describeShape(shape, name) {
  const params = shape.params.map((p) => {
    const dir = directionName[p.dir];
    const type = p.quant ? `${p.spec}[${p.count}]` : p.spec;
    return `${dir} ${type} _`;
  });
  return `${shape.ret} ${name || shape.name}(${params.join(", ")})`;
}

/*
 * Build the canonical shape descriptor for a raw parsed function symbol.
 * Throws on unsupported types or invalid array lengths.
 */
export function shapeOf(symbol, fragmentName) {
  const where = `\`${describeSymbol(symbol)}\` in snippet \`${fragmentName}\``;
  validateReturnType(symbol.type, where);
  const params = Array.from(symbol.args).map((arg) => {
    validateType(arg.type, where);
    validateCount(arg, where);
    return {
      spec: arg.type,
      quant: !!arg.quant,
      count: arg.quant ? String(arg.count) : null,
      dir: directionOf(arg),
    };
  });

  const tokens = params.map((p) =>
    p.quant ? `${p.spec}[${p.count}]` : p.spec
  );
  const key = `${symbol.ident}(${tokens.join(",")})`;
  // Return type + directions + full parameter types, without the name.
  const match = [
    `ret:${symbol.type}`,
    ...params.map((p) => `dir:${p.dir}:${p.quant ? `${p.spec}[${p.count}]` : p.spec}`),
  ].join("|");

  return {
    name: symbol.ident,
    ret: symbol.type,
    params,
    key,
    match,
    proto: describeSymbol(symbol),
  };
}

// True when a callback declaration shape can be served by an implementation shape.
export function conforms(declarationShape, implementationShape) {
  return declarationShape.match === implementationShape.match;
}

/*
 * Resolve a callback declaration against a pool of candidate implementations
 * using the full declaration shape (return type, directions and ordered
 * parameter types including array lengths). Order and name coverage are never
 * used, and the abbreviated `fv` type shorthand cannot distinguish candidates.
 *
 * Each candidate is { name, fragment, shape }. Throws a descriptive error when
 * there is no conforming implementation or when more than one matches and the
 * decision is not unique. Returns the single matching candidate otherwise.
 */
export function resolveCallback(declaration, candidates) {
  const matches = [];
  for (const candidate of candidates) {
    if (conforms(declaration.shape, candidate.shape)) {
      matches.push(candidate);
    }
  }

  const wanted =
    declaration.shape.proto ||
    describeShape(declaration.shape, declaration.name);
  const fragment = declaration.fragment ? ` in snippet \`${declaration.fragment}\`` : "";

  if (matches.length === 0) {
    const have = candidates.length
      ? candidates
          .map(
            (c) =>
              `  - \`${describeShape(c.shape, c.name)}\`` +
              (c.fragment ? ` (snippet \`${c.fragment}\`)` : "")
          )
          .join("\n")
      : "  - (no callback implementations were provided)";
    throw new Error(
      `No matching callback implementation for ${wanted}${fragment}.\n` +
        `Available implementations:\n${have}`
    );
  }

  if (matches.length > 1) {
    const ambiguous = matches
      .map(
        (c) =>
          `  - \`${describeShape(c.shape, c.name)}\`` +
          (c.fragment ? ` (snippet \`${c.fragment}\`)` : "")
      )
      .join("\n");
    throw new Error(
      `Ambiguous callback resolution for ${wanted}${fragment}; ` +
        `${matches.length} implementations match the same declaration shape and ` +
        `no unique candidate can be chosen:\n${ambiguous}`
    );
  }

  return matches[0];
}

/*
 * Merge raw parsed function symbols into canonical shape groups.
 *
 * Returns one entry per identity key. Repeated declarations of the same shape
 * are merged; return type / direction conflicts raise an error carrying the
 * snippet name and both full signatures. A group containing a body is an
 * internal definition and its external prototypes are consumed.
 */
export function groupFunctions(symbols, fragmentName) {
  const groups = new Map();

  for (const symbol of symbols) {
    const shape = shapeOf(symbol, fragmentName);
    let group = groups.get(shape.key);
    if (!group) {
      group = {
        key: shape.key,
        name: symbol.ident,
        shape,
        symbols: [],
        bodies: 0,
      };
      groups.set(shape.key, group);
    } else {
      assertCompatible(group, symbol, fragmentName);
    }
    group.symbols.push(symbol);
    if (symbol.body) group.bodies += 1;
  }

  return Array.from(groups.values());
}

function assertCompatible(group, symbol, fragmentName) {
  const first = group.symbols[0];

  if (first.type !== symbol.type) {
    throw new Error(
      `Conflicting overload return types in snippet \`${fragmentName}\`:\n` +
        `  ${describeSymbol(first)}\n  ${describeSymbol(symbol)}\n` +
        `Function identity only distinguishes name and ordered parameter types; ` +
        `a differing return type is a redeclaration conflict, not another overload.`
    );
  }

  const n = Math.max(first.args.length, symbol.args.length);
  for (let i = 0; i < n; i++) {
    const a = first.args[i];
    const b = symbol.args[i];
    if (!a || !b || paramToken(a) !== paramToken(b)) {
      // Identity keys would normally prevent this; kept as a defensive guard.
      throw new Error(
        `Conflicting overload parameter types in snippet \`${fragmentName}\`:\n` +
          `  ${describeSymbol(first)}\n  ${describeSymbol(symbol)}`
      );
    }
    if (directionOf(a) !== directionOf(b)) {
      throw new Error(
        `Conflicting parameter direction in snippet \`${fragmentName}\`:\n` +
          `  ${describeSymbol(first)}\n  ${describeSymbol(symbol)}\n` +
          `Parameter ${i + 1} cannot be both \`${directionName[directionOf(a)]}\` ` +
          `and \`${directionName[directionOf(b)]}\` for the same overload shape.`
      );
    }
  }

  if (symbol.body && group.bodies > 0) {
    throw new Error(
      `Duplicate function definition in snippet \`${fragmentName}\`:\n` +
        `  ${describeSymbol(symbol)}`
    );
  }
}

/*
 * Derive a name-independent shape from a linked snippet's main signature.
 * Definition objects carry spec/quant/count and direction. Used to match
 * require'd implementations against callback declarations.
 *
 * `inout` parameters are split by the compiler into an `in` definition and a
 * shadowed `out` definition (name suffixed with SHADOW_ARG); merge them back
 * into a single inout parameter so the derived shape matches the declaration.
 */
export function shapeFromMain(main) {
  if (main.shape) {
    // Parsed snippets retain the canonical raw-argument shape; use it directly.
    return main.shape;
  }

  const defs = main.signature;
  let ret = "void";
  const params = [];

  const shadowNames = new Set();
  for (const def of defs) {
    if (def.name !== "return" && def.name.endsWith("_i_o")) {
      shadowNames.add(def.name.replace(/_i_o$/, ""));
    }
  }

  for (const def of defs) {
    if (def.name === "return") {
      ret = def.spec;
      continue;
    }
    // Skip the output half of a split inout; the input half carries the type.
    if (def.name.endsWith("_i_o")) continue;
    // The input half of an inout keeps a `shadowed` pointer to its output twin
    // (the twin itself may be eliminated during subgraph assembly). That marker
    // is the reliable inout signal across both raw and assembled signatures.
    const isInout =
      shadowNames.has(def.name) || (def.meta && def.meta.shadowed != null);
    params.push({
      spec: def.spec,
      quant: !!def.quant,
      count: def.quant ? String(def.count) : null,
      dir: isInout ? 2 : def.inout,
    });
  }

  const tokens = params.map((p) =>
    p.quant ? `${p.spec}[${p.count}]` : p.spec
  );
  const key = `${main.name}(${tokens.join(",")})`;
  const match = [
    `ret:${ret}`,
    ...params.map((p) => `dir:${p.dir}:${p.quant ? `${p.spec}[${p.count}]` : p.spec}`),
  ].join("|");

  return { name: main.name, ret, params, key, match, proto: null };
}
