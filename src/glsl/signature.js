/*
  Function identity and overload matching.

  A function's identity is its name plus its ordered parameter types:
  parameter names do not participate, but array lengths do. Parameter
  directions (in/out/inout) are not part of the identity: repeated
  declarations with the same parameter types are merged, and a return type
  or direction mismatch is an error rather than another overload.
*/

import { decl } from "./decl";

export const SUPPORTED_SPECS = [
  "int",
  "float",
  "vec2",
  "vec3",
  "vec4",
  "mat2",
  "mat3",
  "mat4",
];

// Normalize a raw argument direction token to in/out/inout.
export function directionOf(arg) {
  const dir = arg.inout;
  if (dir === "out" || dir === decl.out) {
    return "out";
  }
  if (dir === "inout" || dir === decl.inout) {
    return "inout";
  }
  // An omitted direction is equivalent to `in`.
  return "in";
}

// Canonical type token, including the array length as part of the type.
export function typeKey(spec, quant, count) {
  let key = spec;
  if (quant) {
    const n = Number(count);
    if (!Number.isInteger(n) || n <= 0) {
      throw new Error(
        `Array length must be a positive integer constant (got \`${count}\`)`
      );
    }
    key += `[${n}]`;
  }
  return key;
}

// Ordered parameter types only, e.g. `float|vec3` or `float[2]|float[3]`.
// This (together with the name) is the overload identity.
export function typeShapeOf(args) {
  return args
    .map((arg) => typeKey(arg.type, arg.quant, arg.count))
    .join("|");
}

// Ordered parameter directions, aligned with typeShapeOf.
export function dirShapeOf(args) {
  return args.map((arg) => directionOf(arg)).join("|");
}

// Full declared shape (types + directions), used for strict candidate
// matching at link time.
export function shapeOf(args) {
  return args
    .map((arg) => {
      const key = typeKey(arg.type, arg.quant, arg.count);
      const dir = directionOf(arg);
      return dir === "in" ? key : `${dir} ${key}`;
    })
    .join("|");
}

// Full identity key: name plus ordered parameter types (no directions).
export function identityOf(symbol) {
  return `${symbol.ident}(${typeShapeOf(symbol.args)})`;
}

// Human readable full GLSL signature for error messages.
export function signatureText(symbol) {
  const args = symbol.args
    .map((arg) => {
      const dir = directionOf(arg);
      const suffix = arg.quant ? `[${arg.count}]` : "";
      const prefix = dir === "in" ? "" : `${dir} `;
      return `${prefix}${arg.type} ${arg.ident}${suffix}`;
    })
    .join(", ");
  return `${symbol.type} ${symbol.ident}(${args})`;
}

const DIR_NAMES = ["in", "out", "inout"];

// Render a processed signature object (the `main`/external records produced
// by the parser) back into a readable GLSL prototype for link-time errors.
export function formatSignature(sig) {
  if (sig == null) {
    return "<unknown>";
  }
  // The return type is carried either explicitly (parsed signatures) or as
  // the `return` Definition (assembled provider entry points).
  let returnSpec = sig.retSpec || sig.spec;
  const defs = sig.signature || [];
  const returnDef = defs.find((def) => def.name === "return");
  if ((returnSpec == null || returnSpec === "void") && returnDef) {
    returnSpec = returnDef.spec;
  }
  if (returnSpec == null) {
    returnSpec = returnDef ? returnDef.spec : "void";
  }
  const args = defs
    .filter((def) => def.name !== "return")
    .map((def) => {
      const suffix = def.quant ? `[${def.count}]` : "";
      const dir = DIR_NAMES[def.inout] || "in";
      const prefix = dir === "in" ? "" : `${dir} `;
      return `${prefix}${def.spec} ${def.name}${suffix}`;
    })
    .join(", ");
  return `${returnSpec} ${sig.name}(${args})`;
}

// Two declarations with the same identity can only differ by parameter name.
// Mismatched return types or directions are errors, not another overload.
export function conflictMessage(fragment, existing, duplicate) {
  const a = signatureText(existing);
  const b = signatureText(duplicate);
  const where = fragment ? `fragment \`${fragment}\`: ` : "";
  return (
    `Conflicting redeclaration of callback overload in ${where}` +
    `\`${a}\` vs \`${b}\`: return type and parameter directions must match`
  );
}
