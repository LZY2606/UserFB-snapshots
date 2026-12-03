import keysFromSelector from './selector.js';
import { isString } from './utils.js';

// Rich resources are objects of the form { $rich: Node[] }. The marker is a plain data key so
// it survives JSON resource bundles and is never interpreted as an interpolation token.
export const RICH_MARKER = '$rich';

// Stable reason codes attached to every attempted root candidate on RichResolutionError.attempts.
export const RichFailureReason = {
  NOT_FOUND: 'not_found', // no valid resource at that exact lookup key
  NOT_RICH: 'not_rich', // root resource exists but is not a { $rich: [...] } object
  INVALID_NODE: 'invalid_node', // a node (or ref.options / slot.children) has an illegal shape
  VAR_UNAVAILABLE: 'var_unavailable', // {var} missing from values or not string/number/boolean
  REF_MISSING: 'ref_missing', // referenced resource has no valid lookup in the pinned lng/ns
  REF_NOT_RICH: 'ref_not_rich', // referenced resource is not a rich resource
  MISSING_SLOT: 'missing_slot', // options.slots has no function for the slot name
  CYCLE: 'cycle', // the active reference path loops back to a resource already on the stack
};

// Raised when no root candidate produced a complete, valid closure. `attempts` lists every root
// candidate walked in Translator.resolve order as { lng, ns, key, reason }.
export class RichResolutionError extends Error {
  constructor(attempts, message) {
    super(
      message ||
        `tRich: no complete rich translation candidate resolved (${attempts.length} candidate(s) tried)`,
    );
    this.name = 'RichResolutionError';
    this.attempts = attempts;
  }
}

// Internal control-flow signal: a single root candidate's closure cannot be completed. Carries the
// stable reason code recorded on the public error's attempts list.
class CandidateFailure extends Error {
  constructor(reason, detail) {
    super(detail || reason);
    this.name = 'CandidateFailure';
    this.reason = reason;
  }
}

const hasOwn = (obj, key) => Object.prototype.hasOwnProperty.call(obj, key);

const isPlainObject = (value) => value !== null && typeof value === 'object' && !Array.isArray(value);

const isRichResource = (res) => isPlainObject(res) && Array.isArray(res[RICH_MARKER]);

const coordinate = (lng, ns, key) => `${lng}\u0000${ns}\u0000${key}`;

const isRenderableSlotResult = (value) => value !== null && typeof value === 'object';

// Normalizes the caller's keys exactly like Translator.translate does before resolution, so tRich
// accepts the same string / array / selector forms as t().
function normalizeKeys(keys, translator, options) {
  if (keys == null) {
    throw new RichResolutionError([], 'tRich: keys must not be null or undefined');
  }
  let normalized = keys;
  if (typeof normalized === 'function') {
    normalized = keysFromSelector(normalized, { ...translator.options, ...options });
  }
  if (!Array.isArray(normalized)) normalized = [String(normalized)];
  return normalized.map((k) =>
    typeof k === 'function'
      ? keysFromSelector(k, { ...translator.options, ...options })
      : String(k),
  );
}

// Phase 1 — candidate search + whole-closure structural/variable validation.
// No slot function is ever called here; slots are only checked for existence and their trees are
// compiled. The result is a flat instruction list (refs are inlined) plus the winning candidate.
function compileCandidate(translator, candidate, rootOptions) {
  if (!isRichResource(candidate.res)) {
    throw new CandidateFailure(
      RichFailureReason.NOT_RICH,
      `root candidate ${candidate.lng}/${candidate.ns}/${candidate.exactKey} is not a {$rich:[...]} resource`,
    );
  }

  const context = {
    translator,
    values: isPlainObject(rootOptions.values) ? rootOptions.values : {},
    slots: isPlainObject(rootOptions.slots) ? rootOptions.slots : {},
    nsSeparator: isString(rootOptions.nsSeparator)
      ? rootOptions.nsSeparator
      : isString(translator.options.nsSeparator)
        ? translator.options.nsSeparator
        : ':',
    // Coordinates of the resources on the CURRENT expansion path only. A shared sub-message used
    // by two siblings is added/removed around each expansion, so it is not mistaken for a cycle.
    stack: new Set(),
  };

  const rootFrame = { lng: candidate.lng, ns: candidate.ns, key: candidate.exactKey };
  context.stack.add(coordinate(rootFrame.lng, rootFrame.ns, rootFrame.key));
  try {
    return compileNodes(candidate.res[RICH_MARKER], rootFrame, rootOptions, context);
  } finally {
    context.stack.delete(coordinate(rootFrame.lng, rootFrame.ns, rootFrame.key));
  }
}

