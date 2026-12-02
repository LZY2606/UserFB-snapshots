/*
  Overload callback resolution at link time.

  Callback bindings are established by the graph's shape-aware auto-connection;
  isolate subgraphs route them through duplicated ports. Resolution therefore
  follows the same connection / parent-port walk as the legacy linker, but adds
  strict validation for overload groups:

    * exactly one provider must implement the external's full declared shape,
    * the connected provider must match that shape,
    * missing, mismatched or non-unique candidate sets fail at link time with
      the concrete GLSL signatures involved.

  Matching uses the complete shape (types, array lengths, directions, return
  spec) — never require order, name coverage or the short `fv` type alias.
*/

import { formatSignature } from "../glsl/signature";

// Canonical structural key of a processed function signature's Definition
// list. The linker splits `inout` into an in half (meta.shadowed) plus an out
// shadow half (meta.shadow); provider subgraphs may then drop the shadow half.
// Both representations are normalized back to the single declared inout so a
// consumer and its implementation compare equal.
export const signatureKey = function (sig) {
  if (!sig || !Array.isArray(sig.signature)) {
    return null;
  }
  return sig.signature
    .filter((def) => !(def.meta && def.meta.shadow))
    .map((def) => {
      const array = def.quant ? `[${def.count}]` : "";
      const ret = def.name === "return" ? "#ret" : "";
      let dir;
      if (def.meta && def.meta.shadowed) {
        dir = "io"; // reconstructed inout parameter
      } else {
        dir = String(def.inout); // 0 = in, 1 = out
      }
      return `${dir}:${def.spec}${array}${ret}`;
    })
    .join("|");
};

const LinkError = function (message) {
  const e = new Error(message);
  e.name = "CallbackLinkError";
  return e;
};

// Whether the consumer node exposes more than one callback port for the same
// GLSL name, which makes it a physical overload group.
const nodeHasOverloadGroup = function (consumerNode, name) {
  const keys = new Set();
  for (const port of Array.from(consumerNode.all)) {
    if (!(port.meta && port.meta.callback) || port.name !== name) {
      continue;
    }
    const key = signatureKey(port.meta.def);
    if (key != null) {
      keys.add(key);
    }
  }
  return keys.size > 1;
};

// Follow the isolate duplicate-port chain outward until reaching the port that
// carries the actual incoming connection (mirrors the legacy Block._link walk).
const terminalPort = function (outlet) {
  let current = outlet;
  while (current && current.meta && current.meta.parent) {
    current = current.meta.parent;
  }
  return current;
};

// Loose callback provider ports visible from a scope, walking outward through
// enclosing isolate graphs. Physical ports are de-duped via their id.
const providersInScope = function (graph) {
  const seen = new Set();
  const ports = [];
  for (let scope = graph; scope != null; scope = scope.parent) {
    for (const node of Array.from(scope.nodes)) {
      for (const port of Array.from(node.outputs)) {
        if (!(port.meta && port.meta.callback) || seen.has(port.id)) {
          continue;
        }
        seen.add(port.id);
        ports.push(port);
      }
    }
  }
  return ports;
};

// A provider already feeding a different overload identity is not a candidate.
const assignedToOtherIdentity = function (port, external, wantedKey) {
  for (const consumer of Array.from(port.output)) {
    const def = consumer && consumer.meta ? consumer.meta.def : undefined;
    if (!def || def.name !== external.name) {
      continue;
    }
    if (signatureKey(def) !== wantedKey) {
      return true;
    }
  }
  return false;
};

// Resolve and validate one external callback. Returns the consumer outlet on
// the calling block; throws a CallbackLinkError on any overload failure.
export const resolveCallback = function (consumerNode, external) {
  const outlet = consumerNode.getExternal(external);
  if (!outlet) {
    throw new LinkError(
      `Unable to link callback overload ${formatSignature(external)}: ` +
        `no matching port on \`${
          consumerNode.owner && consumerNode.owner.namespace
        }\``
    );
  }

  const isGroup =
    external.overloaded === true ||
    nodeHasOverloadGroup(consumerNode, external.name);

  // Legacy single callbacks keep their original behavior untouched.
  if (!isGroup) {
    return outlet;
  }

  const wantedKey = signatureKey(external);
  const wanted = formatSignature(external);

  // Walk out to the scope where the real provider connection lives.
  const outer = terminalPort(outlet);
  const scope = outer && outer.node ? outer.node.graph : consumerNode.graph;

  const candidates = [];
  for (const port of providersInScope(scope)) {
    if (signatureKey(port.meta.def) !== wantedKey) {
      continue;
    }
    if (assignedToOtherIdentity(port, external, wantedKey)) {
      continue;
    }
    candidates.push(port);
  }

  // A provider is wired to this port but its declared shape differs: report
  // the concrete mismatch instead of a generic missing-candidate error.
  const connected = outer && outer.input;
  if (candidates.length === 0 && connected) {
    throw new LinkError(
      `Shape mismatch linking callback overload: expected \`${wanted}\` ` +
        `but connected implementation is \`${formatSignature(
          connected.meta && connected.meta.def
        )}\``
    );
  }

  if (candidates.length === 0) {
    const available = providersInScope(scope)
      .map((port) => formatSignature(port.meta && port.meta.def))
      .join(", ");
    throw new LinkError(
      `No candidate implementation found for callback overload \`${wanted}\`` +
        (available ? `; available implementations: ${available}` : "")
    );
  }

  if (candidates.length > 1) {
    const found = candidates
      .map((port) => formatSignature(port.meta.def))
      .join(", ");
    throw new LinkError(
      `Ambiguous callback overload \`${wanted}\`: ${candidates.length} ` +
        `candidate implementations match (${found}); require a unique shape`
    );
  }

  // The single matching candidate must actually be the connected provider.
  const provider = candidates[0];
  if (!connected) {
    throw new LinkError(
      `Missing connection for callback overload \`${wanted}\`: the only ` +
        `matching implementation \`${formatSignature(provider.meta.def)}\` ` +
        `is not connected`
    );
  }
  if (signatureKey(connected.meta && connected.meta.def) !== wantedKey) {
    throw new LinkError(
      `Shape mismatch linking callback overload: expected \`${wanted}\` ` +
        `but connected implementation is \`${formatSignature(
          connected.meta && connected.meta.def
        )}\``
    );
  }

  return outlet;
};