function compileNodes(nodes, frame, frameOptions, context) {
  if (!Array.isArray(nodes)) {
    throw new CandidateFailure(RichFailureReason.INVALID_NODE, 'rich resource $rich must be an array');
  }
  const instructions = [];
  for (const node of nodes) {
    // a ref expands to its target's instruction list, spliced inline at the ref's position
    instructions.push(...compileNode(node, frame, frameOptions, context));
  }
  return instructions;
}

function compileNode(node, frame, frameOptions, context) {
  if (!isPlainObject(node)) {
    throw new CandidateFailure(RichFailureReason.INVALID_NODE, 'each rich node must be an object');
  }

  const discriminators =
    (hasOwn(node, 'text') ? 1 : 0) +
    (hasOwn(node, 'var') ? 1 : 0) +
    (hasOwn(node, 'ref') ? 1 : 0) +
    (hasOwn(node, 'slot') ? 1 : 0);
  if (discriminators !== 1) {
    throw new CandidateFailure(
      RichFailureReason.INVALID_NODE,
      'a rich node must contain exactly one of text, var, ref or slot',
    );
  }

  if (hasOwn(node, 'text')) {
    if (Object.keys(node).some((k) => k !== 'text') || !isString(node.text)) {
      throw new CandidateFailure(RichFailureReason.INVALID_NODE, '{text} node requires only a string text');
    }
    return [{ kind: 'text', value: node.text }];
  }

  if (hasOwn(node, 'var')) {
    if (Object.keys(node).some((k) => k !== 'var') || !isString(node.var) || node.var === '') {
      throw new CandidateFailure(RichFailureReason.INVALID_NODE, '{var} node requires a variable name string');
    }
    const name = node.var;
    if (!hasOwn(context.values, name)) {
      throw new CandidateFailure(
        RichFailureReason.VAR_UNAVAILABLE,
        `{var:'${name}'} has no value in options.values`,
      );
    }
    const raw = context.values[name];
    const rawType = typeof raw;
    if (raw === null || (rawType !== 'string' && rawType !== 'number' && rawType !== 'boolean')) {
      throw new CandidateFailure(
        RichFailureReason.VAR_UNAVAILABLE,
        `{var:'${name}'} must resolve to a string, number or boolean in options.values`,
      );
    }
    // variables are rendered to text once, during validation; no interpolation or HTML handling.
    return [{ kind: 'text', value: String(raw) }];
  }

  if (hasOwn(node, 'ref')) {
    if (Object.keys(node).some((k) => k !== 'ref' && k !== 'options') || !isString(node.ref) || node.ref === '') {
      throw new CandidateFailure(
        RichFailureReason.INVALID_NODE,
        "{ref} node requires a non-empty 'namespace:key' or 'key' string and optional options",
      );
    }

    // An unqualified ref inherits the namespace of the message currently being expanded (the root
    // candidate's hit namespace for top-level refs). The language is always the root candidate's
    // exact language, threaded via `frame.lng` — descendants never re-run language/ns fallback.
    let refNs = frame.ns;
    let refKey = node.ref;
    const separator = context.nsSeparator;
    if (separator && node.ref.includes(separator)) {
      const at = node.ref.indexOf(separator);
      refNs = node.ref.slice(0, at);
      refKey = node.ref.slice(at + separator.length);
    }
    if (!refNs || !refKey) {
      throw new CandidateFailure(
        RichFailureReason.INVALID_NODE,
        `ref "${node.ref}" must resolve to a namespace and key`,
      );
    }

    // ref.options overrides only count/context/ordinal for this subtree; every other selection
    // value is inherited from the enclosing frame. Copies keep siblings and the caller's objects
    // untouched.
    let childOptions = frameOptions;
    if (hasOwn(node, 'options') && node.options !== undefined) {
      if (!isPlainObject(node.options)) {
        throw new CandidateFailure(RichFailureReason.INVALID_NODE, 'ref options must be an object');
      }
      childOptions = { ...frameOptions };
      for (const selectionKey of ['count', 'context', 'ordinal']) {
        if (hasOwn(node.options, selectionKey) && node.options[selectionKey] !== undefined) {
          childOptions[selectionKey] = node.options[selectionKey];
        }
      }
    }

    const selected = context.translator.resolveExactResource(
      refKey,
      frame.lng,
      refNs,
      childOptions,
    );
    if (selected.res === undefined) {
      throw new CandidateFailure(
        RichFailureReason.REF_MISSING,
        `ref "${refNs}:${refKey}" is missing in exact language "${frame.lng}"`,
      );
    }
    if (!isRichResource(selected.res)) {
      throw new CandidateFailure(
        RichFailureReason.REF_NOT_RICH,
        `ref "${refNs}:${selected.exactKey}" in "${frame.lng}" is not a {$rich:[...]} resource`,
      );
    }

    const resourceCoordinate = coordinate(frame.lng, refNs, selected.exactKey);
    if (context.stack.has(resourceCoordinate)) {
      throw new CandidateFailure(
        RichFailureReason.CYCLE,
        `circular rich reference detected at "${frame.lng}/${refNs}/${selected.exactKey}"`,
      );
    }

    context.stack.add(resourceCoordinate);
    try {
      return compileNodes(
        selected.res[RICH_MARKER],
        { lng: frame.lng, ns: refNs, key: selected.exactKey },
        childOptions,
        context,
      );
    } finally {
      context.stack.delete(resourceCoordinate);
    }
  }

  // slot
  if (Object.keys(node).some((k) => k !== 'slot' && k !== 'children') || !isString(node.slot) || node.slot === '') {
    throw new CandidateFailure(RichFailureReason.INVALID_NODE, '{slot} node requires a name string');
  }
  if (!Array.isArray(node.children)) {
    throw new CandidateFailure(
      RichFailureReason.INVALID_NODE,
      `{slot:'${node.slot}'} node requires a children array`,
    );
  }
  const slotName = node.slot;
  const slotFn = context.slots[slotName];
  if (typeof slotFn !== 'function') {
    throw new CandidateFailure(
      RichFailureReason.MISSING_SLOT,
      `no slot function named "${slotName}" was provided in options.slots`,
    );
  }
  // The slot's source coordinates are the resource that directly contains this node; they are passed
  // as the second argument at commit time. Children are compiled now but rendered only at commit.
  const children = compileNodes(node.children, frame, frameOptions, context);
  return [
    {
      kind: 'slot',
      name: slotName,
      fn: slotFn,
      children,
      meta: { lng: frame.lng, ns: frame.ns, key: frame.key },
    },
  ];
}

// Phase 2 — commit. The closure is fixed, so slot functions run here in document order with child
// slots before their parent slot. Errors thrown by slot functions propagate untouched (the chosen
// candidate is not retried); a non-object return is a hard error.
function renderInstructions(instructions) {
  const parts = [];

  const appendText = (text) => {
    if (text === '') return; // empty text nodes contribute nothing
    const last = parts[parts.length - 1];
    if (isString(last)) parts[parts.length - 1] = last + text; // merge adjacent text
    else parts.push(text);
  };

  for (const instruction of instructions) {
    if (instruction.kind === 'text') {
      appendText(instruction.value);
      continue;
    }

    // Render the slot's children first: nested slots are invoked left-to-right and before the
    // parent slot. The child parts use the same merge/drop normalization as the top-level result.
    const childParts = renderInstructions(instruction.children);
    const slotResult = instruction.fn(childParts, instruction.meta);

    if (!isRenderableSlotResult(slotResult)) {
      throw new TypeError(
        `tRich slot "${instruction.name}" must return an object (opaque slot value), got ${
          slotResult === null ? 'null' : typeof slotResult
        }`,
      );
    }
    // The opaque object is pushed as-is: reference identity is preserved, never stringified/cloned.
    parts.push(slotResult);
  }

  return parts;
}

// Resolves keys through the Translator candidate order and returns the rendered rich result.
// Throws RichResolutionError with the attempted candidates when none has a complete closure.
export function resolveRich(translator, keys, options = {}) {
  const rootOptions = { ...options };
  const normalizedKeys = normalizeKeys(keys, translator, rootOptions);

  const attempts = [];
  let chosen = null;

  for (const candidate of translator.resolveCandidates(normalizedKeys, rootOptions)) {
    if (!translator.isValidLookup(candidate.res)) {
      attempts.push({
        lng: candidate.lng,
        ns: candidate.ns,
        key: candidate.exactKey,
        reason: RichFailureReason.NOT_FOUND,
      });
      continue;
    }

    try {
      const instructions = compileCandidate(translator, candidate, rootOptions);
      chosen = { candidate, instructions };
      break;
    } catch (failure) {
      if (failure instanceof CandidateFailure) {
        attempts.push({
          lng: candidate.lng,
          ns: candidate.ns,
          key: candidate.exactKey,
          reason: failure.reason,
        });
        continue;
      }
      throw failure;
    }
  }

  if (!chosen) {
    throw new RichResolutionError(attempts);
  }

  const parts = renderInstructions(chosen.instructions);

  return {
    parts,
    usedLng: chosen.candidate.lng,
    usedNS: chosen.candidate.ns,
    exactUsedKey: chosen.candidate.exactKey,
  };
}

export default resolveRich;
